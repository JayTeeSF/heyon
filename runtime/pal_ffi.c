// SPDX-License-Identifier: Apache-2.0
#include "jyt_rt_internal.h"

struct JytNativeHandleBox {
  atomic_size_t refs;
  uint64_t type_id;
  char *type_name;
  void *ptr;
  JytNativeHandleFinalizer finalizer;
  pthread_mutex_t close_mutex;
  _Atomic int closed;
};


/* THE REGISTRY'S READ PATH TAKES NO LOCK.
 *
 * Native.open, Native.close and Native.status change or report the registry under
 * jyt_native_registry_mutex. Native.call only reads it, with atomics, so calls from many threads do
 * not queue on one mutex. Four rules make that safe while bounding memory at O(concurrently open libs):
 *
 *   1. Nodes stay in the append-only list forever (`next` never changes after publication), so a
 *      lock-free walk always terminates.
 *   2. Repeated opens of an already-open `(resolved_path, descriptor_symbol)` bump `open_refs` and
 *      share its handle without calling `dlopen` again.
 *   3. When the last reference closes (`open_refs == 0`), `closing` is set and `handle_id` cleared to 0
 *      before draining `active_calls` and unloading `module`. Once unloaded (`module == NULL`,
 *      `active_calls == 0`, `closing == 0`), the dormant struct (with its initialized `invoke_mutex`,
 *      `idle_cond`, and cached identifier strings) is reused by later `Native.open` calls with a fresh
 *      `handle_id`.
 *   4. A call and a close/reuse cannot miss each other: `jyt_native_call_enter` increments `active_calls`
 *      and then re-checks both `closing == 0` and `handle_id == requested` with `seq_cst` ordering. */
#define JYT_NATIVE_CALL_SHARDS 64u

typedef struct JytNativeCallShard {
  _Alignas(JYT_ALLOC_SHARD_LINE) _Atomic size_t count;
  char pad[JYT_ALLOC_SHARD_LINE - sizeof(_Atomic size_t)];
} JytNativeCallShard;

_Static_assert(sizeof(JytNativeCallShard) == JYT_ALLOC_SHARD_LINE,
               "JytNativeCallShard must occupy one cacheline");

typedef struct JytNativeFnSlot {
  uint64_t hash;
  const char *name;
  size_t name_len;
  size_t index;
} JytNativeFnSlot;

typedef struct JytNativeLoadedExtension {
  _Atomic long handle_id;
  void *module;
  _Atomic(const JytNativeExtensionV1 *) extension;
  JytNativeFnSlot *fn_table;
  size_t fn_table_mask;
  char *path;
  char *resolved_path;
  char *descriptor_symbol;
  size_t open_refs;
  _Atomic int closing;
  JytNativeCallShard *call_shards;
  pthread_mutex_t invoke_mutex;
  pthread_cond_t idle_cond;
  /* A library with a JYT_NATIVE_FUNCTION_JYT_ABI function (Hey-compiled code) is resident: code it handed out
   * (an actor it spawned, a function value) may still run, so it is never closed, not even at shutdown. */
  int resident;
  struct JytNativeLoadedExtension *_Atomic next;
} JytNativeLoadedExtension;

static pthread_mutex_t jyt_native_registry_mutex = PTHREAD_MUTEX_INITIALIZER;
static JytNativeLoadedExtension *_Atomic jyt_native_registry = NULL;
static long jyt_native_next_handle = 1;
static JytNativeJitCompileFn jyt_native_jit_compile_hook = NULL;
static _Atomic uint32_t jyt_native_shard_next = ATOMIC_VAR_INIT(0);
static _Thread_local uint32_t jyt_native_tls_shard = UINT32_MAX;

static inline size_t jyt_native_thread_shard(void) {
  uint32_t idx = jyt_native_tls_shard;
  if (__builtin_expect(idx == UINT32_MAX, 0)) {
    idx = atomic_fetch_add_explicit(&jyt_native_shard_next, 1u, memory_order_relaxed) & (JYT_NATIVE_CALL_SHARDS - 1u);
    jyt_native_tls_shard = idx;
  }
  return (size_t)idx;
}

static JytNativeCallShard *jyt_native_alloc_call_shards(void) {
  size_t bytes = JYT_NATIVE_CALL_SHARDS * sizeof(JytNativeCallShard);
  void *mem = NULL;
#if !defined(_WIN32)
  if (posix_memalign(&mem, JYT_ALLOC_SHARD_LINE, bytes) != 0 || !mem) {
    fprintf(stderr, "hey: out of memory\n");
    abort();
  }
#else
  mem = jyt_xmalloc(bytes);
#endif
  memset(mem, 0, bytes);
  return (JytNativeCallShard *)mem;
}

static size_t jyt_native_active_calls_total(const JytNativeLoadedExtension *entry) {
  if (!entry || !entry->call_shards) return 0u;
  size_t total = 0u;
  for (size_t i = 0; i < JYT_NATIVE_CALL_SHARDS; i++) {
    total += atomic_load_explicit(&entry->call_shards[i].count, memory_order_seq_cst);
  }
  return total;
}

static uint64_t jyt_native_fn_hash(const char *name, size_t len) {
  uint64_t h = 1469598103934665603ULL;
  for (size_t i = 0; i < len; i++) {
    h ^= (unsigned char)name[i];
    h *= 1099511628211ULL;
  }
  return h;
}

static void jyt_native_build_fn_table(const JytNativeExtensionV1 *ext, JytNativeFnSlot **table_out, size_t *mask_out) {
  *table_out = NULL;
  *mask_out = 0u;
  if (!ext || ext->function_count == 0u) return;
  size_t cap = 16u;
  while (cap < ext->function_count * 2u) cap <<= 1u;
  JytNativeFnSlot *table = (JytNativeFnSlot *)calloc(cap, sizeof(JytNativeFnSlot));
  if (!table) {
    fprintf(stderr, "hey: out of memory\n");
    abort();
  }
  size_t mask = cap - 1u;
  for (size_t i = 0; i < ext->function_count; i++) {
    const char *name = ext->functions[i].name;
    if (!name) continue;
    size_t len = strlen(name);
    uint64_t h = jyt_native_fn_hash(name, len);
    size_t slot = (size_t)h & mask;
    while (table[slot].name != NULL) slot = (slot + 1u) & mask;
    table[slot].hash = h;
    table[slot].name = name;
    table[slot].name_len = len;
    table[slot].index = i;
  }
  *table_out = table;
  *mask_out = mask;
}

void jyt_native_register_jit_compiler(JytNativeJitCompileFn fn) {
  jyt_native_jit_compile_hook = fn;
}

static int jyt_native_jit_enabled(void) {
  if (!jyt_native_jit_compile_hook) return 0;
  const char *disabled = getenv("JYT_REPL_DISABLE_JIT");
  if (disabled && disabled[0] == '1' && disabled[1] == '\0') return 0;
  return 1;
}

static int jyt_native_value_tag_valid(uint32_t tag, int allow_owned_bytes, int jyt_abi) {
  if (tag <= JYT_NATIVE_VALUE_BYTES) return 1;
  if (allow_owned_bytes && tag == JYT_NATIVE_VALUE_OWNED_BYTES) return 1;
  if (tag == JYT_NATIVE_VALUE_HANDLE) return 1;
  if (jyt_abi && tag == JYT_NATIVE_VALUE_JYT) return 1;
  return 0;
}

static int jyt_native_descriptor_valid(const JytNativeExtensionV1 *extension) {
  if (!extension || extension->abi_version != JYT_NATIVE_ABI_VERSION ||
      !extension->package_name || !extension->package_version ||
      !extension->functions || !extension->invoke || extension->function_count == 0) return 0;
  for (size_t i = 0; i < extension->function_count; i++) {
    const JytNativeFunctionV1 *function = &extension->functions[i];
    int jyt_abi = (function->flags & JYT_NATIVE_FUNCTION_JYT_ABI) != 0;
    if (!function->name || !function->symbol || !function->signature ||
        (function->argument_count && !function->argument_tags) ||
        !jyt_native_value_tag_valid(function->return_tag, 1, jyt_abi)) return 0;
    for (size_t j = 0; j < function->argument_count; j++) {
      if (!jyt_native_value_tag_valid(function->argument_tags[j], 0, jyt_abi) ||
          function->argument_tags[j] == JYT_NATIVE_VALUE_NIL ||
          function->argument_tags[j] == JYT_NATIVE_VALUE_OWNED_BYTES) return 0;
    }
  }
  return 1;
}

static void *jyt_native_module_open(const char *path, char *error, size_t error_len) {
#if defined(_WIN32)
  (void)path;
  snprintf(error, error_len, "native extension loading is not yet available in the Win32 runtime");
  return NULL;
#else
  dlerror();
  void *module = dlopen(path, RTLD_NOW | RTLD_LOCAL);
  if (module) {
    jyt_rt_register_shutdown_hook(jyt_native_loader_shutdown, 50);
  } else {
    const char *message = dlerror();
    snprintf(error, error_len, "%s", message ? message : "dlopen failed");
  }
  return module;
#endif
}

static void *jyt_native_module_symbol(void *module, const char *symbol, char *error, size_t error_len) {
#if defined(_WIN32)
  (void)module; (void)symbol;
  snprintf(error, error_len, "native extension loading is not yet available in the Win32 runtime");
  return NULL;
#else
  dlerror();
  void *address = dlsym(module, symbol);
  const char *message = dlerror();
  if (message) {
    snprintf(error, error_len, "%s", message);
    return NULL;
  }
  return address;
#endif
}

static void jyt_native_module_close(void *module) {
#if !defined(_WIN32)
  if (module) dlclose(module);
#else
  (void)module;
#endif
}

static const char *jyt_native_resolve_path(const char *path, char *buf, size_t buf_len) {
#if !defined(_WIN32)
  if (path && path[0] && buf_len >= (size_t)PATH_MAX && realpath(path, buf)) return buf;
#else
  (void)buf; (void)buf_len;
#endif
  return path ? path : "";
}

static JytNativeLoadedExtension *jyt_native_find_locked(long handle_id) {
  if (handle_id <= 0) return NULL;
  for (JytNativeLoadedExtension *entry = atomic_load_explicit(&jyt_native_registry, memory_order_relaxed); entry;
       entry = atomic_load_explicit(&entry->next, memory_order_relaxed)) {
    if (atomic_load_explicit(&entry->handle_id, memory_order_relaxed) == handle_id &&
        entry->open_refs > 0 && !atomic_load_explicit(&entry->closing, memory_order_relaxed)) {
      return entry;
    }
  }
  return NULL;
}

static JytNativeLoadedExtension *jyt_native_find_open_by_key_locked(const char *resolved_path, const char *symbol) {
  for (JytNativeLoadedExtension *entry = atomic_load_explicit(&jyt_native_registry, memory_order_relaxed); entry;
       entry = atomic_load_explicit(&entry->next, memory_order_relaxed)) {
    if (entry->open_refs > 0 && !atomic_load_explicit(&entry->closing, memory_order_relaxed) &&
        entry->resolved_path && strcmp(entry->resolved_path, resolved_path) == 0 &&
        entry->descriptor_symbol && strcmp(entry->descriptor_symbol, symbol) == 0) {
      return entry;
    }
  }
  return NULL;
}

static JytNativeLoadedExtension *jyt_native_find_dormant_locked(const char *resolved_path, const char *symbol) {
  JytNativeLoadedExtension *fallback = NULL;
  for (JytNativeLoadedExtension *entry = atomic_load_explicit(&jyt_native_registry, memory_order_relaxed); entry;
       entry = atomic_load_explicit(&entry->next, memory_order_relaxed)) {
    if (entry->open_refs == 0 && entry->module == NULL && !entry->resident &&
        atomic_load_explicit(&entry->closing, memory_order_acquire) == 0 &&
        jyt_native_active_calls_total(entry) == 0u) {
      if (entry->resolved_path && strcmp(entry->resolved_path, resolved_path) == 0 &&
          entry->descriptor_symbol && strcmp(entry->descriptor_symbol, symbol) == 0) {
        return entry;
      }
      if (!fallback) fallback = entry;
    }
  }
  return fallback;
}

/* A call leaves an entry. Each thread updates only its own cache-line-padded shard. */
static void jyt_native_call_leave(JytNativeLoadedExtension *entry, size_t shard) {
  size_t prev = atomic_fetch_sub_explicit(&entry->call_shards[shard].count, 1u, memory_order_seq_cst);
  if (__builtin_expect(atomic_load_explicit(&entry->closing, memory_order_acquire) != 0, 0) && prev == 1u) {
    pthread_mutex_lock(&jyt_native_registry_mutex);
    pthread_cond_broadcast(&entry->idle_cond);
    pthread_mutex_unlock(&jyt_native_registry_mutex);
  }
}

/* A call enters the open entry for handle_id without a lock, or answers NULL when there is none. */
static JytNativeLoadedExtension *jyt_native_call_enter(long handle_id, size_t *shard_out) {
  if (handle_id <= 0) return NULL;
  size_t shard = jyt_native_thread_shard();
  for (JytNativeLoadedExtension *entry = atomic_load_explicit(&jyt_native_registry, memory_order_acquire); entry;
       entry = atomic_load_explicit(&entry->next, memory_order_acquire)) {
    if (atomic_load_explicit(&entry->handle_id, memory_order_acquire) != handle_id) continue;
    atomic_fetch_add_explicit(&entry->call_shards[shard].count, 1u, memory_order_seq_cst);
    if (__builtin_expect(atomic_load_explicit(&entry->closing, memory_order_acquire) ||
                         atomic_load_explicit(&entry->handle_id, memory_order_relaxed) != handle_id, 0)) {
      jyt_native_call_leave(entry, shard);
      return NULL;
    }
    if (shard_out) *shard_out = shard;
    return entry;
  }
  return NULL;
}

static const JytNativeFunctionV1 *jyt_native_find_function_fast(
  const JytNativeLoadedExtension *entry,
  const JytNativeExtensionV1 *extension,
  const char *name,
  size_t name_len,
  size_t *index_out
) {
  if (!extension || !name) return NULL;
  if (__builtin_expect(entry && entry->fn_table != NULL, 1)) {
    uint64_t h = jyt_native_fn_hash(name, name_len);
    size_t mask = entry->fn_table_mask;
    size_t slot = (size_t)h & mask;
    for (;;) {
      const JytNativeFnSlot *s = &entry->fn_table[slot];
      if (!s->name) return NULL;
      if (s->hash == h && s->name_len == name_len && (name_len == 0u || memcmp(s->name, name, name_len) == 0)) {
        if (index_out) *index_out = s->index;
        return &extension->functions[s->index];
      }
      slot = (slot + 1u) & mask;
    }
  }
  for (size_t i = 0; i < extension->function_count; i++) {
    const JytNativeFunctionV1 *function = &extension->functions[i];
    if (function->name && strlen(function->name) == name_len &&
        (name_len == 0u || memcmp(function->name, name, name_len) == 0)) {
      if (index_out) *index_out = i;
      return function;
    }
  }
  return NULL;
}

static JytValue jyt_native_extension_status_value(const JytNativeLoadedExtension *entry) {
  JytJsonObject *out = jyt_json_object_new();
  const JytNativeExtensionV1 *extension = entry ? atomic_load_explicit(&entry->extension, memory_order_acquire) : NULL;
  long hid = entry ? atomic_load_explicit(&entry->handle_id, memory_order_relaxed) : 0;
  jyt_json_object_set_take(out, "handle", jyt_int(hid));
  jyt_json_object_set_take(out, "path", jyt_string(entry && entry->path ? entry->path : ""));
  jyt_json_object_set_take(out, "descriptor_symbol", jyt_string(entry && entry->descriptor_symbol ? entry->descriptor_symbol : ""));
  jyt_json_object_set_take(out, "abi_version", jyt_int(extension ? (long)extension->abi_version : 0));
  jyt_json_object_set_take(out, "package", jyt_string(extension && extension->package_name ? extension->package_name : ""));
  jyt_json_object_set_take(out, "version", jyt_string(extension && extension->package_version ? extension->package_version : ""));
  jyt_json_object_set_take(out, "target", jyt_string(extension && extension->target ? extension->target : ""));
  jyt_json_object_set_take(out, "manifest_sha256", jyt_string(extension && extension->manifest_sha256 ? extension->manifest_sha256 : ""));
  jyt_json_object_set_take(out, "function_count", jyt_int(extension ? (long)extension->function_count : 0));
  jyt_json_object_set_take(out, "open_refs", jyt_int(entry ? (long)entry->open_refs : 0));
  jyt_json_object_set_take(out, "active_calls", jyt_int(entry ? (long)jyt_native_active_calls_total(entry) : 0));
  jyt_json_object_set_take(out, "closing", jyt_bool(entry ? atomic_load(&entry->closing) : 0));
  jyt_json_object_set_take(out, "resident", jyt_bool(entry ? entry->resident : 0));
  return jyt_json_value_take(out);
}

static int jyt_native_value_from_hey(const JytValue *value, uint32_t expected_tag, JytNativeValueV1 *out, char *error, size_t error_len) {
  memset(out, 0, sizeof(*out));
  if (value->kind == JYT_NIL && expected_tag != JYT_NATIVE_VALUE_JYT) {
    out->tag = JYT_NATIVE_VALUE_NIL;
    return 1;
  }
  switch (expected_tag) {
    case JYT_NATIVE_VALUE_BOOL:
      if (value->kind != JYT_BOOL) break;
      out->tag = JYT_NATIVE_VALUE_BOOL;
      out->as.boolean = value->as.bool_value ? 1 : 0;
      return 1;
    case JYT_NATIVE_VALUE_I64:
      if (value->kind != JYT_INT) break;
      out->tag = JYT_NATIVE_VALUE_I64;
      out->as.i64 = (int64_t)value->as.int_value;
      return 1;
    case JYT_NATIVE_VALUE_U64:
      if (value->kind != JYT_INT || value->as.int_value < 0) break;
      out->tag = JYT_NATIVE_VALUE_U64;
      out->as.u64 = (uint64_t)value->as.int_value;
      return 1;
    case JYT_NATIVE_VALUE_HANDLE:
      if (value->kind == JYT_NATIVE_HANDLE && value->as.native_handle_value) {
        void *unwrapped = NULL;
        const char *tname = jyt_native_v2_handle_type_name(*value);
        if (!tname) {
          snprintf(error, error_len, "native handle has no type metadata");
          return 0;
        }
        JytNativeHandleBox *box = value->as.native_handle_value;
        pthread_mutex_lock(&box->close_mutex);
        int is_closed = atomic_load_explicit(&box->closed, memory_order_acquire);
        unwrapped = box->ptr;
        pthread_mutex_unlock(&box->close_mutex);
        if (is_closed) {
          snprintf(error, error_len, "native handle use-after-close: handle of type %s is already closed", tname);
          return 0;
        }
        out->tag = JYT_NATIVE_VALUE_HANDLE;
        out->as.handle = (JytNativeHandle)(uintptr_t)unwrapped;
        return 1;
      }
      if (value->kind != JYT_INT || value->as.int_value < 0) break;
      out->tag = JYT_NATIVE_VALUE_HANDLE;
      out->as.handle = (JytNativeHandle)(uintptr_t)value->as.int_value;
      return 1;
    case JYT_NATIVE_VALUE_F64:
      if (value->kind == JYT_FLOAT) {
        out->tag = JYT_NATIVE_VALUE_F64;
        out->as.f64 = value->as.float_value;
        return 1;
      }
      if (value->kind == JYT_INT) {
        out->tag = JYT_NATIVE_VALUE_F64;
        out->as.f64 = (double)value->as.int_value;
        return 1;
      }
      break;
    case JYT_NATIVE_VALUE_UTF8:
      if (value->kind != JYT_STRING) break;
      out->tag = JYT_NATIVE_VALUE_UTF8;
      out->as.utf8.data = jyt_string_value_data(value);
      out->as.utf8.length = jyt_string_value_length(value);
      return 1;
    case JYT_NATIVE_VALUE_BYTES:
      if (value->kind != JYT_BYTES) break;
      out->tag = JYT_NATIVE_VALUE_BYTES;
      out->as.bytes.data = jyt_bytes_value_data(value);
      out->as.bytes.length = jyt_bytes_value_length(value);
      return 1;
    case JYT_NATIVE_VALUE_JYT:
      /* Borrowed for the call: the argument array owns the value and outlives the call. */
      out->tag = JYT_NATIVE_VALUE_JYT;
      out->as.jyt = (JytValue *)value;
      return 1;
    default:
      snprintf(error, error_len, "unsupported native argument tag: %u", expected_tag);
      return 0;
  }
  snprintf(error, error_len, "native argument does not match declared tag %u", expected_tag);
  return 0;
}

static JytValue jyt_native_value_to_hey(const JytNativeValueV1 *value, char *error, size_t error_len) {
  if (!value) return jyt_nil();
  switch (value->tag) {
    case JYT_NATIVE_VALUE_NIL:
      return jyt_nil();
    case JYT_NATIVE_VALUE_BOOL:
      return jyt_bool(value->as.boolean ? 1 : 0);
    case JYT_NATIVE_VALUE_I64:
      if (value->as.i64 < (int64_t)LONG_MIN || value->as.i64 > (int64_t)LONG_MAX) {
        snprintf(error, error_len, "native i64 result is outside this Hey runtime's integer range");
        return jyt_nil();
      }
      return jyt_int((long)value->as.i64);
    case JYT_NATIVE_VALUE_U64:
      if (value->as.u64 > (uint64_t)LONG_MAX) {
        snprintf(error, error_len, "native u64 result is outside this Hey runtime's integer range");
        return jyt_nil();
      }
      return jyt_int((long)value->as.u64);
    case JYT_NATIVE_VALUE_F64:
      return jyt_float(value->as.f64);
    case JYT_NATIVE_VALUE_UTF8:
      if (!value->as.utf8.data) return jyt_nil();
      return jyt_string_from_range(value->as.utf8.data, value->as.utf8.length);
    case JYT_NATIVE_VALUE_BYTES:
      if (!value->as.bytes.data && value->as.bytes.length) {
        snprintf(error, error_len, "native bytes result has a null data pointer");
        return jyt_nil();
      }
      return jyt_bytes_from_parts(value->as.bytes.data, value->as.bytes.length);
    case JYT_NATIVE_VALUE_OWNED_BYTES: {
      if (!value->as.owned_bytes.data && value->as.owned_bytes.length) {
        snprintf(error, error_len, "native owned-bytes result has a null data pointer");
        return jyt_nil();
      }
      JytValue out = jyt_bytes_from_parts(value->as.owned_bytes.data, value->as.owned_bytes.length);
      if (value->as.owned_bytes.release) {
        value->as.owned_bytes.release(
          value->as.owned_bytes.context,
          value->as.owned_bytes.data,
          value->as.owned_bytes.length
        );
      }
      return out;
    }
    case JYT_NATIVE_VALUE_HANDLE:
      if (value->as.handle > (JytNativeHandle)LONG_MAX) {
        snprintf(error, error_len, "native opaque handle is outside this Hey runtime's integer range");
        return jyt_nil();
      }
      return jyt_int((long)value->as.handle);
    case JYT_NATIVE_VALUE_JYT: {
      /* The callee's owned cell: its value is taken unchanged and the cell retired. */
      JytValue *cell = (JytValue *)value->as.jyt;
      if (!cell) {
        snprintf(error, error_len, "native Hey-value result has no value cell");
        return jyt_nil();
      }
      JytValue out = {0};
      if (!jyt_box_is_sole(cell)) {
        out = jyt_value_clone(*cell);
        out.box_refs = 0;
        jyt_llvm_release_value_ptr(cell);
      } else {
        out = *cell;
        jyt_box_cell_retire(cell);
      }
      out.box_refs = 0;
      return out;
    }
    default:
      snprintf(error, error_len, "native extension returned unknown value tag: %u", value->tag);
      return jyt_nil();
  }
}

/* A Hey-ABI function is Hey code: a runtime failure inside it unwinds like any Hey call, to the caller's own
 * recovery (a Job attempt, an actor turn). It passes through here only to leave the entry and free the C argument
 * array this call made; the argument values are released by the caller's frame cleanup. */
static int jyt_native_invoke_jyt_abi(JytNativeLoadedExtension *entry, size_t shard, const JytNativeExtensionV1 *ext, size_t function_index,
                                     JytNativeValueV1 *arguments, size_t argument_count, int free_arguments,
                                     JytNativeValueV1 *result, JytNativeErrorV1 *error) {
  JytRuntimeRecovery recovery;
  jyt_runtime_recovery_push(&recovery);
  if (JYT_RUNTIME_RECOVERY_MARK(&recovery) != 0) {
    jyt_runtime_recovery_pop(&recovery, 1);
    if (free_arguments) free(arguments);
    jyt_native_call_leave(entry, shard);
    jyt_runtime_recovery_resume_outer();
    return 0;
  }
  int ok = ext->invoke(function_index, arguments, argument_count, result, error);
  jyt_runtime_recovery_pop(&recovery, 0);
  return ok;
}

static void jyt_native_replace_cstr(char **slot, const char *value) {
  if (*slot && strcmp(*slot, value) == 0) return;
  free(*slot);
  *slot = jyt_strdup(value);
}

static void jyt_native_v2_retain_bridge(void);

JytValue jyt_native_open_builtin(JytValue path_value, JytValue descriptor_value) {
  jyt_native_v2_retain_bridge();
  JytFrameCleanup argument_frame; void *argument_slots[]={&path_value,&descriptor_value};
  jyt_frame_cleanup_push(&argument_frame, argument_slots, "VV", 2);
  jyt_browser_capability_require("native libraries");
  if (path_value.kind != JYT_STRING || descriptor_value.kind != JYT_STRING) {
    jyt_value_release(path_value); path_value=jyt_nil();
    jyt_value_release(descriptor_value); descriptor_value=jyt_nil();
    jyt_frame_cleanup_pop(&argument_frame); return jyt_result_error_cstr("native_open_invalid", "Native.open expects a library path and descriptor symbol string");
  }
  JytCstrLease path_lease, symbol_lease;
  const char *path = jyt_cstr_lease_take(&path_lease, &path_value, "native library path");
  if (!path) {
    jyt_value_release(path_value); path_value=jyt_nil(); jyt_value_release(descriptor_value); descriptor_value=jyt_nil();
    jyt_frame_cleanup_pop(&argument_frame); return jyt_result_error_cstr("native_open_invalid", "native library identifiers cannot contain NUL");
  }
  const char *symbol = jyt_cstr_lease_take(&symbol_lease, &descriptor_value, "native descriptor symbol");
  if (!symbol) {
    jyt_cstr_lease_close(&path_lease);
    jyt_value_release(path_value); path_value=jyt_nil(); jyt_value_release(descriptor_value); descriptor_value=jyt_nil();
    jyt_frame_cleanup_pop(&argument_frame); return jyt_result_error_cstr("native_open_invalid", "native library identifiers cannot contain NUL");
  }
  if (strcmp(path, "jit-probe:") == 0) {
    int avail = jyt_native_jit_enabled();
    jyt_cstr_lease_close(&symbol_lease); jyt_cstr_lease_close(&path_lease);
    jyt_value_release(path_value); path_value=jyt_nil();
    jyt_value_release(descriptor_value); descriptor_value=jyt_nil();
    jyt_frame_cleanup_pop(&argument_frame);
    return jyt_result_ok_take(jyt_bool(avail));
  }
  if (strncmp(path, "jit-ir:", 7) == 0) {
    char error[1024] = {0};
    if (!jyt_native_jit_enabled()) {
      jyt_cstr_lease_close(&symbol_lease); jyt_cstr_lease_close(&path_lease);
      jyt_value_release(path_value); path_value=jyt_nil();
      jyt_value_release(descriptor_value); descriptor_value=jyt_nil();
      jyt_frame_cleanup_pop(&argument_frame);
      return jyt_result_error_cstr("jit_unavailable", "in-process LLVM ORC JIT is not available");
    }
    const char *ir_text = path + 7;
    size_t ir_len = strlen(ir_text);
    const JytNativeExtensionV1 *extension = (const JytNativeExtensionV1 *)jyt_native_jit_compile_hook(
      ir_text, ir_len, symbol, error, sizeof(error)
    );
    if (!extension) {
      jyt_cstr_lease_close(&symbol_lease); jyt_cstr_lease_close(&path_lease);
      JytValue out = jyt_result_error_cstr("jit_compile_failed", error[0] ? error : "LLVM ORC JIT compilation failed");
      jyt_value_release(path_value); path_value=jyt_nil();
      jyt_value_release(descriptor_value); descriptor_value=jyt_nil();
      jyt_frame_cleanup_pop(&argument_frame);
      return out;
    }
    if (!jyt_native_descriptor_valid(extension)) {
      jyt_cstr_lease_close(&symbol_lease); jyt_cstr_lease_close(&path_lease);
      jyt_value_release(path_value); path_value=jyt_nil();
      jyt_value_release(descriptor_value); descriptor_value=jyt_nil();
      jyt_frame_cleanup_pop(&argument_frame);
      return jyt_result_error_cstr("native_abi_mismatch", "JIT session descriptor is incomplete or uses an unsupported ABI version");
    }
    pthread_mutex_lock(&jyt_native_registry_mutex);
    long id = jyt_native_next_handle++;
    if (jyt_native_next_handle <= 0) jyt_native_next_handle = 1;
    JytNativeLoadedExtension *entry = (JytNativeLoadedExtension *)jyt_xmalloc(sizeof(*entry));
    memset(entry, 0, sizeof(*entry));
    pthread_mutex_init(&entry->invoke_mutex, NULL);
    pthread_cond_init(&entry->idle_cond, NULL);
    entry->call_shards = jyt_native_alloc_call_shards();
    jyt_native_build_fn_table(extension, &entry->fn_table, &entry->fn_table_mask);
    entry->module = NULL;
    entry->path = jyt_strdup("<jit>");
    entry->resolved_path = jyt_strdup("<jit>");
    entry->descriptor_symbol = jyt_strdup(symbol);
    entry->resident = 1;
    entry->open_refs = 1;
    atomic_store_explicit(&entry->extension, extension, memory_order_relaxed);
    atomic_store_explicit(&entry->handle_id, id, memory_order_relaxed);
    atomic_store_explicit(&entry->closing, 0, memory_order_relaxed);
    atomic_store_explicit(&entry->next, atomic_load_explicit(&jyt_native_registry, memory_order_relaxed), memory_order_relaxed);
    atomic_store_explicit(&jyt_native_registry, entry, memory_order_release);
    JytValue status = jyt_native_extension_status_value(entry);
    pthread_mutex_unlock(&jyt_native_registry_mutex);
    jyt_rt_register_shutdown_hook(jyt_native_loader_shutdown, 50);
    jyt_cstr_lease_close(&symbol_lease); jyt_cstr_lease_close(&path_lease);
    jyt_value_release(path_value); path_value=jyt_nil();
    jyt_value_release(descriptor_value); descriptor_value=jyt_nil();
    jyt_frame_cleanup_pop(&argument_frame);
    return jyt_result_ok_take(status);
  }
#if !defined(_WIN32)
  char resolved_buf[PATH_MAX];
#else
  char resolved_buf[1];
#endif
  const char *lookup_path = jyt_native_resolve_path(path, resolved_buf, sizeof(resolved_buf));

  pthread_mutex_lock(&jyt_native_registry_mutex);
  JytNativeLoadedExtension *existing = jyt_native_find_open_by_key_locked(lookup_path, symbol);
  if (existing) {
    existing->open_refs++;
    JytValue status = jyt_native_extension_status_value(existing);
    pthread_mutex_unlock(&jyt_native_registry_mutex);
    jyt_cstr_lease_close(&symbol_lease); jyt_cstr_lease_close(&path_lease);
    jyt_value_release(path_value); path_value=jyt_nil();
    jyt_value_release(descriptor_value); descriptor_value=jyt_nil();
    jyt_frame_cleanup_pop(&argument_frame); return jyt_result_ok_take(status);
  }
  pthread_mutex_unlock(&jyt_native_registry_mutex);

  char error[1024] = {0};
  void *module = jyt_native_module_open(path, error, sizeof(error));
  if (!module) {
    jyt_cstr_lease_close(&symbol_lease); jyt_cstr_lease_close(&path_lease);
    JytValue out = jyt_result_error_cstr("native_open_failed", error);
    jyt_value_release(path_value); path_value=jyt_nil();
    jyt_value_release(descriptor_value); descriptor_value=jyt_nil();
    jyt_frame_cleanup_pop(&argument_frame); return out;
  }
  const JytNativeExtensionV1 *extension = (const JytNativeExtensionV1 *)jyt_native_module_symbol(module, symbol, error, sizeof(error));
  if (!extension) {
    jyt_native_module_close(module);
    jyt_cstr_lease_close(&symbol_lease); jyt_cstr_lease_close(&path_lease);
    JytValue out = jyt_result_error_cstr("native_descriptor_missing", error);
    jyt_value_release(path_value); path_value=jyt_nil();
    jyt_value_release(descriptor_value); descriptor_value=jyt_nil();
    jyt_frame_cleanup_pop(&argument_frame); return out;
  }
  if (!jyt_native_descriptor_valid(extension)) {
    jyt_native_module_close(module);
    jyt_cstr_lease_close(&symbol_lease); jyt_cstr_lease_close(&path_lease);
    JytValue out = jyt_result_error_cstr("native_abi_mismatch", "native descriptor is incomplete or uses an unsupported ABI version");
    jyt_value_release(path_value); path_value=jyt_nil();
    jyt_value_release(descriptor_value); descriptor_value=jyt_nil();
    jyt_frame_cleanup_pop(&argument_frame); return out;
  }
  int is_resident = 0;
  for (size_t i = 0; i < extension->function_count; i++) {
    if (extension->functions[i].flags & JYT_NATIVE_FUNCTION_JYT_ABI) is_resident = 1;
  }

  pthread_mutex_lock(&jyt_native_registry_mutex);
  existing = jyt_native_find_open_by_key_locked(lookup_path, symbol);
  if (existing) {
    existing->open_refs++;
    JytValue status = jyt_native_extension_status_value(existing);
    pthread_mutex_unlock(&jyt_native_registry_mutex);
    jyt_native_module_close(module);
    jyt_cstr_lease_close(&symbol_lease); jyt_cstr_lease_close(&path_lease);
    jyt_value_release(path_value); path_value=jyt_nil();
    jyt_value_release(descriptor_value); descriptor_value=jyt_nil();
    jyt_frame_cleanup_pop(&argument_frame); return jyt_result_ok_take(status);
  }

  JytNativeLoadedExtension *entry = jyt_native_find_dormant_locked(lookup_path, symbol);
  long id = jyt_native_next_handle++;
  if (jyt_native_next_handle <= 0) jyt_native_next_handle = 1;
  if (entry) {
    atomic_store_explicit(&entry->closing, 1, memory_order_seq_cst);
    entry->module = module;
    free(entry->fn_table);
    jyt_native_build_fn_table(extension, &entry->fn_table, &entry->fn_table_mask);
    jyt_native_replace_cstr(&entry->path, path);
    jyt_native_replace_cstr(&entry->resolved_path, lookup_path);
    jyt_native_replace_cstr(&entry->descriptor_symbol, symbol);
    entry->resident = is_resident;
    entry->open_refs = 1;
    atomic_store_explicit(&entry->extension, extension, memory_order_release);
    atomic_store_explicit(&entry->handle_id, id, memory_order_seq_cst);
    atomic_store_explicit(&entry->closing, 0, memory_order_seq_cst);
  } else {
    entry = (JytNativeLoadedExtension *)jyt_xmalloc(sizeof(*entry));
    memset(entry, 0, sizeof(*entry));
    pthread_mutex_init(&entry->invoke_mutex, NULL);
    pthread_cond_init(&entry->idle_cond, NULL);
    entry->call_shards = jyt_native_alloc_call_shards();
    jyt_native_build_fn_table(extension, &entry->fn_table, &entry->fn_table_mask);
    entry->module = module;
    entry->path = jyt_strdup(path);
    entry->resolved_path = jyt_strdup(lookup_path);
    entry->descriptor_symbol = jyt_strdup(symbol);
    entry->resident = is_resident;
    entry->open_refs = 1;
    atomic_store_explicit(&entry->extension, extension, memory_order_relaxed);
    atomic_store_explicit(&entry->handle_id, id, memory_order_relaxed);
    atomic_store_explicit(&entry->closing, 0, memory_order_relaxed);
    atomic_store_explicit(&entry->next, atomic_load_explicit(&jyt_native_registry, memory_order_relaxed), memory_order_relaxed);
    atomic_store_explicit(&jyt_native_registry, entry, memory_order_release);
  }
  JytValue status = jyt_native_extension_status_value(entry);
  pthread_mutex_unlock(&jyt_native_registry_mutex);
  jyt_cstr_lease_close(&symbol_lease); jyt_cstr_lease_close(&path_lease);
  jyt_value_release(path_value); path_value=jyt_nil();
  jyt_value_release(descriptor_value); descriptor_value=jyt_nil();
  jyt_frame_cleanup_pop(&argument_frame); return jyt_result_ok_take(status);
}

JytValue jyt_native_status_builtin(JytValue handle_value) {
  if (handle_value.kind != JYT_INT) {
    jyt_value_release(handle_value);
    return jyt_result_error_cstr("native_handle_invalid", "Native.status expects an integer extension handle");
  }
  long handle_id = handle_value.as.int_value;
  pthread_mutex_lock(&jyt_native_registry_mutex);
  JytNativeLoadedExtension *entry = jyt_native_find_locked(handle_id);
  JytValue out = entry
    ? jyt_result_ok_take(jyt_native_extension_status_value(entry))
    : jyt_result_error_cstr("native_handle_closed", "native extension handle is not open");
  pthread_mutex_unlock(&jyt_native_registry_mutex);
  jyt_value_release(handle_value);
  return out;
}

static JytValue jyt_native_call_dispatch_borrowed(const JytValue *handle_value, const JytValue *function_value, const JytValue *arguments_value, int allow_blocking, int allow_blocking_valid, int materialize_rows) {
  jyt_browser_capability_require("native libraries");
  if (!handle_value || handle_value->kind != JYT_INT ||
      !function_value || function_value->kind != JYT_STRING ||
      !arguments_value || arguments_value->kind != JYT_ARRAY ||
      !allow_blocking_valid) {
    return jyt_result_error_cstr("native_call_invalid", "native call expects handle, function name, argument array, and blocking boolean");
  }
  long handle_id = handle_value->as.int_value;
  const char *function_name = jyt_string_value_data(function_value);
  size_t function_name_len = jyt_string_value_length(function_value);
  if (!function_name) function_name = "";
  if (__builtin_expect(function_name_len > 0u && memchr(function_name, '\0', function_name_len) != NULL, 0)) {
    return jyt_result_error_cstr("native_call_invalid", "native function name cannot contain NUL");
  }
  size_t shard = 0u;
  JytNativeLoadedExtension *entry = jyt_native_call_enter(handle_id, &shard);
  if (!entry) {
    return jyt_result_error_cstr("native_handle_closed", "native extension handle is not open");
  }
  const JytNativeExtensionV1 *ext = atomic_load_explicit(&entry->extension, memory_order_acquire);
  size_t function_index = 0;
  const JytNativeFunctionV1 *function = jyt_native_find_function_fast(entry, ext, function_name, function_name_len, &function_index);
  if (!function) {
    jyt_native_call_leave(entry, shard);
    return jyt_result_error_cstr("native_function_missing", "native extension does not export the requested function");
  }
  if ((function->flags & JYT_NATIVE_FUNCTION_BLOCKING) && !allow_blocking) {
    jyt_native_call_leave(entry, shard);
    return jyt_result_error_cstr("native_call_blocking", "blocking native function requires Native.call_blocking from a bounded worker or Job");
  }

  size_t argument_count = arguments_value->as.array_value ? arguments_value->as.array_value->count : 0;
  if (argument_count != function->argument_count) {
    jyt_native_call_leave(entry, shard);
    return jyt_result_error_cstr("native_argument_count", "native argument count does not match the generated descriptor");
  }
  JytNativeValueV1 stack_args[8];
  JytValue stack_elems[8];
  JytNativeValueV1 *arguments = NULL;
  JytValue *arg_elems = NULL;
  if (argument_count > 0) {
    if (argument_count <= 8u) {
      arguments = stack_args;
      arg_elems = stack_elems;
    } else {
      arguments = (JytNativeValueV1 *)jyt_xmalloc(argument_count * (sizeof(*arguments) + sizeof(JytValue)));
      arg_elems = (JytValue *)(arguments + argument_count);
    }
  }
  char error[1024] = {0};
  int converted = 1;
  int args_are_records = (jyt_json_array_repr(arguments_value->as.array_value) == JYT_ARRAY_REPR_RECORD);
  size_t populated_args = 0;
  for (size_t i = 0; i < argument_count; i++) {
    arg_elems[i] = args_are_records
                     ? jyt_json_array_materialize_record_elem(arguments_value->as.array_value, i)
                     : jyt_json_array_get_elem(arguments_value->as.array_value, i);
    populated_args = i + 1;
    if (!jyt_native_value_from_hey(&arg_elems[i], function->argument_tags[i], &arguments[i], error, sizeof(error))) {
      converted = 0;
      break;
    }
  }

  JytValue out = {0};
  if (!converted) {
    out = jyt_result_error_cstr("native_argument_unsupported", error);
  } else {
    JytNativeValueV1 result;
    memset(&result, 0, sizeof(result));
    JytNativeErrorV1 native_error;
    memset(&native_error, 0, sizeof(native_error));
    int thread_safe = (function->flags & JYT_NATIVE_FUNCTION_THREAD_SAFE) != 0;
    int ok;
    if (function->flags & JYT_NATIVE_FUNCTION_JYT_ABI) {
      int heap_arguments = (arguments != NULL && arguments != stack_args);
      ok = jyt_native_invoke_jyt_abi(entry, shard, ext, function_index, arguments, argument_count, heap_arguments, &result, &native_error);
    } else {
      if (!thread_safe) pthread_mutex_lock(&entry->invoke_mutex);
      ok = ext->invoke(function_index, arguments, argument_count, &result, &native_error);
      if (!thread_safe) pthread_mutex_unlock(&entry->invoke_mutex);
    }
    if (!ok) {
      size_t message_length = native_error.message ? native_error.message_length : 0;
      char *message = (char *)jyt_xmalloc(message_length + 1);
      if (message_length) memcpy(message, native_error.message, message_length);
      message[message_length] = '\0';
      out = jyt_result_error_cstr("native_call_failed", message_length ? message : "native extension call failed");
      free(message);
    } else if (materialize_rows) {
      if (result.tag == JYT_NATIVE_VALUE_NIL) {
        out = jyt_result_ok_take(jyt_nil());
      } else if (result.tag == JYT_NATIVE_VALUE_OWNED_BYTES) {
        JytValue batch = jyt_row_batch_materialize_hrb1(result.as.owned_bytes.data, result.as.owned_bytes.length, error, sizeof(error));
        if (result.as.owned_bytes.release) {
          result.as.owned_bytes.release(result.as.owned_bytes.context, result.as.owned_bytes.data, result.as.owned_bytes.length);
        }
        if (error[0]) out = jyt_result_error_cstr("native_row_batch_invalid", error);
        else out = jyt_result_ok_take(batch);
      } else if (result.tag == JYT_NATIVE_VALUE_BYTES) {
        JytValue batch = jyt_row_batch_materialize_hrb1(result.as.bytes.data, result.as.bytes.length, error, sizeof(error));
        if (error[0]) out = jyt_result_error_cstr("native_row_batch_invalid", error);
        else out = jyt_result_ok_take(batch);
      } else {
        JytValue discarded = jyt_native_value_to_hey(&result, error, sizeof(error));
        jyt_value_release(discarded);
        out = jyt_result_error_cstr("native_row_batch_invalid", "row batch call requires a native function returning bytes or owned_bytes");
      }
    } else {
      JytValue converted_result = jyt_native_value_to_hey(&result, error, sizeof(error));
      if (error[0]) out = jyt_result_error_cstr("native_result_unsupported", error);
      else out = jyt_result_ok_take(converted_result);
    }
  }
  if (args_are_records) {
    for (size_t i = 0; i < populated_args; i++) jyt_value_release(arg_elems[i]);
  }
  if (arguments && arguments != stack_args) free(arguments);

  jyt_native_call_leave(entry, shard);
  return out;
}

JytValue jyt_native_call_builtin(JytValue handle_value, JytValue function_value, JytValue arguments_value, JytValue allow_blocking_value) {
  JytFrameCleanup argument_frame; void *argument_slots[]={&handle_value,&function_value,&arguments_value,&allow_blocking_value};
  jyt_frame_cleanup_push(&argument_frame, argument_slots, "VVVV", 4);
  JytValue out = jyt_native_call_dispatch_borrowed(
    &handle_value, &function_value, &arguments_value,
    allow_blocking_value.kind == JYT_BOOL && allow_blocking_value.as.bool_value,
    allow_blocking_value.kind == JYT_BOOL,
    0
  );
  jyt_value_release(handle_value); handle_value=jyt_nil(); jyt_value_release(function_value); function_value=jyt_nil();
  jyt_value_release(arguments_value); arguments_value=jyt_nil(); jyt_value_release(allow_blocking_value); allow_blocking_value=jyt_nil();
  jyt_frame_cleanup_pop(&argument_frame);
  return out;
}

static JytValue jyt_native_materialize_rows_builtin(JytValue bytes_value) {
  if (bytes_value.kind != JYT_BYTES) {
    jyt_value_release(bytes_value);
    return jyt_result_error_cstr("native_row_batch_invalid", "Native.materialize_rows expects a Bytes value");
  }
  char error[256] = {0};
  JytValue batch = jyt_row_batch_materialize_hrb1(
    jyt_bytes_value_data(&bytes_value),
    jyt_bytes_value_length(&bytes_value),
    error,
    sizeof(error)
  );
  jyt_value_release(bytes_value);
  if (error[0]) return jyt_result_error_cstr("native_row_batch_invalid", error);
  return jyt_result_ok_take(batch);
}

/* Drains in-flight calls and unloads the dynamic module while leaving the slot dormant for reuse. */
static void jyt_native_unload_locked_and_park(JytNativeLoadedExtension *entry, int free_strings) {
  entry->open_refs = 0;
  atomic_store_explicit(&entry->closing, 1, memory_order_seq_cst);
  atomic_store_explicit(&entry->handle_id, 0, memory_order_seq_cst);
  while (jyt_native_active_calls_total(entry) != 0u) {
    pthread_cond_wait(&entry->idle_cond, &jyt_native_registry_mutex);
  }
  void *mod = entry->module;
  const JytNativeExtensionV1 *ext = atomic_load_explicit(&entry->extension, memory_order_relaxed);
  pthread_mutex_unlock(&jyt_native_registry_mutex);

  if (ext && ext->shutdown) ext->shutdown();
  jyt_native_module_close(mod);

  pthread_mutex_lock(&jyt_native_registry_mutex);
  entry->module = NULL;
  atomic_store_explicit(&entry->extension, NULL, memory_order_release);
  free(entry->fn_table);
  entry->fn_table = NULL;
  entry->fn_table_mask = 0u;
  if (free_strings) {
    free(entry->path); entry->path = NULL;
    free(entry->resolved_path); entry->resolved_path = NULL;
    free(entry->descriptor_symbol); entry->descriptor_symbol = NULL;
  }
  while (jyt_native_active_calls_total(entry) != 0u) {
    pthread_cond_wait(&entry->idle_cond, &jyt_native_registry_mutex);
  }
  atomic_store_explicit(&entry->closing, 0, memory_order_seq_cst);
}

JytValue jyt_native_close_builtin(JytValue handle_value) {
  if (handle_value.kind != JYT_INT) {
    jyt_value_release(handle_value);
    return jyt_result_error_cstr("native_handle_invalid", "Native.close expects an integer extension handle");
  }
  long handle_id = handle_value.as.int_value;
  pthread_mutex_lock(&jyt_native_registry_mutex);
  JytNativeLoadedExtension *entry = jyt_native_find_locked(handle_id);
  if (!entry) {
    pthread_mutex_unlock(&jyt_native_registry_mutex);
    jyt_value_release(handle_value);
    return jyt_result_error_cstr("native_handle_closed", "native extension handle is not open");
  }
  if (entry->resident) {
    pthread_mutex_unlock(&jyt_native_registry_mutex);
    jyt_value_release(handle_value);
    return jyt_result_error_cstr("native_resident", "a Hey-compiled library is resident: its code may still be running, so it is never closed");
  }
  if (entry->open_refs > 1) {
    entry->open_refs--;
    pthread_mutex_unlock(&jyt_native_registry_mutex);
    jyt_value_release(handle_value);
    return jyt_result_ok_take(jyt_bool(1));
  }
  jyt_native_unload_locked_and_park(entry, 0);
  pthread_mutex_unlock(&jyt_native_registry_mutex);
  jyt_value_release(handle_value);
  return jyt_result_ok_take(jyt_bool(1));
}

JYT_RT_INTERNAL void jyt_native_loader_shutdown(void) {
  pthread_mutex_lock(&jyt_native_registry_mutex);
  for (;;) {
    JytNativeLoadedExtension *target = NULL;
    for (JytNativeLoadedExtension *entry = atomic_load_explicit(&jyt_native_registry, memory_order_relaxed); entry;
         entry = atomic_load_explicit(&entry->next, memory_order_relaxed)) {
      if (entry->module != NULL && !entry->resident && !atomic_load_explicit(&entry->closing, memory_order_relaxed)) {
        target = entry;
        break;
      }
    }
    if (!target) break;
    jyt_native_unload_locked_and_park(target, 1);
  }
  for (JytNativeLoadedExtension *entry = atomic_load_explicit(&jyt_native_registry, memory_order_relaxed); entry;
       entry = atomic_load_explicit(&entry->next, memory_order_relaxed)) {
    if (entry->module == NULL && !entry->resident && !atomic_load_explicit(&entry->closing, memory_order_relaxed)) {
      free(entry->path); entry->path = NULL;
      free(entry->resolved_path); entry->resolved_path = NULL;
      free(entry->descriptor_symbol); entry->descriptor_symbol = NULL;
    }
  }
  pthread_mutex_unlock(&jyt_native_registry_mutex);
}


JytValue *jyt_llvm_native_open_value(JytValue *path, JytValue *descriptor) {
  return jyt_llvm_box_value(jyt_native_open_builtin(
    path ? jyt_value_clone(*path) : jyt_nil(),
    descriptor ? jyt_value_clone(*descriptor) : jyt_nil()
  ));
}

JytValue *jyt_llvm_native_status_value(JytValue *handle) {
  return jyt_llvm_box_value(jyt_native_status_builtin(handle ? jyt_value_clone(*handle) : jyt_nil()));
}

JytValue *jyt_llvm_native_call_value(JytValue *handle, JytValue *function, JytValue *arguments, JytValue *allow_blocking) {
  return jyt_llvm_box_value(jyt_native_call_dispatch_borrowed(
    handle, function, arguments,
    allow_blocking && allow_blocking->kind == JYT_BOOL && allow_blocking->as.bool_value,
    allow_blocking && allow_blocking->kind == JYT_BOOL,
    0
  ));
}

JytValue *jyt_llvm_native_call_nonblocking_value(JytValue *handle, JytValue *function, JytValue *arguments) {
  return jyt_llvm_box_value(jyt_native_call_dispatch_borrowed(handle, function, arguments, 0, 1, 0));
}

JytValue *jyt_llvm_native_call_blocking_value(JytValue *handle, JytValue *function, JytValue *arguments) {
  return jyt_llvm_box_value(jyt_native_call_dispatch_borrowed(handle, function, arguments, 1, 1, 0));
}

JytValue *jyt_llvm_native_materialize_rows_value(JytValue *bytes) {
  return jyt_llvm_box_value(jyt_native_materialize_rows_builtin(bytes ? jyt_value_clone(*bytes) : jyt_nil()));
}

JytValue *jyt_llvm_native_call_rows_nonblocking_value(JytValue *handle, JytValue *function, JytValue *arguments) {
  return jyt_llvm_box_value(jyt_native_call_dispatch_borrowed(handle, function, arguments, 0, 1, 1));
}

JytValue *jyt_llvm_native_call_rows_blocking_value(JytValue *handle, JytValue *function, JytValue *arguments) {
  return jyt_llvm_box_value(jyt_native_call_dispatch_borrowed(handle, function, arguments, 1, 1, 1));
}

JytValue *jyt_llvm_native_close_value(JytValue *handle) {
  return jyt_llvm_box_value(jyt_native_close_builtin(handle ? jyt_value_clone(*handle) : jyt_nil()));
}

/* ============================================================================
 * Static Native ABI v2 Wrapper Bridge (L-IMP-30..33, L-ARC-48)
 * Opaque pointers only at the C header boundary; zero dynamic dlopen.
 * ============================================================================ */

JYT_NATIVE_EXPORT void jyt_native_v2_fail(const char *message) {
  const char *msg = message ? message : "native ABI v2 error";
  jyt_fail(jyt_string_from_range(msg, strlen(msg)));
}

JYT_NATIVE_EXPORT JytNativeUtf8View jyt_native_v2_utf8_view(const void *jyt_str_ptr) {
  JytNativeUtf8View out = { NULL, 0U };
  if (!jyt_str_ptr) {
    jyt_native_v2_fail("native utf8 argument is null");
    return out;
  }
  const JytStr *s = (const JytStr *)jyt_str_ptr;
  out.data = jyt_str_data(s);
  out.length = jyt_str_length(s);
  return out;
}

JYT_NATIVE_EXPORT JytNativeUtf8View jyt_native_v2_boxed_utf8_view(const void *boxed_ptr, int nullable) {
  JytNativeUtf8View out = { NULL, 0U };
  const JytValue *v = (const JytValue *)boxed_ptr;
  if (!v || v->kind == JYT_NIL) {
    if (nullable) return out;
    jyt_native_v2_fail("native utf8 argument cannot be nil");
    return out;
  }
  if (v->kind != JYT_STRING) {
    jyt_native_v2_fail("native utf8 argument expected String");
    return out;
  }
  out.data = jyt_string_value_data(v);
  out.length = jyt_string_value_length(v);
  return out;
}

JYT_NATIVE_EXPORT void *jyt_native_v2_return_utf8(JytNativeUtf8View view, int nullable) {
  if (!view.data) {
    if (nullable || view.length == 0U) {
      return jyt_llvm_box_value(nullable ? jyt_nil() : jyt_string_from_range("", 0U));
    }
    jyt_native_v2_fail("native utf8 return has null data pointer with non-zero length");
  }
  return jyt_llvm_box_value(jyt_string_from_range(view.data, view.length));
}

JYT_NATIVE_EXPORT JytNativeBytesView jyt_native_v2_bytes_view(const void *bytes_ptr) {
  JytNativeBytesView out = { NULL, 0U };
  const JytValue *v = (const JytValue *)bytes_ptr;
  if (!v || v->kind != JYT_BYTES) {
    jyt_native_v2_fail("native bytes argument expected Bytes");
    return out;
  }
  out.data = jyt_bytes_value_data(v);
  out.length = jyt_bytes_value_length(v);
  return out;
}

JYT_NATIVE_EXPORT JytNativeBytesView jyt_native_v2_boxed_bytes_view(const void *boxed_ptr, int nullable) {
  JytNativeBytesView out = { NULL, 0U };
  const JytValue *v = (const JytValue *)boxed_ptr;
  if (!v || v->kind == JYT_NIL) {
    if (nullable) return out;
    jyt_native_v2_fail("native bytes argument cannot be nil");
    return out;
  }
  if (v->kind != JYT_BYTES) {
    jyt_native_v2_fail("native bytes argument expected Bytes");
    return out;
  }
  out.data = jyt_bytes_value_data(v);
  out.length = jyt_bytes_value_length(v);
  return out;
}

JYT_NATIVE_EXPORT void *jyt_native_v2_return_bytes(JytNativeBytesView view, int nullable) {
  if (!view.data) {
    if (nullable) return jyt_llvm_box_value(jyt_nil());
    if (view.length != 0U) {
      jyt_native_v2_fail("native bytes return has null data pointer with non-zero length");
    }
    return jyt_llvm_box_value(jyt_bytes_from_parts((const unsigned char *)"", 0U));
  }
  return jyt_llvm_box_value(jyt_bytes_from_parts(view.data, view.length));
}

JYT_NATIVE_EXPORT void *jyt_native_v2_return_owned_bytes(JytNativeOwnedBytes owned, int nullable) {
  if (!owned.data) {
    if (nullable) return jyt_llvm_box_value(jyt_nil());
    if (owned.length != 0U) {
      jyt_native_v2_fail("native owned-bytes return has null data pointer with non-zero length");
    }
    return jyt_llvm_box_value(jyt_bytes_from_parts((const unsigned char *)"", 0U));
  }
  JytValue out = jyt_bytes_from_parts(owned.data, owned.length);
  if (owned.release) {
    owned.release(owned.context, owned.data, owned.length);
  }
  return jyt_llvm_box_value(out);
}

JYT_NATIVE_EXPORT JytNativeHandle jyt_native_v2_boxed_handle(const void *boxed_ptr, int nullable) {
  JytValue val = jyt_mi_peek_value((const JytValue *)boxed_ptr);
  if (val.kind == JYT_NIL) {
    if (nullable) return (JytNativeHandle)0;
    jyt_native_v2_fail("native handle argument cannot be nil");
    return (JytNativeHandle)0;
  }
  if (val.kind == JYT_NATIVE_HANDLE && val.as.native_handle_value) {
    JytNativeHandleBox *box = val.as.native_handle_value;
    pthread_mutex_lock(&box->close_mutex);
    int is_closed = atomic_load_explicit(&box->closed, memory_order_acquire);
    void *ptr = box->ptr;
    pthread_mutex_unlock(&box->close_mutex);
    if (is_closed) {
      char msg[256];
      snprintf(msg, sizeof(msg), "native handle use-after-close: handle of type %s is already closed",
               box->type_name ? box->type_name : "<unknown>");
      jyt_native_v2_fail(msg);
      return (JytNativeHandle)0;
    }
    return (JytNativeHandle)(uintptr_t)ptr;
  }
  if (val.kind != JYT_INT || val.as.int_value < 0) {
    jyt_native_v2_fail("native handle argument expected non-negative Int or typed native handle");
    return (JytNativeHandle)0;
  }
  return (JytNativeHandle)(uintptr_t)val.as.int_value;
}

JYT_NATIVE_EXPORT void *jyt_native_v2_return_handle_nullable(JytNativeHandle handle) {
  if (handle == (JytNativeHandle)0) {
    return jyt_llvm_box_value(jyt_nil());
  }
  if (handle > (JytNativeHandle)LONG_MAX) {
    jyt_native_v2_fail("native handle return exceeds Hey Int range");
  }
  return jyt_llvm_box_value(jyt_int((long)handle));
}

/* ============================================================================
 * Typed Native FFI Handles with Runtime Type-ID Tag Checking (L-TYP-08)
 * ============================================================================ */

static uint64_t jyt_native_handle_fnv1a64(const char *type_name) {
  uint64_t hash = UINT64_C(14695981039346656037);
  if (!type_name) return hash;
  for (const unsigned char *p = (const unsigned char *)type_name; *p != 0u; p++) {
    hash ^= (uint64_t)(*p);
    hash *= UINT64_C(1099511628211);
  }
  return hash;
}

static const char *jyt_native_value_kind_label(JytKind kind) {
  switch (kind) {
    case JYT_NIL: return "nil";
    case JYT_STRING: return "string";
    case JYT_INT: return "integer";
    case JYT_BIGINT: return "integer";
    case JYT_BOOL: return "boolean";
    case JYT_FLOAT: return "float";
    case JYT_BYTES: return "bytes";
    case JYT_JSON: return "object";
    case JYT_ARRAY: return "array";
    case JYT_ACTOR: return "actor";
    case JYT_IO_HANDLE: return "io_handle";
    case JYT_CALLABLE: return "callable";
    case JYT_ACTOR_DEFINITION: return "actor_definition";
    case JYT_SECRET: return "secret";
    case JYT_TENSOR: return "tensor";
    case JYT_NATIVE_HANDLE: return "native_handle";
    case JYT_STOP: return "stop";
    default: return "unknown";
  }
}

static int jyt_native_handle_box_close_impl(JytNativeHandleBox *box) {
  if (!box) return 0;
  pthread_mutex_lock(&box->close_mutex);
  if (atomic_load_explicit(&box->closed, memory_order_acquire) != 0) {
    pthread_mutex_unlock(&box->close_mutex);
    return 0;
  }
  atomic_store_explicit(&box->closed, 1, memory_order_release);
  void *ptr = box->ptr;
  JytNativeHandleFinalizer fin = box->finalizer;
  box->ptr = NULL;
  box->finalizer = NULL;
  pthread_mutex_unlock(&box->close_mutex);
  if (fin) {
    fin(ptr);
  }
  return 1;
}

static void jyt_native_handle_box_retain(JytNativeHandleBox *box) {
  if (box) atomic_fetch_add_explicit(&box->refs, 1u, memory_order_relaxed);
}

static void jyt_native_handle_box_release(JytNativeHandleBox *box) {
  if (!box || atomic_fetch_sub_explicit(&box->refs, 1u, memory_order_acq_rel) != 1u) return;
  jyt_native_handle_box_close_impl(box);
  pthread_mutex_destroy(&box->close_mutex);
  free(box->type_name);
  free(box);
}

static int jyt_native_handle_box_equal(JytValue left, JytValue right) {
  return left.kind == JYT_NATIVE_HANDLE && right.kind == JYT_NATIVE_HANDLE &&
         left.as.native_handle_value == right.as.native_handle_value;
}

static char *jyt_native_handle_box_to_cstr(JytNativeHandleBox *box) {
  if (!box) return jyt_strdup("#<native_handle:nil>");
  const char *tname = box->type_name ? box->type_name : "<unknown>";
  int is_closed = atomic_load_explicit(&box->closed, memory_order_acquire);
  size_t cap = strlen(tname) + 40u;
  char *buf = (char *)jyt_xmalloc(cap);
  snprintf(buf, cap, is_closed ? "#<native_handle:%s:closed>" : "#<native_handle:%s>", tname);
  return buf;
}

static const JytRtNativeHandleOps jyt_rt_native_handle_ops_table = {
  jyt_native_handle_box_retain,
  jyt_native_handle_box_release,
  jyt_native_handle_box_equal,
  jyt_native_handle_box_to_cstr
};

#if defined(__GNUC__) || defined(__clang__)
__attribute__((constructor))
#endif
static void jyt_native_handle_ensure_ops(void) {
  if (__builtin_expect(jyt_rt_native_handle_ops == NULL, 0)) {
    jyt_rt_native_handle_ops = &jyt_rt_native_handle_ops_table;
  }
}

JYT_NATIVE_EXPORT uint64_t jyt_native_v2_handle_type_id(const char *type_name) {
  return jyt_native_handle_fnv1a64(type_name);
}

JYT_NATIVE_EXPORT JytValue jyt_native_v2_handle_new_typed(const char *type_name, void *ptr, JytNativeHandleFinalizer fin) {
  jyt_native_handle_ensure_ops();
  if (!type_name || type_name[0] == '\0') {
    jyt_native_v2_fail("native typed handle requires a non-empty type_name");
    return jyt_nil();
  }
  JytNativeHandleBox *box = (JytNativeHandleBox *)jyt_xmalloc(sizeof(*box));
  atomic_init(&box->refs, 1u);
  box->type_id = jyt_native_handle_fnv1a64(type_name);
  box->type_name = jyt_strdup(type_name);
  box->ptr = ptr;
  box->finalizer = fin;
  pthread_mutex_init(&box->close_mutex, NULL);
  atomic_init(&box->closed, 0);

  JytValue out;
  memset(&out, 0, sizeof(out));
  out.kind = JYT_NATIVE_HANDLE;
  out.box_refs = 0u;
  out.as.native_handle_value = box;
  return out;
}

static int jyt_native_handle_unwrap_impl(JytValue val, const char *expected_type_name, void **out_ptr, int consume) {
  if (out_ptr) *out_ptr = NULL;
  if (!expected_type_name || expected_type_name[0] == '\0') {
    jyt_native_v2_fail("native handle unwrap requires a non-empty expected_type_name");
    return 0;
  }
  if (val.kind != JYT_NATIVE_HANDLE || !val.as.native_handle_value) {
    char msg[256];
    snprintf(msg, sizeof(msg),
             "native handle type mismatch: expected=%s actual=%s (not a typed native handle)",
             expected_type_name, jyt_native_value_kind_label(val.kind));
    jyt_native_v2_fail(msg);
    return 0;
  }
  JytNativeHandleBox *box = val.as.native_handle_value;
  uint64_t expected_id = jyt_native_handle_fnv1a64(expected_type_name);
  const char *actual_name = box->type_name ? box->type_name : "<unknown>";
  if (box->type_id != expected_id || strcmp(actual_name, expected_type_name) != 0) {
    char msg[256];
    snprintf(msg, sizeof(msg),
             "native handle type mismatch: expected=%s actual=%s",
             expected_type_name, actual_name);
    jyt_native_v2_fail(msg);
    return 0;
  }
  pthread_mutex_lock(&box->close_mutex);
  int is_closed = atomic_load_explicit(&box->closed, memory_order_acquire);
  void *ptr = box->ptr;
  if (!is_closed && consume) {
    atomic_store_explicit(&box->closed, 1, memory_order_release);
    box->ptr = NULL;
    box->finalizer = NULL;
  }
  pthread_mutex_unlock(&box->close_mutex);
  if (is_closed) {
    char msg[256];
    snprintf(msg, sizeof(msg),
             "native handle use-after-close: expected=%s actual=%s is already closed",
             expected_type_name, actual_name);
    jyt_native_v2_fail(msg);
    return 0;
  }
  if (out_ptr) *out_ptr = ptr;
  return 1;
}

JYT_NATIVE_EXPORT int jyt_native_v2_handle_unwrap_typed(JytValue val, const char *expected_type_name, void **out_ptr) {
  return jyt_native_handle_unwrap_impl(val, expected_type_name, out_ptr, 0);
}

JYT_NATIVE_EXPORT const char *jyt_native_v2_handle_type_name(JytValue val) {
  if (val.kind != JYT_NATIVE_HANDLE || !val.as.native_handle_value) return NULL;
  return val.as.native_handle_value->type_name;
}

JYT_NATIVE_EXPORT int jyt_native_v2_handle_close(JytValue val) {
  if (val.kind != JYT_NATIVE_HANDLE || !val.as.native_handle_value) {
    char msg[256];
    snprintf(msg, sizeof(msg),
             "native handle close expects a typed native handle, got actual=%s",
             jyt_native_value_kind_label(val.kind));
    jyt_native_v2_fail(msg);
    return 0;
  }
  return jyt_native_handle_box_close_impl(val.as.native_handle_value);
}

JYT_NATIVE_EXPORT void *jyt_native_v2_handle_new_typed_boxed(const char *type_name, JytNativeHandle handle, JytNativeHandleFinalizer fin, int nullable) {
  if (handle == (JytNativeHandle)0 && nullable) {
    return jyt_llvm_box_value(jyt_nil());
  }
  return jyt_llvm_box_value(jyt_native_v2_handle_new_typed(type_name, (void *)(uintptr_t)handle, fin));
}

JYT_NATIVE_EXPORT JytNativeHandle jyt_native_v2_handle_unwrap_typed_boxed(const void *boxed_ptr, const char *expected_type_name, int nullable) {
  JytValue val = jyt_mi_peek_value((const JytValue *)boxed_ptr);
  if (val.kind == JYT_NIL && nullable) {
    return (JytNativeHandle)0;
  }
  void *ptr = NULL;
  if (!jyt_native_handle_unwrap_impl(val, expected_type_name, &ptr, 0)) {
    return (JytNativeHandle)0;
  }
  return (JytNativeHandle)(uintptr_t)ptr;
}

JYT_NATIVE_EXPORT JytNativeHandle jyt_native_v2_handle_unwrap_typed_consume_boxed(const void *boxed_ptr, const char *expected_type_name, int nullable) {
  JytValue val = jyt_mi_peek_value((const JytValue *)boxed_ptr);
  if (val.kind == JYT_NIL && nullable) {
    return (JytNativeHandle)0;
  }
  void *ptr = NULL;
  if (!jyt_native_handle_unwrap_impl(val, expected_type_name, &ptr, 1)) {
    return (JytNativeHandle)0;
  }
  return (JytNativeHandle)(uintptr_t)ptr;
}

JYT_NATIVE_EXPORT const char *jyt_native_v2_handle_type_name_boxed(const void *boxed_ptr) {
  return jyt_native_v2_handle_type_name(jyt_mi_peek_value((const JytValue *)boxed_ptr));
}

JYT_NATIVE_EXPORT int jyt_native_v2_handle_close_boxed(const void *boxed_ptr) {
  return jyt_native_v2_handle_close(jyt_mi_peek_value((const JytValue *)boxed_ptr));
}

/* ABI v2 compatibility entrypoints for prebuilt jyt_* native packages. */
JYT_NATIVE_EXPORT void hey_native_v2_fail(const char *message) {
  jyt_native_v2_fail(message);
}
JYT_NATIVE_EXPORT JytNativeUtf8View hey_native_v2_utf8_view(const void *jyt_str_ptr) {
  return jyt_native_v2_utf8_view(jyt_str_ptr);
}
JYT_NATIVE_EXPORT JytNativeUtf8View hey_native_v2_boxed_utf8_view(const void *boxed_ptr, int nullable) {
  return jyt_native_v2_boxed_utf8_view(boxed_ptr, nullable);
}
JYT_NATIVE_EXPORT void *hey_native_v2_return_utf8(JytNativeUtf8View view, int nullable) {
  return jyt_native_v2_return_utf8(view, nullable);
}
JYT_NATIVE_EXPORT JytNativeBytesView hey_native_v2_bytes_view(const void *bytes_ptr) {
  return jyt_native_v2_bytes_view(bytes_ptr);
}
JYT_NATIVE_EXPORT JytNativeBytesView hey_native_v2_boxed_bytes_view(const void *boxed_ptr, int nullable) {
  return jyt_native_v2_boxed_bytes_view(boxed_ptr, nullable);
}
JYT_NATIVE_EXPORT void *hey_native_v2_return_bytes(JytNativeBytesView view, int nullable) {
  return jyt_native_v2_return_bytes(view, nullable);
}
JYT_NATIVE_EXPORT void *hey_native_v2_return_owned_bytes(JytNativeOwnedBytes owned, int nullable) {
  return jyt_native_v2_return_owned_bytes(owned, nullable);
}
JYT_NATIVE_EXPORT JytNativeHandle hey_native_v2_boxed_handle(const void *boxed_ptr, int nullable) {
  return jyt_native_v2_boxed_handle(boxed_ptr, nullable);
}
JYT_NATIVE_EXPORT void *hey_native_v2_return_handle_nullable(JytNativeHandle handle) {
  return jyt_native_v2_return_handle_nullable(handle);
}
JYT_NATIVE_EXPORT uint64_t hey_native_v2_handle_type_id(const char *type_name) {
  return jyt_native_v2_handle_type_id(type_name);
}
JYT_NATIVE_EXPORT void *hey_native_v2_handle_new_typed_boxed(const char *type_name, JytNativeHandle handle, JytNativeHandleFinalizer fin, int nullable) {
  return jyt_native_v2_handle_new_typed_boxed(type_name, handle, fin, nullable);
}
JYT_NATIVE_EXPORT JytNativeHandle hey_native_v2_handle_unwrap_typed_boxed(const void *boxed_ptr, const char *expected_type_name, int nullable) {
  return jyt_native_v2_handle_unwrap_typed_boxed(boxed_ptr, expected_type_name, nullable);
}
JYT_NATIVE_EXPORT JytNativeHandle hey_native_v2_handle_unwrap_typed_consume_boxed(const void *boxed_ptr, const char *expected_type_name, int nullable) {
  return jyt_native_v2_handle_unwrap_typed_consume_boxed(boxed_ptr, expected_type_name, nullable);
}
JYT_NATIVE_EXPORT const char *hey_native_v2_handle_type_name_boxed(const void *boxed_ptr) {
  return jyt_native_v2_handle_type_name_boxed(boxed_ptr);
}
JYT_NATIVE_EXPORT int hey_native_v2_handle_close_boxed(const void *boxed_ptr) {
  return jyt_native_v2_handle_close_boxed(boxed_ptr);
}

typedef void (*JytNativeV2BridgeFn)(void);
#if defined(__ELF__) && defined(__has_attribute)
#if __has_attribute(retain)
#define JYT_NATIVE_V2_KEEP __attribute__((used, retain))
#else
#define JYT_NATIVE_V2_KEEP __attribute__((used))
#endif
#elif defined(__GNUC__) || defined(__clang__)
#define JYT_NATIVE_V2_KEEP __attribute__((used))
#else
#define JYT_NATIVE_V2_KEEP
#endif
static const JytNativeV2BridgeFn JYT_NATIVE_V2_KEEP jyt_native_v2_abi_bridge_table[] = {
  (JytNativeV2BridgeFn)jyt_native_v2_fail,
  (JytNativeV2BridgeFn)jyt_native_v2_utf8_view,
  (JytNativeV2BridgeFn)jyt_native_v2_boxed_utf8_view,
  (JytNativeV2BridgeFn)jyt_native_v2_return_utf8,
  (JytNativeV2BridgeFn)jyt_native_v2_bytes_view,
  (JytNativeV2BridgeFn)jyt_native_v2_boxed_bytes_view,
  (JytNativeV2BridgeFn)jyt_native_v2_return_bytes,
  (JytNativeV2BridgeFn)jyt_native_v2_return_owned_bytes,
  (JytNativeV2BridgeFn)jyt_native_v2_boxed_handle,
  (JytNativeV2BridgeFn)jyt_native_v2_return_handle_nullable,
  (JytNativeV2BridgeFn)jyt_native_v2_handle_type_id,
  (JytNativeV2BridgeFn)jyt_native_v2_handle_new_typed,
  (JytNativeV2BridgeFn)jyt_native_v2_handle_unwrap_typed,
  (JytNativeV2BridgeFn)jyt_native_v2_handle_type_name,
  (JytNativeV2BridgeFn)jyt_native_v2_handle_close,
  (JytNativeV2BridgeFn)jyt_native_v2_handle_new_typed_boxed,
  (JytNativeV2BridgeFn)jyt_native_v2_handle_unwrap_typed_boxed,
  (JytNativeV2BridgeFn)jyt_native_v2_handle_unwrap_typed_consume_boxed,
  (JytNativeV2BridgeFn)jyt_native_v2_handle_type_name_boxed,
  (JytNativeV2BridgeFn)jyt_native_v2_handle_close_boxed,
  (JytNativeV2BridgeFn)hey_native_v2_fail,
  (JytNativeV2BridgeFn)hey_native_v2_utf8_view,
  (JytNativeV2BridgeFn)hey_native_v2_boxed_utf8_view,
  (JytNativeV2BridgeFn)hey_native_v2_return_utf8,
  (JytNativeV2BridgeFn)hey_native_v2_bytes_view,
  (JytNativeV2BridgeFn)hey_native_v2_boxed_bytes_view,
  (JytNativeV2BridgeFn)hey_native_v2_return_bytes,
  (JytNativeV2BridgeFn)hey_native_v2_return_owned_bytes,
  (JytNativeV2BridgeFn)hey_native_v2_boxed_handle,
  (JytNativeV2BridgeFn)hey_native_v2_return_handle_nullable,
  (JytNativeV2BridgeFn)hey_native_v2_handle_type_id,
  (JytNativeV2BridgeFn)hey_native_v2_handle_new_typed_boxed,
  (JytNativeV2BridgeFn)hey_native_v2_handle_unwrap_typed_boxed,
  (JytNativeV2BridgeFn)hey_native_v2_handle_unwrap_typed_consume_boxed,
  (JytNativeV2BridgeFn)hey_native_v2_handle_type_name_boxed,
  (JytNativeV2BridgeFn)hey_native_v2_handle_close_boxed
};
static const void *volatile JYT_NATIVE_V2_KEEP jyt_native_v2_abi_bridge_anchor = NULL;

static void JYT_NATIVE_V2_KEEP jyt_native_v2_retain_bridge(void) {
  jyt_native_v2_abi_bridge_anchor = (const void *)jyt_native_v2_abi_bridge_table;
}


