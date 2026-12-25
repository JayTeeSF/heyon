// SPDX-License-Identifier: Apache-2.0
#include "hey_rt_internal.h"

struct HeyNativeHandleBox {
  atomic_size_t refs;
  uint64_t type_id;
  char *type_name;
  void *ptr;
  HeyNativeHandleFinalizer finalizer;
  pthread_mutex_t close_mutex;
  _Atomic int closed;
};


/* THE REGISTRY'S READ PATH TAKES NO LOCK.
 *
 * Native.open, Native.close and Native.status change or report the registry under
 * hey_native_registry_mutex. Native.call only reads it, with atomics, so calls from many threads do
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
 *   4. A call and a close/reuse cannot miss each other: `hey_native_call_enter` increments `active_calls`
 *      and then re-checks both `closing == 0` and `handle_id == requested` with `seq_cst` ordering. */
#define HEY_NATIVE_CALL_SHARDS 64u

typedef struct HeyNativeCallShard {
  _Alignas(HEY_ALLOC_SHARD_LINE) _Atomic size_t count;
  char pad[HEY_ALLOC_SHARD_LINE - sizeof(_Atomic size_t)];
} HeyNativeCallShard;

_Static_assert(sizeof(HeyNativeCallShard) == HEY_ALLOC_SHARD_LINE,
               "HeyNativeCallShard must occupy one cacheline");

typedef struct HeyNativeFnSlot {
  uint64_t hash;
  const char *name;
  size_t name_len;
  size_t index;
} HeyNativeFnSlot;

typedef struct HeyNativeLoadedExtension {
  _Atomic long handle_id;
  void *module;
  _Atomic(const HeyNativeExtensionV1 *) extension;
  HeyNativeFnSlot *fn_table;
  size_t fn_table_mask;
  char *path;
  char *resolved_path;
  char *descriptor_symbol;
  size_t open_refs;
  _Atomic int closing;
  HeyNativeCallShard *call_shards;
  pthread_mutex_t invoke_mutex;
  pthread_cond_t idle_cond;
  /* A library with a HEY_NATIVE_FUNCTION_HEY_ABI function (Hey-compiled code) is resident: code it handed out
   * (an actor it spawned, a function value) may still run, so it is never closed, not even at shutdown. */
  int resident;
  struct HeyNativeLoadedExtension *_Atomic next;
} HeyNativeLoadedExtension;

static pthread_mutex_t hey_native_registry_mutex = PTHREAD_MUTEX_INITIALIZER;
static HeyNativeLoadedExtension *_Atomic hey_native_registry = NULL;
static long hey_native_next_handle = 1;
static HeyNativeJitCompileFn hey_native_jit_compile_hook = NULL;
static _Atomic uint32_t hey_native_shard_next = ATOMIC_VAR_INIT(0);
static _Thread_local uint32_t hey_native_tls_shard = UINT32_MAX;

static inline size_t hey_native_thread_shard(void) {
  uint32_t idx = hey_native_tls_shard;
  if (__builtin_expect(idx == UINT32_MAX, 0)) {
    idx = atomic_fetch_add_explicit(&hey_native_shard_next, 1u, memory_order_relaxed) & (HEY_NATIVE_CALL_SHARDS - 1u);
    hey_native_tls_shard = idx;
  }
  return (size_t)idx;
}

static HeyNativeCallShard *hey_native_alloc_call_shards(void) {
  size_t bytes = HEY_NATIVE_CALL_SHARDS * sizeof(HeyNativeCallShard);
  void *mem = NULL;
#if !defined(_WIN32)
  if (posix_memalign(&mem, HEY_ALLOC_SHARD_LINE, bytes) != 0 || !mem) {
    fprintf(stderr, "hey: out of memory\n");
    abort();
  }
#else
  mem = hey_xmalloc(bytes);
#endif
  memset(mem, 0, bytes);
  return (HeyNativeCallShard *)mem;
}

static size_t hey_native_active_calls_total(const HeyNativeLoadedExtension *entry) {
  if (!entry || !entry->call_shards) return 0u;
  size_t total = 0u;
  for (size_t i = 0; i < HEY_NATIVE_CALL_SHARDS; i++) {
    total += atomic_load_explicit(&entry->call_shards[i].count, memory_order_seq_cst);
  }
  return total;
}

static uint64_t hey_native_fn_hash(const char *name, size_t len) {
  uint64_t h = 1469598103934665603ULL;
  for (size_t i = 0; i < len; i++) {
    h ^= (unsigned char)name[i];
    h *= 1099511628211ULL;
  }
  return h;
}

static void hey_native_build_fn_table(const HeyNativeExtensionV1 *ext, HeyNativeFnSlot **table_out, size_t *mask_out) {
  *table_out = NULL;
  *mask_out = 0u;
  if (!ext || ext->function_count == 0u) return;
  size_t cap = 16u;
  while (cap < ext->function_count * 2u) cap <<= 1u;
  HeyNativeFnSlot *table = (HeyNativeFnSlot *)calloc(cap, sizeof(HeyNativeFnSlot));
  if (!table) {
    fprintf(stderr, "hey: out of memory\n");
    abort();
  }
  size_t mask = cap - 1u;
  for (size_t i = 0; i < ext->function_count; i++) {
    const char *name = ext->functions[i].name;
    if (!name) continue;
    size_t len = strlen(name);
    uint64_t h = hey_native_fn_hash(name, len);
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

void hey_native_register_jit_compiler(HeyNativeJitCompileFn fn) {
  hey_native_jit_compile_hook = fn;
}

static int hey_native_jit_enabled(void) {
  if (!hey_native_jit_compile_hook) return 0;
  const char *disabled = getenv("HEY_REPL_DISABLE_JIT");
  if (disabled && disabled[0] == '1' && disabled[1] == '\0') return 0;
  return 1;
}

static int hey_native_value_tag_valid(uint32_t tag, int allow_owned_bytes, int hey_abi) {
  if (tag <= HEY_NATIVE_VALUE_BYTES) return 1;
  if (allow_owned_bytes && tag == HEY_NATIVE_VALUE_OWNED_BYTES) return 1;
  if (tag == HEY_NATIVE_VALUE_HANDLE) return 1;
  if (hey_abi && tag == HEY_NATIVE_VALUE_HEY) return 1;
  return 0;
}

static int hey_native_descriptor_valid(const HeyNativeExtensionV1 *extension) {
  if (!extension || extension->abi_version != HEY_NATIVE_ABI_VERSION ||
      !extension->package_name || !extension->package_version ||
      !extension->functions || !extension->invoke || extension->function_count == 0) return 0;
  for (size_t i = 0; i < extension->function_count; i++) {
    const HeyNativeFunctionV1 *function = &extension->functions[i];
    int hey_abi = (function->flags & HEY_NATIVE_FUNCTION_HEY_ABI) != 0;
    if (!function->name || !function->symbol || !function->signature ||
        (function->argument_count && !function->argument_tags) ||
        !hey_native_value_tag_valid(function->return_tag, 1, hey_abi)) return 0;
    for (size_t j = 0; j < function->argument_count; j++) {
      if (!hey_native_value_tag_valid(function->argument_tags[j], 0, hey_abi) ||
          function->argument_tags[j] == HEY_NATIVE_VALUE_NIL ||
          function->argument_tags[j] == HEY_NATIVE_VALUE_OWNED_BYTES) return 0;
    }
  }
  return 1;
}

static void *hey_native_module_open(const char *path, char *error, size_t error_len) {
#if defined(_WIN32)
  (void)path;
  snprintf(error, error_len, "native extension loading is not yet available in the Win32 runtime");
  return NULL;
#else
  dlerror();
  void *module = dlopen(path, RTLD_NOW | RTLD_LOCAL);
  if (module) {
    hey_rt_register_shutdown_hook(hey_native_loader_shutdown, 50);
  } else {
    const char *message = dlerror();
    snprintf(error, error_len, "%s", message ? message : "dlopen failed");
  }
  return module;
#endif
}

static void *hey_native_module_symbol(void *module, const char *symbol, char *error, size_t error_len) {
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

static void hey_native_module_close(void *module) {
#if !defined(_WIN32)
  if (module) dlclose(module);
#else
  (void)module;
#endif
}

static const char *hey_native_resolve_path(const char *path, char *buf, size_t buf_len) {
#if !defined(_WIN32)
  if (path && path[0] && buf_len >= (size_t)PATH_MAX && realpath(path, buf)) return buf;
#else
  (void)buf; (void)buf_len;
#endif
  return path ? path : "";
}

static HeyNativeLoadedExtension *hey_native_find_locked(long handle_id) {
  if (handle_id <= 0) return NULL;
  for (HeyNativeLoadedExtension *entry = atomic_load_explicit(&hey_native_registry, memory_order_relaxed); entry;
       entry = atomic_load_explicit(&entry->next, memory_order_relaxed)) {
    if (atomic_load_explicit(&entry->handle_id, memory_order_relaxed) == handle_id &&
        entry->open_refs > 0 && !atomic_load_explicit(&entry->closing, memory_order_relaxed)) {
      return entry;
    }
  }
  return NULL;
}

static HeyNativeLoadedExtension *hey_native_find_open_by_key_locked(const char *resolved_path, const char *symbol) {
  for (HeyNativeLoadedExtension *entry = atomic_load_explicit(&hey_native_registry, memory_order_relaxed); entry;
       entry = atomic_load_explicit(&entry->next, memory_order_relaxed)) {
    if (entry->open_refs > 0 && !atomic_load_explicit(&entry->closing, memory_order_relaxed) &&
        entry->resolved_path && strcmp(entry->resolved_path, resolved_path) == 0 &&
        entry->descriptor_symbol && strcmp(entry->descriptor_symbol, symbol) == 0) {
      return entry;
    }
  }
  return NULL;
}

static HeyNativeLoadedExtension *hey_native_find_dormant_locked(const char *resolved_path, const char *symbol) {
  HeyNativeLoadedExtension *fallback = NULL;
  for (HeyNativeLoadedExtension *entry = atomic_load_explicit(&hey_native_registry, memory_order_relaxed); entry;
       entry = atomic_load_explicit(&entry->next, memory_order_relaxed)) {
    if (entry->open_refs == 0 && entry->module == NULL && !entry->resident &&
        atomic_load_explicit(&entry->closing, memory_order_acquire) == 0 &&
        hey_native_active_calls_total(entry) == 0u) {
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
static void hey_native_call_leave(HeyNativeLoadedExtension *entry, size_t shard) {
  size_t prev = atomic_fetch_sub_explicit(&entry->call_shards[shard].count, 1u, memory_order_seq_cst);
  if (__builtin_expect(atomic_load_explicit(&entry->closing, memory_order_acquire) != 0, 0) && prev == 1u) {
    pthread_mutex_lock(&hey_native_registry_mutex);
    pthread_cond_broadcast(&entry->idle_cond);
    pthread_mutex_unlock(&hey_native_registry_mutex);
  }
}

/* A call enters the open entry for handle_id without a lock, or answers NULL when there is none. */
static HeyNativeLoadedExtension *hey_native_call_enter(long handle_id, size_t *shard_out) {
  if (handle_id <= 0) return NULL;
  size_t shard = hey_native_thread_shard();
  for (HeyNativeLoadedExtension *entry = atomic_load_explicit(&hey_native_registry, memory_order_acquire); entry;
       entry = atomic_load_explicit(&entry->next, memory_order_acquire)) {
    if (atomic_load_explicit(&entry->handle_id, memory_order_acquire) != handle_id) continue;
    atomic_fetch_add_explicit(&entry->call_shards[shard].count, 1u, memory_order_seq_cst);
    if (__builtin_expect(atomic_load_explicit(&entry->closing, memory_order_acquire) ||
                         atomic_load_explicit(&entry->handle_id, memory_order_relaxed) != handle_id, 0)) {
      hey_native_call_leave(entry, shard);
      return NULL;
    }
    if (shard_out) *shard_out = shard;
    return entry;
  }
  return NULL;
}

static const HeyNativeFunctionV1 *hey_native_find_function_fast(
  const HeyNativeLoadedExtension *entry,
  const HeyNativeExtensionV1 *extension,
  const char *name,
  size_t name_len,
  size_t *index_out
) {
  if (!extension || !name) return NULL;
  if (__builtin_expect(entry && entry->fn_table != NULL, 1)) {
    uint64_t h = hey_native_fn_hash(name, name_len);
    size_t mask = entry->fn_table_mask;
    size_t slot = (size_t)h & mask;
    for (;;) {
      const HeyNativeFnSlot *s = &entry->fn_table[slot];
      if (!s->name) return NULL;
      if (s->hash == h && s->name_len == name_len && (name_len == 0u || memcmp(s->name, name, name_len) == 0)) {
        if (index_out) *index_out = s->index;
        return &extension->functions[s->index];
      }
      slot = (slot + 1u) & mask;
    }
  }
  for (size_t i = 0; i < extension->function_count; i++) {
    const HeyNativeFunctionV1 *function = &extension->functions[i];
    if (function->name && strlen(function->name) == name_len &&
        (name_len == 0u || memcmp(function->name, name, name_len) == 0)) {
      if (index_out) *index_out = i;
      return function;
    }
  }
  return NULL;
}

static HeyValue hey_native_extension_status_value(const HeyNativeLoadedExtension *entry) {
  HeyJsonObject *out = hey_json_object_new();
  const HeyNativeExtensionV1 *extension = entry ? atomic_load_explicit(&entry->extension, memory_order_acquire) : NULL;
  long hid = entry ? atomic_load_explicit(&entry->handle_id, memory_order_relaxed) : 0;
  hey_json_object_set_take(out, "handle", hey_int(hid));
  hey_json_object_set_take(out, "path", hey_string(entry && entry->path ? entry->path : ""));
  hey_json_object_set_take(out, "descriptor_symbol", hey_string(entry && entry->descriptor_symbol ? entry->descriptor_symbol : ""));
  hey_json_object_set_take(out, "abi_version", hey_int(extension ? (long)extension->abi_version : 0));
  hey_json_object_set_take(out, "package", hey_string(extension && extension->package_name ? extension->package_name : ""));
  hey_json_object_set_take(out, "version", hey_string(extension && extension->package_version ? extension->package_version : ""));
  hey_json_object_set_take(out, "target", hey_string(extension && extension->target ? extension->target : ""));
  hey_json_object_set_take(out, "manifest_sha256", hey_string(extension && extension->manifest_sha256 ? extension->manifest_sha256 : ""));
  hey_json_object_set_take(out, "function_count", hey_int(extension ? (long)extension->function_count : 0));
  hey_json_object_set_take(out, "open_refs", hey_int(entry ? (long)entry->open_refs : 0));
  hey_json_object_set_take(out, "active_calls", hey_int(entry ? (long)hey_native_active_calls_total(entry) : 0));
  hey_json_object_set_take(out, "closing", hey_bool(entry ? atomic_load(&entry->closing) : 0));
  hey_json_object_set_take(out, "resident", hey_bool(entry ? entry->resident : 0));
  return hey_json_value_take(out);
}

static int hey_native_value_from_hey(const HeyValue *value, uint32_t expected_tag, HeyNativeValueV1 *out, char *error, size_t error_len) {
  memset(out, 0, sizeof(*out));
  if (value->kind == HEY_NIL && expected_tag != HEY_NATIVE_VALUE_HEY) {
    out->tag = HEY_NATIVE_VALUE_NIL;
    return 1;
  }
  switch (expected_tag) {
    case HEY_NATIVE_VALUE_BOOL:
      if (value->kind != HEY_BOOL) break;
      out->tag = HEY_NATIVE_VALUE_BOOL;
      out->as.boolean = value->as.bool_value ? 1 : 0;
      return 1;
    case HEY_NATIVE_VALUE_I64:
      if (value->kind != HEY_INT) break;
      out->tag = HEY_NATIVE_VALUE_I64;
      out->as.i64 = (int64_t)value->as.int_value;
      return 1;
    case HEY_NATIVE_VALUE_U64:
      if (value->kind != HEY_INT || value->as.int_value < 0) break;
      out->tag = HEY_NATIVE_VALUE_U64;
      out->as.u64 = (uint64_t)value->as.int_value;
      return 1;
    case HEY_NATIVE_VALUE_HANDLE:
      if (value->kind == HEY_NATIVE_HANDLE && value->as.native_handle_value) {
        void *unwrapped = NULL;
        const char *tname = hey_native_v2_handle_type_name(*value);
        if (!tname) {
          snprintf(error, error_len, "native handle has no type metadata");
          return 0;
        }
        HeyNativeHandleBox *box = value->as.native_handle_value;
        pthread_mutex_lock(&box->close_mutex);
        int is_closed = atomic_load_explicit(&box->closed, memory_order_acquire);
        unwrapped = box->ptr;
        pthread_mutex_unlock(&box->close_mutex);
        if (is_closed) {
          snprintf(error, error_len, "native handle use-after-close: handle of type %s is already closed", tname);
          return 0;
        }
        out->tag = HEY_NATIVE_VALUE_HANDLE;
        out->as.handle = (HeyNativeHandle)(uintptr_t)unwrapped;
        return 1;
      }
      if (value->kind != HEY_INT || value->as.int_value < 0) break;
      out->tag = HEY_NATIVE_VALUE_HANDLE;
      out->as.handle = (HeyNativeHandle)(uintptr_t)value->as.int_value;
      return 1;
    case HEY_NATIVE_VALUE_F64:
      if (value->kind == HEY_FLOAT) {
        out->tag = HEY_NATIVE_VALUE_F64;
        out->as.f64 = value->as.float_value;
        return 1;
      }
      if (value->kind == HEY_INT) {
        out->tag = HEY_NATIVE_VALUE_F64;
        out->as.f64 = (double)value->as.int_value;
        return 1;
      }
      break;
    case HEY_NATIVE_VALUE_UTF8:
      if (value->kind != HEY_STRING) break;
      out->tag = HEY_NATIVE_VALUE_UTF8;
      out->as.utf8.data = hey_string_value_data(value);
      out->as.utf8.length = hey_string_value_length(value);
      return 1;
    case HEY_NATIVE_VALUE_BYTES:
      if (value->kind != HEY_BYTES) break;
      out->tag = HEY_NATIVE_VALUE_BYTES;
      out->as.bytes.data = hey_bytes_value_data(value);
      out->as.bytes.length = hey_bytes_value_length(value);
      return 1;
    case HEY_NATIVE_VALUE_HEY:
      /* Borrowed for the call: the argument array owns the value and outlives the call. */
      out->tag = HEY_NATIVE_VALUE_HEY;
      out->as.hey = (HeyValue *)value;
      return 1;
    default:
      snprintf(error, error_len, "unsupported native argument tag: %u", expected_tag);
      return 0;
  }
  snprintf(error, error_len, "native argument does not match declared tag %u", expected_tag);
  return 0;
}

static HeyValue hey_native_value_to_hey(const HeyNativeValueV1 *value, char *error, size_t error_len) {
  if (!value) return hey_nil();
  switch (value->tag) {
    case HEY_NATIVE_VALUE_NIL:
      return hey_nil();
    case HEY_NATIVE_VALUE_BOOL:
      return hey_bool(value->as.boolean ? 1 : 0);
    case HEY_NATIVE_VALUE_I64:
      if (value->as.i64 < (int64_t)LONG_MIN || value->as.i64 > (int64_t)LONG_MAX) {
        snprintf(error, error_len, "native i64 result is outside this Hey runtime's integer range");
        return hey_nil();
      }
      return hey_int((long)value->as.i64);
    case HEY_NATIVE_VALUE_U64:
      if (value->as.u64 > (uint64_t)LONG_MAX) {
        snprintf(error, error_len, "native u64 result is outside this Hey runtime's integer range");
        return hey_nil();
      }
      return hey_int((long)value->as.u64);
    case HEY_NATIVE_VALUE_F64:
      return hey_float(value->as.f64);
    case HEY_NATIVE_VALUE_UTF8:
      if (!value->as.utf8.data) return hey_nil();
      return hey_string_from_range(value->as.utf8.data, value->as.utf8.length);
    case HEY_NATIVE_VALUE_BYTES:
      if (!value->as.bytes.data && value->as.bytes.length) {
        snprintf(error, error_len, "native bytes result has a null data pointer");
        return hey_nil();
      }
      return hey_bytes_from_parts(value->as.bytes.data, value->as.bytes.length);
    case HEY_NATIVE_VALUE_OWNED_BYTES: {
      if (!value->as.owned_bytes.data && value->as.owned_bytes.length) {
        snprintf(error, error_len, "native owned-bytes result has a null data pointer");
        return hey_nil();
      }
      HeyValue out = hey_bytes_from_parts(value->as.owned_bytes.data, value->as.owned_bytes.length);
      if (value->as.owned_bytes.release) {
        value->as.owned_bytes.release(
          value->as.owned_bytes.context,
          value->as.owned_bytes.data,
          value->as.owned_bytes.length
        );
      }
      return out;
    }
    case HEY_NATIVE_VALUE_HANDLE:
      if (value->as.handle > (HeyNativeHandle)LONG_MAX) {
        snprintf(error, error_len, "native opaque handle is outside this Hey runtime's integer range");
        return hey_nil();
      }
      return hey_int((long)value->as.handle);
    case HEY_NATIVE_VALUE_HEY: {
      /* The callee's owned cell: its value is taken unchanged and the cell retired. */
      HeyValue *cell = (HeyValue *)value->as.hey;
      if (!cell) {
        snprintf(error, error_len, "native Hey-value result has no value cell");
        return hey_nil();
      }
      HeyValue out = {0};
      if (!hey_box_is_sole(cell)) {
        out = hey_value_clone(*cell);
        out.box_refs = 0;
        hey_llvm_release_value_ptr(cell);
      } else {
        out = *cell;
        hey_box_cell_retire(cell);
      }
      out.box_refs = 0;
      return out;
    }
    default:
      snprintf(error, error_len, "native extension returned unknown value tag: %u", value->tag);
      return hey_nil();
  }
}

/* A Hey-ABI function is Hey code: a runtime failure inside it unwinds like any Hey call, to the caller's own
 * recovery (a Job attempt, an actor turn). It passes through here only to leave the entry and free the C argument
 * array this call made; the argument values are released by the caller's frame cleanup. */
static int hey_native_invoke_hey_abi(HeyNativeLoadedExtension *entry, size_t shard, const HeyNativeExtensionV1 *ext, size_t function_index,
                                     HeyNativeValueV1 *arguments, size_t argument_count, int free_arguments,
                                     HeyNativeValueV1 *result, HeyNativeErrorV1 *error) {
  HeyRuntimeRecovery recovery;
  hey_runtime_recovery_push(&recovery);
  if (HEY_RUNTIME_RECOVERY_MARK(&recovery) != 0) {
    hey_runtime_recovery_pop(&recovery, 1);
    if (free_arguments) free(arguments);
    hey_native_call_leave(entry, shard);
    hey_runtime_recovery_resume_outer();
    return 0;
  }
  int ok = ext->invoke(function_index, arguments, argument_count, result, error);
  hey_runtime_recovery_pop(&recovery, 0);
  return ok;
}

static void hey_native_replace_cstr(char **slot, const char *value) {
  if (*slot && strcmp(*slot, value) == 0) return;
  free(*slot);
  *slot = hey_strdup(value);
}

static void hey_native_v2_retain_bridge(void);

HeyValue hey_native_open_builtin(HeyValue path_value, HeyValue descriptor_value) {
  hey_native_v2_retain_bridge();
  HeyFrameCleanup argument_frame; void *argument_slots[]={&path_value,&descriptor_value};
  hey_frame_cleanup_push(&argument_frame, argument_slots, "VV", 2);
  hey_browser_capability_require("native libraries");
  if (path_value.kind != HEY_STRING || descriptor_value.kind != HEY_STRING) {
    hey_value_release(path_value); path_value=hey_nil();
    hey_value_release(descriptor_value); descriptor_value=hey_nil();
    hey_frame_cleanup_pop(&argument_frame); return hey_result_error_cstr("native_open_invalid", "Native.open expects a library path and descriptor symbol string");
  }
  HeyCstrLease path_lease, symbol_lease;
  const char *path = hey_cstr_lease_take(&path_lease, &path_value, "native library path");
  if (!path) {
    hey_value_release(path_value); path_value=hey_nil(); hey_value_release(descriptor_value); descriptor_value=hey_nil();
    hey_frame_cleanup_pop(&argument_frame); return hey_result_error_cstr("native_open_invalid", "native library identifiers cannot contain NUL");
  }
  const char *symbol = hey_cstr_lease_take(&symbol_lease, &descriptor_value, "native descriptor symbol");
  if (!symbol) {
    hey_cstr_lease_close(&path_lease);
    hey_value_release(path_value); path_value=hey_nil(); hey_value_release(descriptor_value); descriptor_value=hey_nil();
    hey_frame_cleanup_pop(&argument_frame); return hey_result_error_cstr("native_open_invalid", "native library identifiers cannot contain NUL");
  }
  if (strcmp(path, "jit-probe:") == 0) {
    int avail = hey_native_jit_enabled();
    hey_cstr_lease_close(&symbol_lease); hey_cstr_lease_close(&path_lease);
    hey_value_release(path_value); path_value=hey_nil();
    hey_value_release(descriptor_value); descriptor_value=hey_nil();
    hey_frame_cleanup_pop(&argument_frame);
    return hey_result_ok_take(hey_bool(avail));
  }
  if (strncmp(path, "jit-ir:", 7) == 0) {
    char error[1024] = {0};
    if (!hey_native_jit_enabled()) {
      hey_cstr_lease_close(&symbol_lease); hey_cstr_lease_close(&path_lease);
      hey_value_release(path_value); path_value=hey_nil();
      hey_value_release(descriptor_value); descriptor_value=hey_nil();
      hey_frame_cleanup_pop(&argument_frame);
      return hey_result_error_cstr("jit_unavailable", "in-process LLVM ORC JIT is not available");
    }
    const char *ir_text = path + 7;
    size_t ir_len = strlen(ir_text);
    const HeyNativeExtensionV1 *extension = (const HeyNativeExtensionV1 *)hey_native_jit_compile_hook(
      ir_text, ir_len, symbol, error, sizeof(error)
    );
    if (!extension) {
      hey_cstr_lease_close(&symbol_lease); hey_cstr_lease_close(&path_lease);
      HeyValue out = hey_result_error_cstr("jit_compile_failed", error[0] ? error : "LLVM ORC JIT compilation failed");
      hey_value_release(path_value); path_value=hey_nil();
      hey_value_release(descriptor_value); descriptor_value=hey_nil();
      hey_frame_cleanup_pop(&argument_frame);
      return out;
    }
    if (!hey_native_descriptor_valid(extension)) {
      hey_cstr_lease_close(&symbol_lease); hey_cstr_lease_close(&path_lease);
      hey_value_release(path_value); path_value=hey_nil();
      hey_value_release(descriptor_value); descriptor_value=hey_nil();
      hey_frame_cleanup_pop(&argument_frame);
      return hey_result_error_cstr("native_abi_mismatch", "JIT session descriptor is incomplete or uses an unsupported ABI version");
    }
    pthread_mutex_lock(&hey_native_registry_mutex);
    long id = hey_native_next_handle++;
    if (hey_native_next_handle <= 0) hey_native_next_handle = 1;
    HeyNativeLoadedExtension *entry = (HeyNativeLoadedExtension *)hey_xmalloc(sizeof(*entry));
    memset(entry, 0, sizeof(*entry));
    pthread_mutex_init(&entry->invoke_mutex, NULL);
    pthread_cond_init(&entry->idle_cond, NULL);
    entry->call_shards = hey_native_alloc_call_shards();
    hey_native_build_fn_table(extension, &entry->fn_table, &entry->fn_table_mask);
    entry->module = NULL;
    entry->path = hey_strdup("<jit>");
    entry->resolved_path = hey_strdup("<jit>");
    entry->descriptor_symbol = hey_strdup(symbol);
    entry->resident = 1;
    entry->open_refs = 1;
    atomic_store_explicit(&entry->extension, extension, memory_order_relaxed);
    atomic_store_explicit(&entry->handle_id, id, memory_order_relaxed);
    atomic_store_explicit(&entry->closing, 0, memory_order_relaxed);
    atomic_store_explicit(&entry->next, atomic_load_explicit(&hey_native_registry, memory_order_relaxed), memory_order_relaxed);
    atomic_store_explicit(&hey_native_registry, entry, memory_order_release);
    HeyValue status = hey_native_extension_status_value(entry);
    pthread_mutex_unlock(&hey_native_registry_mutex);
    hey_rt_register_shutdown_hook(hey_native_loader_shutdown, 50);
    hey_cstr_lease_close(&symbol_lease); hey_cstr_lease_close(&path_lease);
    hey_value_release(path_value); path_value=hey_nil();
    hey_value_release(descriptor_value); descriptor_value=hey_nil();
    hey_frame_cleanup_pop(&argument_frame);
    return hey_result_ok_take(status);
  }
#if !defined(_WIN32)
  char resolved_buf[PATH_MAX];
#else
  char resolved_buf[1];
#endif
  const char *lookup_path = hey_native_resolve_path(path, resolved_buf, sizeof(resolved_buf));

  pthread_mutex_lock(&hey_native_registry_mutex);
  HeyNativeLoadedExtension *existing = hey_native_find_open_by_key_locked(lookup_path, symbol);
  if (existing) {
    existing->open_refs++;
    HeyValue status = hey_native_extension_status_value(existing);
    pthread_mutex_unlock(&hey_native_registry_mutex);
    hey_cstr_lease_close(&symbol_lease); hey_cstr_lease_close(&path_lease);
    hey_value_release(path_value); path_value=hey_nil();
    hey_value_release(descriptor_value); descriptor_value=hey_nil();
    hey_frame_cleanup_pop(&argument_frame); return hey_result_ok_take(status);
  }
  pthread_mutex_unlock(&hey_native_registry_mutex);

  char error[1024] = {0};
  void *module = hey_native_module_open(path, error, sizeof(error));
  if (!module) {
    hey_cstr_lease_close(&symbol_lease); hey_cstr_lease_close(&path_lease);
    HeyValue out = hey_result_error_cstr("native_open_failed", error);
    hey_value_release(path_value); path_value=hey_nil();
    hey_value_release(descriptor_value); descriptor_value=hey_nil();
    hey_frame_cleanup_pop(&argument_frame); return out;
  }
  const HeyNativeExtensionV1 *extension = (const HeyNativeExtensionV1 *)hey_native_module_symbol(module, symbol, error, sizeof(error));
  if (!extension) {
    hey_native_module_close(module);
    hey_cstr_lease_close(&symbol_lease); hey_cstr_lease_close(&path_lease);
    HeyValue out = hey_result_error_cstr("native_descriptor_missing", error);
    hey_value_release(path_value); path_value=hey_nil();
    hey_value_release(descriptor_value); descriptor_value=hey_nil();
    hey_frame_cleanup_pop(&argument_frame); return out;
  }
  if (!hey_native_descriptor_valid(extension)) {
    hey_native_module_close(module);
    hey_cstr_lease_close(&symbol_lease); hey_cstr_lease_close(&path_lease);
    HeyValue out = hey_result_error_cstr("native_abi_mismatch", "native descriptor is incomplete or uses an unsupported ABI version");
    hey_value_release(path_value); path_value=hey_nil();
    hey_value_release(descriptor_value); descriptor_value=hey_nil();
    hey_frame_cleanup_pop(&argument_frame); return out;
  }
  int is_resident = 0;
  for (size_t i = 0; i < extension->function_count; i++) {
    if (extension->functions[i].flags & HEY_NATIVE_FUNCTION_HEY_ABI) is_resident = 1;
  }

  pthread_mutex_lock(&hey_native_registry_mutex);
  existing = hey_native_find_open_by_key_locked(lookup_path, symbol);
  if (existing) {
    existing->open_refs++;
    HeyValue status = hey_native_extension_status_value(existing);
    pthread_mutex_unlock(&hey_native_registry_mutex);
    hey_native_module_close(module);
    hey_cstr_lease_close(&symbol_lease); hey_cstr_lease_close(&path_lease);
    hey_value_release(path_value); path_value=hey_nil();
    hey_value_release(descriptor_value); descriptor_value=hey_nil();
    hey_frame_cleanup_pop(&argument_frame); return hey_result_ok_take(status);
  }

  HeyNativeLoadedExtension *entry = hey_native_find_dormant_locked(lookup_path, symbol);
  long id = hey_native_next_handle++;
  if (hey_native_next_handle <= 0) hey_native_next_handle = 1;
  if (entry) {
    atomic_store_explicit(&entry->closing, 1, memory_order_seq_cst);
    entry->module = module;
    free(entry->fn_table);
    hey_native_build_fn_table(extension, &entry->fn_table, &entry->fn_table_mask);
    hey_native_replace_cstr(&entry->path, path);
    hey_native_replace_cstr(&entry->resolved_path, lookup_path);
    hey_native_replace_cstr(&entry->descriptor_symbol, symbol);
    entry->resident = is_resident;
    entry->open_refs = 1;
    atomic_store_explicit(&entry->extension, extension, memory_order_release);
    atomic_store_explicit(&entry->handle_id, id, memory_order_seq_cst);
    atomic_store_explicit(&entry->closing, 0, memory_order_seq_cst);
  } else {
    entry = (HeyNativeLoadedExtension *)hey_xmalloc(sizeof(*entry));
    memset(entry, 0, sizeof(*entry));
    pthread_mutex_init(&entry->invoke_mutex, NULL);
    pthread_cond_init(&entry->idle_cond, NULL);
    entry->call_shards = hey_native_alloc_call_shards();
    hey_native_build_fn_table(extension, &entry->fn_table, &entry->fn_table_mask);
    entry->module = module;
    entry->path = hey_strdup(path);
    entry->resolved_path = hey_strdup(lookup_path);
    entry->descriptor_symbol = hey_strdup(symbol);
    entry->resident = is_resident;
    entry->open_refs = 1;
    atomic_store_explicit(&entry->extension, extension, memory_order_relaxed);
    atomic_store_explicit(&entry->handle_id, id, memory_order_relaxed);
    atomic_store_explicit(&entry->closing, 0, memory_order_relaxed);
    atomic_store_explicit(&entry->next, atomic_load_explicit(&hey_native_registry, memory_order_relaxed), memory_order_relaxed);
    atomic_store_explicit(&hey_native_registry, entry, memory_order_release);
  }
  HeyValue status = hey_native_extension_status_value(entry);
  pthread_mutex_unlock(&hey_native_registry_mutex);
  hey_cstr_lease_close(&symbol_lease); hey_cstr_lease_close(&path_lease);
  hey_value_release(path_value); path_value=hey_nil();
  hey_value_release(descriptor_value); descriptor_value=hey_nil();
  hey_frame_cleanup_pop(&argument_frame); return hey_result_ok_take(status);
}

HeyValue hey_native_status_builtin(HeyValue handle_value) {
  if (handle_value.kind != HEY_INT) {
    hey_value_release(handle_value);
    return hey_result_error_cstr("native_handle_invalid", "Native.status expects an integer extension handle");
  }
  long handle_id = handle_value.as.int_value;
  pthread_mutex_lock(&hey_native_registry_mutex);
  HeyNativeLoadedExtension *entry = hey_native_find_locked(handle_id);
  HeyValue out = entry
    ? hey_result_ok_take(hey_native_extension_status_value(entry))
    : hey_result_error_cstr("native_handle_closed", "native extension handle is not open");
  pthread_mutex_unlock(&hey_native_registry_mutex);
  hey_value_release(handle_value);
  return out;
}

static HeyValue hey_native_call_dispatch_borrowed(const HeyValue *handle_value, const HeyValue *function_value, const HeyValue *arguments_value, int allow_blocking, int allow_blocking_valid, int materialize_rows) {
  hey_browser_capability_require("native libraries");
  if (!handle_value || handle_value->kind != HEY_INT ||
      !function_value || function_value->kind != HEY_STRING ||
      !arguments_value || arguments_value->kind != HEY_ARRAY ||
      !allow_blocking_valid) {
    return hey_result_error_cstr("native_call_invalid", "native call expects handle, function name, argument array, and blocking boolean");
  }
  long handle_id = handle_value->as.int_value;
  const char *function_name = hey_string_value_data(function_value);
  size_t function_name_len = hey_string_value_length(function_value);
  if (!function_name) function_name = "";
  if (__builtin_expect(function_name_len > 0u && memchr(function_name, '\0', function_name_len) != NULL, 0)) {
    return hey_result_error_cstr("native_call_invalid", "native function name cannot contain NUL");
  }
  size_t shard = 0u;
  HeyNativeLoadedExtension *entry = hey_native_call_enter(handle_id, &shard);
  if (!entry) {
    return hey_result_error_cstr("native_handle_closed", "native extension handle is not open");
  }
  const HeyNativeExtensionV1 *ext = atomic_load_explicit(&entry->extension, memory_order_acquire);
  size_t function_index = 0;
  const HeyNativeFunctionV1 *function = hey_native_find_function_fast(entry, ext, function_name, function_name_len, &function_index);
  if (!function) {
    hey_native_call_leave(entry, shard);
    return hey_result_error_cstr("native_function_missing", "native extension does not export the requested function");
  }
  if ((function->flags & HEY_NATIVE_FUNCTION_BLOCKING) && !allow_blocking) {
    hey_native_call_leave(entry, shard);
    return hey_result_error_cstr("native_call_blocking", "blocking native function requires Native.call_blocking from a bounded worker or Job");
  }

  size_t argument_count = arguments_value->as.array_value ? arguments_value->as.array_value->count : 0;
  if (argument_count != function->argument_count) {
    hey_native_call_leave(entry, shard);
    return hey_result_error_cstr("native_argument_count", "native argument count does not match the generated descriptor");
  }
  HeyNativeValueV1 stack_args[8];
  HeyValue stack_elems[8];
  HeyNativeValueV1 *arguments = NULL;
  HeyValue *arg_elems = NULL;
  if (argument_count > 0) {
    if (argument_count <= 8u) {
      arguments = stack_args;
      arg_elems = stack_elems;
    } else {
      arguments = (HeyNativeValueV1 *)hey_xmalloc(argument_count * (sizeof(*arguments) + sizeof(HeyValue)));
      arg_elems = (HeyValue *)(arguments + argument_count);
    }
  }
  char error[1024] = {0};
  int converted = 1;
  int args_are_records = (hey_json_array_repr(arguments_value->as.array_value) == HEY_ARRAY_REPR_RECORD);
  size_t populated_args = 0;
  for (size_t i = 0; i < argument_count; i++) {
    arg_elems[i] = args_are_records
                     ? hey_json_array_materialize_record_elem(arguments_value->as.array_value, i)
                     : hey_json_array_get_elem(arguments_value->as.array_value, i);
    populated_args = i + 1;
    if (!hey_native_value_from_hey(&arg_elems[i], function->argument_tags[i], &arguments[i], error, sizeof(error))) {
      converted = 0;
      break;
    }
  }

  HeyValue out = {0};
  if (!converted) {
    out = hey_result_error_cstr("native_argument_unsupported", error);
  } else {
    HeyNativeValueV1 result;
    memset(&result, 0, sizeof(result));
    HeyNativeErrorV1 native_error;
    memset(&native_error, 0, sizeof(native_error));
    int thread_safe = (function->flags & HEY_NATIVE_FUNCTION_THREAD_SAFE) != 0;
    int ok;
    if (function->flags & HEY_NATIVE_FUNCTION_HEY_ABI) {
      int heap_arguments = (arguments != NULL && arguments != stack_args);
      ok = hey_native_invoke_hey_abi(entry, shard, ext, function_index, arguments, argument_count, heap_arguments, &result, &native_error);
    } else {
      if (!thread_safe) pthread_mutex_lock(&entry->invoke_mutex);
      ok = ext->invoke(function_index, arguments, argument_count, &result, &native_error);
      if (!thread_safe) pthread_mutex_unlock(&entry->invoke_mutex);
    }
    if (!ok) {
      size_t message_length = native_error.message ? native_error.message_length : 0;
      char *message = (char *)hey_xmalloc(message_length + 1);
      if (message_length) memcpy(message, native_error.message, message_length);
      message[message_length] = '\0';
      out = hey_result_error_cstr("native_call_failed", message_length ? message : "native extension call failed");
      free(message);
    } else if (materialize_rows) {
      if (result.tag == HEY_NATIVE_VALUE_NIL) {
        out = hey_result_ok_take(hey_nil());
      } else if (result.tag == HEY_NATIVE_VALUE_OWNED_BYTES) {
        HeyValue batch = hey_row_batch_materialize_hrb1(result.as.owned_bytes.data, result.as.owned_bytes.length, error, sizeof(error));
        if (result.as.owned_bytes.release) {
          result.as.owned_bytes.release(result.as.owned_bytes.context, result.as.owned_bytes.data, result.as.owned_bytes.length);
        }
        if (error[0]) out = hey_result_error_cstr("native_row_batch_invalid", error);
        else out = hey_result_ok_take(batch);
      } else if (result.tag == HEY_NATIVE_VALUE_BYTES) {
        HeyValue batch = hey_row_batch_materialize_hrb1(result.as.bytes.data, result.as.bytes.length, error, sizeof(error));
        if (error[0]) out = hey_result_error_cstr("native_row_batch_invalid", error);
        else out = hey_result_ok_take(batch);
      } else {
        HeyValue discarded = hey_native_value_to_hey(&result, error, sizeof(error));
        hey_value_release(discarded);
        out = hey_result_error_cstr("native_row_batch_invalid", "row batch call requires a native function returning bytes or owned_bytes");
      }
    } else {
      HeyValue converted_result = hey_native_value_to_hey(&result, error, sizeof(error));
      if (error[0]) out = hey_result_error_cstr("native_result_unsupported", error);
      else out = hey_result_ok_take(converted_result);
    }
  }
  if (args_are_records) {
    for (size_t i = 0; i < populated_args; i++) hey_value_release(arg_elems[i]);
  }
  if (arguments && arguments != stack_args) free(arguments);

  hey_native_call_leave(entry, shard);
  return out;
}

HeyValue hey_native_call_builtin(HeyValue handle_value, HeyValue function_value, HeyValue arguments_value, HeyValue allow_blocking_value) {
  HeyFrameCleanup argument_frame; void *argument_slots[]={&handle_value,&function_value,&arguments_value,&allow_blocking_value};
  hey_frame_cleanup_push(&argument_frame, argument_slots, "VVVV", 4);
  HeyValue out = hey_native_call_dispatch_borrowed(
    &handle_value, &function_value, &arguments_value,
    allow_blocking_value.kind == HEY_BOOL && allow_blocking_value.as.bool_value,
    allow_blocking_value.kind == HEY_BOOL,
    0
  );
  hey_value_release(handle_value); handle_value=hey_nil(); hey_value_release(function_value); function_value=hey_nil();
  hey_value_release(arguments_value); arguments_value=hey_nil(); hey_value_release(allow_blocking_value); allow_blocking_value=hey_nil();
  hey_frame_cleanup_pop(&argument_frame);
  return out;
}

static HeyValue hey_native_materialize_rows_builtin(HeyValue bytes_value) {
  if (bytes_value.kind != HEY_BYTES) {
    hey_value_release(bytes_value);
    return hey_result_error_cstr("native_row_batch_invalid", "Native.materialize_rows expects a Bytes value");
  }
  char error[256] = {0};
  HeyValue batch = hey_row_batch_materialize_hrb1(
    hey_bytes_value_data(&bytes_value),
    hey_bytes_value_length(&bytes_value),
    error,
    sizeof(error)
  );
  hey_value_release(bytes_value);
  if (error[0]) return hey_result_error_cstr("native_row_batch_invalid", error);
  return hey_result_ok_take(batch);
}

/* Drains in-flight calls and unloads the dynamic module while leaving the slot dormant for reuse. */
static void hey_native_unload_locked_and_park(HeyNativeLoadedExtension *entry, int free_strings) {
  entry->open_refs = 0;
  atomic_store_explicit(&entry->closing, 1, memory_order_seq_cst);
  atomic_store_explicit(&entry->handle_id, 0, memory_order_seq_cst);
  while (hey_native_active_calls_total(entry) != 0u) {
    pthread_cond_wait(&entry->idle_cond, &hey_native_registry_mutex);
  }
  void *mod = entry->module;
  const HeyNativeExtensionV1 *ext = atomic_load_explicit(&entry->extension, memory_order_relaxed);
  pthread_mutex_unlock(&hey_native_registry_mutex);

  if (ext && ext->shutdown) ext->shutdown();
  hey_native_module_close(mod);

  pthread_mutex_lock(&hey_native_registry_mutex);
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
  while (hey_native_active_calls_total(entry) != 0u) {
    pthread_cond_wait(&entry->idle_cond, &hey_native_registry_mutex);
  }
  atomic_store_explicit(&entry->closing, 0, memory_order_seq_cst);
}

HeyValue hey_native_close_builtin(HeyValue handle_value) {
  if (handle_value.kind != HEY_INT) {
    hey_value_release(handle_value);
    return hey_result_error_cstr("native_handle_invalid", "Native.close expects an integer extension handle");
  }
  long handle_id = handle_value.as.int_value;
  pthread_mutex_lock(&hey_native_registry_mutex);
  HeyNativeLoadedExtension *entry = hey_native_find_locked(handle_id);
  if (!entry) {
    pthread_mutex_unlock(&hey_native_registry_mutex);
    hey_value_release(handle_value);
    return hey_result_error_cstr("native_handle_closed", "native extension handle is not open");
  }
  if (entry->resident) {
    pthread_mutex_unlock(&hey_native_registry_mutex);
    hey_value_release(handle_value);
    return hey_result_error_cstr("native_resident", "a Hey-compiled library is resident: its code may still be running, so it is never closed");
  }
  if (entry->open_refs > 1) {
    entry->open_refs--;
    pthread_mutex_unlock(&hey_native_registry_mutex);
    hey_value_release(handle_value);
    return hey_result_ok_take(hey_bool(1));
  }
  hey_native_unload_locked_and_park(entry, 0);
  pthread_mutex_unlock(&hey_native_registry_mutex);
  hey_value_release(handle_value);
  return hey_result_ok_take(hey_bool(1));
}

HEY_RT_INTERNAL void hey_native_loader_shutdown(void) {
  pthread_mutex_lock(&hey_native_registry_mutex);
  for (;;) {
    HeyNativeLoadedExtension *target = NULL;
    for (HeyNativeLoadedExtension *entry = atomic_load_explicit(&hey_native_registry, memory_order_relaxed); entry;
         entry = atomic_load_explicit(&entry->next, memory_order_relaxed)) {
      if (entry->module != NULL && !entry->resident && !atomic_load_explicit(&entry->closing, memory_order_relaxed)) {
        target = entry;
        break;
      }
    }
    if (!target) break;
    hey_native_unload_locked_and_park(target, 1);
  }
  for (HeyNativeLoadedExtension *entry = atomic_load_explicit(&hey_native_registry, memory_order_relaxed); entry;
       entry = atomic_load_explicit(&entry->next, memory_order_relaxed)) {
    if (entry->module == NULL && !entry->resident && !atomic_load_explicit(&entry->closing, memory_order_relaxed)) {
      free(entry->path); entry->path = NULL;
      free(entry->resolved_path); entry->resolved_path = NULL;
      free(entry->descriptor_symbol); entry->descriptor_symbol = NULL;
    }
  }
  pthread_mutex_unlock(&hey_native_registry_mutex);
}


HeyValue *hey_llvm_native_open_value(HeyValue *path, HeyValue *descriptor) {
  return hey_llvm_box_value(hey_native_open_builtin(
    path ? hey_value_clone(*path) : hey_nil(),
    descriptor ? hey_value_clone(*descriptor) : hey_nil()
  ));
}

HeyValue *hey_llvm_native_status_value(HeyValue *handle) {
  return hey_llvm_box_value(hey_native_status_builtin(handle ? hey_value_clone(*handle) : hey_nil()));
}

HeyValue *hey_llvm_native_call_value(HeyValue *handle, HeyValue *function, HeyValue *arguments, HeyValue *allow_blocking) {
  return hey_llvm_box_value(hey_native_call_dispatch_borrowed(
    handle, function, arguments,
    allow_blocking && allow_blocking->kind == HEY_BOOL && allow_blocking->as.bool_value,
    allow_blocking && allow_blocking->kind == HEY_BOOL,
    0
  ));
}

HeyValue *hey_llvm_native_call_nonblocking_value(HeyValue *handle, HeyValue *function, HeyValue *arguments) {
  return hey_llvm_box_value(hey_native_call_dispatch_borrowed(handle, function, arguments, 0, 1, 0));
}

HeyValue *hey_llvm_native_call_blocking_value(HeyValue *handle, HeyValue *function, HeyValue *arguments) {
  return hey_llvm_box_value(hey_native_call_dispatch_borrowed(handle, function, arguments, 1, 1, 0));
}

HeyValue *hey_llvm_native_materialize_rows_value(HeyValue *bytes) {
  return hey_llvm_box_value(hey_native_materialize_rows_builtin(bytes ? hey_value_clone(*bytes) : hey_nil()));
}

HeyValue *hey_llvm_native_call_rows_nonblocking_value(HeyValue *handle, HeyValue *function, HeyValue *arguments) {
  return hey_llvm_box_value(hey_native_call_dispatch_borrowed(handle, function, arguments, 0, 1, 1));
}

HeyValue *hey_llvm_native_call_rows_blocking_value(HeyValue *handle, HeyValue *function, HeyValue *arguments) {
  return hey_llvm_box_value(hey_native_call_dispatch_borrowed(handle, function, arguments, 1, 1, 1));
}

HeyValue *hey_llvm_native_close_value(HeyValue *handle) {
  return hey_llvm_box_value(hey_native_close_builtin(handle ? hey_value_clone(*handle) : hey_nil()));
}

/* ============================================================================
 * Static Native ABI v2 Wrapper Bridge (L-IMP-30..33, L-ARC-48)
 * Opaque pointers only at the C header boundary; zero dynamic dlopen.
 * ============================================================================ */

HEY_NATIVE_EXPORT void hey_native_v2_fail(const char *message) {
  const char *msg = message ? message : "native ABI v2 error";
  hey_fail(hey_string_from_range(msg, strlen(msg)));
}

HEY_NATIVE_EXPORT HeyNativeUtf8View hey_native_v2_utf8_view(const void *hey_str_ptr) {
  HeyNativeUtf8View out = { NULL, 0U };
  if (!hey_str_ptr) {
    hey_native_v2_fail("native utf8 argument is null");
    return out;
  }
  const HeyStr *s = (const HeyStr *)hey_str_ptr;
  out.data = hey_str_data(s);
  out.length = hey_str_length(s);
  return out;
}

HEY_NATIVE_EXPORT HeyNativeUtf8View hey_native_v2_boxed_utf8_view(const void *boxed_ptr, int nullable) {
  HeyNativeUtf8View out = { NULL, 0U };
  const HeyValue *v = (const HeyValue *)boxed_ptr;
  if (!v || v->kind == HEY_NIL) {
    if (nullable) return out;
    hey_native_v2_fail("native utf8 argument cannot be nil");
    return out;
  }
  if (v->kind != HEY_STRING) {
    hey_native_v2_fail("native utf8 argument expected String");
    return out;
  }
  out.data = hey_string_value_data(v);
  out.length = hey_string_value_length(v);
  return out;
}

HEY_NATIVE_EXPORT void *hey_native_v2_return_utf8(HeyNativeUtf8View view, int nullable) {
  if (!view.data) {
    if (nullable || view.length == 0U) {
      return hey_llvm_box_value(nullable ? hey_nil() : hey_string_from_range("", 0U));
    }
    hey_native_v2_fail("native utf8 return has null data pointer with non-zero length");
  }
  return hey_llvm_box_value(hey_string_from_range(view.data, view.length));
}

HEY_NATIVE_EXPORT HeyNativeBytesView hey_native_v2_bytes_view(const void *bytes_ptr) {
  HeyNativeBytesView out = { NULL, 0U };
  const HeyValue *v = (const HeyValue *)bytes_ptr;
  if (!v || v->kind != HEY_BYTES) {
    hey_native_v2_fail("native bytes argument expected Bytes");
    return out;
  }
  out.data = hey_bytes_value_data(v);
  out.length = hey_bytes_value_length(v);
  return out;
}

HEY_NATIVE_EXPORT HeyNativeBytesView hey_native_v2_boxed_bytes_view(const void *boxed_ptr, int nullable) {
  HeyNativeBytesView out = { NULL, 0U };
  const HeyValue *v = (const HeyValue *)boxed_ptr;
  if (!v || v->kind == HEY_NIL) {
    if (nullable) return out;
    hey_native_v2_fail("native bytes argument cannot be nil");
    return out;
  }
  if (v->kind != HEY_BYTES) {
    hey_native_v2_fail("native bytes argument expected Bytes");
    return out;
  }
  out.data = hey_bytes_value_data(v);
  out.length = hey_bytes_value_length(v);
  return out;
}

HEY_NATIVE_EXPORT void *hey_native_v2_return_bytes(HeyNativeBytesView view, int nullable) {
  if (!view.data) {
    if (nullable) return hey_llvm_box_value(hey_nil());
    if (view.length != 0U) {
      hey_native_v2_fail("native bytes return has null data pointer with non-zero length");
    }
    return hey_llvm_box_value(hey_bytes_from_parts((const unsigned char *)"", 0U));
  }
  return hey_llvm_box_value(hey_bytes_from_parts(view.data, view.length));
}

HEY_NATIVE_EXPORT void *hey_native_v2_return_owned_bytes(HeyNativeOwnedBytes owned, int nullable) {
  if (!owned.data) {
    if (nullable) return hey_llvm_box_value(hey_nil());
    if (owned.length != 0U) {
      hey_native_v2_fail("native owned-bytes return has null data pointer with non-zero length");
    }
    return hey_llvm_box_value(hey_bytes_from_parts((const unsigned char *)"", 0U));
  }
  HeyValue out = hey_bytes_from_parts(owned.data, owned.length);
  if (owned.release) {
    owned.release(owned.context, owned.data, owned.length);
  }
  return hey_llvm_box_value(out);
}

HEY_NATIVE_EXPORT HeyNativeHandle hey_native_v2_boxed_handle(const void *boxed_ptr, int nullable) {
  HeyValue val = hey_mi_peek_value((const HeyValue *)boxed_ptr);
  if (val.kind == HEY_NIL) {
    if (nullable) return (HeyNativeHandle)0;
    hey_native_v2_fail("native handle argument cannot be nil");
    return (HeyNativeHandle)0;
  }
  if (val.kind == HEY_NATIVE_HANDLE && val.as.native_handle_value) {
    HeyNativeHandleBox *box = val.as.native_handle_value;
    pthread_mutex_lock(&box->close_mutex);
    int is_closed = atomic_load_explicit(&box->closed, memory_order_acquire);
    void *ptr = box->ptr;
    pthread_mutex_unlock(&box->close_mutex);
    if (is_closed) {
      char msg[256];
      snprintf(msg, sizeof(msg), "native handle use-after-close: handle of type %s is already closed",
               box->type_name ? box->type_name : "<unknown>");
      hey_native_v2_fail(msg);
      return (HeyNativeHandle)0;
    }
    return (HeyNativeHandle)(uintptr_t)ptr;
  }
  if (val.kind != HEY_INT || val.as.int_value < 0) {
    hey_native_v2_fail("native handle argument expected non-negative Int or typed native handle");
    return (HeyNativeHandle)0;
  }
  return (HeyNativeHandle)(uintptr_t)val.as.int_value;
}

HEY_NATIVE_EXPORT void *hey_native_v2_return_handle_nullable(HeyNativeHandle handle) {
  if (handle == (HeyNativeHandle)0) {
    return hey_llvm_box_value(hey_nil());
  }
  if (handle > (HeyNativeHandle)LONG_MAX) {
    hey_native_v2_fail("native handle return exceeds Hey Int range");
  }
  return hey_llvm_box_value(hey_int((long)handle));
}

/* ============================================================================
 * Typed Native FFI Handles with Runtime Type-ID Tag Checking (L-TYP-08)
 * ============================================================================ */

static uint64_t hey_native_handle_fnv1a64(const char *type_name) {
  uint64_t hash = UINT64_C(14695981039346656037);
  if (!type_name) return hash;
  for (const unsigned char *p = (const unsigned char *)type_name; *p != 0u; p++) {
    hash ^= (uint64_t)(*p);
    hash *= UINT64_C(1099511628211);
  }
  return hash;
}

static const char *hey_native_value_kind_label(HeyKind kind) {
  switch (kind) {
    case HEY_NIL: return "nil";
    case HEY_STRING: return "string";
    case HEY_INT: return "integer";
    case HEY_BIGINT: return "integer";
    case HEY_BOOL: return "boolean";
    case HEY_FLOAT: return "float";
    case HEY_BYTES: return "bytes";
    case HEY_JSON: return "object";
    case HEY_ARRAY: return "array";
    case HEY_ACTOR: return "actor";
    case HEY_IO_HANDLE: return "io_handle";
    case HEY_CALLABLE: return "callable";
    case HEY_ACTOR_DEFINITION: return "actor_definition";
    case HEY_SECRET: return "secret";
    case HEY_TENSOR: return "tensor";
    case HEY_NATIVE_HANDLE: return "native_handle";
    case HEY_STOP: return "stop";
    default: return "unknown";
  }
}

static int hey_native_handle_box_close_impl(HeyNativeHandleBox *box) {
  if (!box) return 0;
  pthread_mutex_lock(&box->close_mutex);
  if (atomic_load_explicit(&box->closed, memory_order_acquire) != 0) {
    pthread_mutex_unlock(&box->close_mutex);
    return 0;
  }
  atomic_store_explicit(&box->closed, 1, memory_order_release);
  void *ptr = box->ptr;
  HeyNativeHandleFinalizer fin = box->finalizer;
  box->ptr = NULL;
  box->finalizer = NULL;
  pthread_mutex_unlock(&box->close_mutex);
  if (fin) {
    fin(ptr);
  }
  return 1;
}

static void hey_native_handle_box_retain(HeyNativeHandleBox *box) {
  if (box) atomic_fetch_add_explicit(&box->refs, 1u, memory_order_relaxed);
}

static void hey_native_handle_box_release(HeyNativeHandleBox *box) {
  if (!box || atomic_fetch_sub_explicit(&box->refs, 1u, memory_order_acq_rel) != 1u) return;
  hey_native_handle_box_close_impl(box);
  pthread_mutex_destroy(&box->close_mutex);
  free(box->type_name);
  free(box);
}

static int hey_native_handle_box_equal(HeyValue left, HeyValue right) {
  return left.kind == HEY_NATIVE_HANDLE && right.kind == HEY_NATIVE_HANDLE &&
         left.as.native_handle_value == right.as.native_handle_value;
}

static char *hey_native_handle_box_to_cstr(HeyNativeHandleBox *box) {
  if (!box) return hey_strdup("#<native_handle:nil>");
  const char *tname = box->type_name ? box->type_name : "<unknown>";
  int is_closed = atomic_load_explicit(&box->closed, memory_order_acquire);
  size_t cap = strlen(tname) + 40u;
  char *buf = (char *)hey_xmalloc(cap);
  snprintf(buf, cap, is_closed ? "#<native_handle:%s:closed>" : "#<native_handle:%s>", tname);
  return buf;
}

static const HeyRtNativeHandleOps hey_rt_native_handle_ops_table = {
  hey_native_handle_box_retain,
  hey_native_handle_box_release,
  hey_native_handle_box_equal,
  hey_native_handle_box_to_cstr
};

#if defined(__GNUC__) || defined(__clang__)
__attribute__((constructor))
#endif
static void hey_native_handle_ensure_ops(void) {
  if (__builtin_expect(hey_rt_native_handle_ops == NULL, 0)) {
    hey_rt_native_handle_ops = &hey_rt_native_handle_ops_table;
  }
}

HEY_NATIVE_EXPORT uint64_t hey_native_v2_handle_type_id(const char *type_name) {
  return hey_native_handle_fnv1a64(type_name);
}

HEY_NATIVE_EXPORT HeyValue hey_native_v2_handle_new_typed(const char *type_name, void *ptr, HeyNativeHandleFinalizer fin) {
  hey_native_handle_ensure_ops();
  if (!type_name || type_name[0] == '\0') {
    hey_native_v2_fail("native typed handle requires a non-empty type_name");
    return hey_nil();
  }
  HeyNativeHandleBox *box = (HeyNativeHandleBox *)hey_xmalloc(sizeof(*box));
  atomic_init(&box->refs, 1u);
  box->type_id = hey_native_handle_fnv1a64(type_name);
  box->type_name = hey_strdup(type_name);
  box->ptr = ptr;
  box->finalizer = fin;
  pthread_mutex_init(&box->close_mutex, NULL);
  atomic_init(&box->closed, 0);

  HeyValue out;
  memset(&out, 0, sizeof(out));
  out.kind = HEY_NATIVE_HANDLE;
  out.box_refs = 0u;
  out.as.native_handle_value = box;
  return out;
}

static int hey_native_handle_unwrap_impl(HeyValue val, const char *expected_type_name, void **out_ptr, int consume) {
  if (out_ptr) *out_ptr = NULL;
  if (!expected_type_name || expected_type_name[0] == '\0') {
    hey_native_v2_fail("native handle unwrap requires a non-empty expected_type_name");
    return 0;
  }
  if (val.kind != HEY_NATIVE_HANDLE || !val.as.native_handle_value) {
    char msg[256];
    snprintf(msg, sizeof(msg),
             "native handle type mismatch: expected=%s actual=%s (not a typed native handle)",
             expected_type_name, hey_native_value_kind_label(val.kind));
    hey_native_v2_fail(msg);
    return 0;
  }
  HeyNativeHandleBox *box = val.as.native_handle_value;
  uint64_t expected_id = hey_native_handle_fnv1a64(expected_type_name);
  const char *actual_name = box->type_name ? box->type_name : "<unknown>";
  if (box->type_id != expected_id || strcmp(actual_name, expected_type_name) != 0) {
    char msg[256];
    snprintf(msg, sizeof(msg),
             "native handle type mismatch: expected=%s actual=%s",
             expected_type_name, actual_name);
    hey_native_v2_fail(msg);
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
    hey_native_v2_fail(msg);
    return 0;
  }
  if (out_ptr) *out_ptr = ptr;
  return 1;
}

HEY_NATIVE_EXPORT int hey_native_v2_handle_unwrap_typed(HeyValue val, const char *expected_type_name, void **out_ptr) {
  return hey_native_handle_unwrap_impl(val, expected_type_name, out_ptr, 0);
}

HEY_NATIVE_EXPORT const char *hey_native_v2_handle_type_name(HeyValue val) {
  if (val.kind != HEY_NATIVE_HANDLE || !val.as.native_handle_value) return NULL;
  return val.as.native_handle_value->type_name;
}

HEY_NATIVE_EXPORT int hey_native_v2_handle_close(HeyValue val) {
  if (val.kind != HEY_NATIVE_HANDLE || !val.as.native_handle_value) {
    char msg[256];
    snprintf(msg, sizeof(msg),
             "native handle close expects a typed native handle, got actual=%s",
             hey_native_value_kind_label(val.kind));
    hey_native_v2_fail(msg);
    return 0;
  }
  return hey_native_handle_box_close_impl(val.as.native_handle_value);
}

HEY_NATIVE_EXPORT void *hey_native_v2_handle_new_typed_boxed(const char *type_name, HeyNativeHandle handle, HeyNativeHandleFinalizer fin, int nullable) {
  if (handle == (HeyNativeHandle)0 && nullable) {
    return hey_llvm_box_value(hey_nil());
  }
  return hey_llvm_box_value(hey_native_v2_handle_new_typed(type_name, (void *)(uintptr_t)handle, fin));
}

HEY_NATIVE_EXPORT HeyNativeHandle hey_native_v2_handle_unwrap_typed_boxed(const void *boxed_ptr, const char *expected_type_name, int nullable) {
  HeyValue val = hey_mi_peek_value((const HeyValue *)boxed_ptr);
  if (val.kind == HEY_NIL && nullable) {
    return (HeyNativeHandle)0;
  }
  void *ptr = NULL;
  if (!hey_native_handle_unwrap_impl(val, expected_type_name, &ptr, 0)) {
    return (HeyNativeHandle)0;
  }
  return (HeyNativeHandle)(uintptr_t)ptr;
}

HEY_NATIVE_EXPORT HeyNativeHandle hey_native_v2_handle_unwrap_typed_consume_boxed(const void *boxed_ptr, const char *expected_type_name, int nullable) {
  HeyValue val = hey_mi_peek_value((const HeyValue *)boxed_ptr);
  if (val.kind == HEY_NIL && nullable) {
    return (HeyNativeHandle)0;
  }
  void *ptr = NULL;
  if (!hey_native_handle_unwrap_impl(val, expected_type_name, &ptr, 1)) {
    return (HeyNativeHandle)0;
  }
  return (HeyNativeHandle)(uintptr_t)ptr;
}

HEY_NATIVE_EXPORT const char *hey_native_v2_handle_type_name_boxed(const void *boxed_ptr) {
  return hey_native_v2_handle_type_name(hey_mi_peek_value((const HeyValue *)boxed_ptr));
}

HEY_NATIVE_EXPORT int hey_native_v2_handle_close_boxed(const void *boxed_ptr) {
  return hey_native_v2_handle_close(hey_mi_peek_value((const HeyValue *)boxed_ptr));
}

/* ABI v2 compatibility entrypoints for prebuilt jyt_* native packages. */
HEY_NATIVE_EXPORT void jyt_native_v2_fail(const char *message) {
  hey_native_v2_fail(message);
}
HEY_NATIVE_EXPORT HeyNativeUtf8View jyt_native_v2_utf8_view(const void *hey_str_ptr) {
  return hey_native_v2_utf8_view(hey_str_ptr);
}
HEY_NATIVE_EXPORT HeyNativeUtf8View jyt_native_v2_boxed_utf8_view(const void *boxed_ptr, int nullable) {
  return hey_native_v2_boxed_utf8_view(boxed_ptr, nullable);
}
HEY_NATIVE_EXPORT void *jyt_native_v2_return_utf8(HeyNativeUtf8View view, int nullable) {
  return hey_native_v2_return_utf8(view, nullable);
}
HEY_NATIVE_EXPORT HeyNativeBytesView jyt_native_v2_bytes_view(const void *bytes_ptr) {
  return hey_native_v2_bytes_view(bytes_ptr);
}
HEY_NATIVE_EXPORT HeyNativeBytesView jyt_native_v2_boxed_bytes_view(const void *boxed_ptr, int nullable) {
  return hey_native_v2_boxed_bytes_view(boxed_ptr, nullable);
}
HEY_NATIVE_EXPORT void *jyt_native_v2_return_bytes(HeyNativeBytesView view, int nullable) {
  return hey_native_v2_return_bytes(view, nullable);
}
HEY_NATIVE_EXPORT void *jyt_native_v2_return_owned_bytes(HeyNativeOwnedBytes owned, int nullable) {
  return hey_native_v2_return_owned_bytes(owned, nullable);
}
HEY_NATIVE_EXPORT HeyNativeHandle jyt_native_v2_boxed_handle(const void *boxed_ptr, int nullable) {
  return hey_native_v2_boxed_handle(boxed_ptr, nullable);
}
HEY_NATIVE_EXPORT void *jyt_native_v2_return_handle_nullable(HeyNativeHandle handle) {
  return hey_native_v2_return_handle_nullable(handle);
}
HEY_NATIVE_EXPORT uint64_t jyt_native_v2_handle_type_id(const char *type_name) {
  return hey_native_v2_handle_type_id(type_name);
}
HEY_NATIVE_EXPORT void *jyt_native_v2_handle_new_typed_boxed(const char *type_name, HeyNativeHandle handle, HeyNativeHandleFinalizer fin, int nullable) {
  return hey_native_v2_handle_new_typed_boxed(type_name, handle, fin, nullable);
}
HEY_NATIVE_EXPORT HeyNativeHandle jyt_native_v2_handle_unwrap_typed_boxed(const void *boxed_ptr, const char *expected_type_name, int nullable) {
  return hey_native_v2_handle_unwrap_typed_boxed(boxed_ptr, expected_type_name, nullable);
}
HEY_NATIVE_EXPORT HeyNativeHandle jyt_native_v2_handle_unwrap_typed_consume_boxed(const void *boxed_ptr, const char *expected_type_name, int nullable) {
  return hey_native_v2_handle_unwrap_typed_consume_boxed(boxed_ptr, expected_type_name, nullable);
}
HEY_NATIVE_EXPORT const char *jyt_native_v2_handle_type_name_boxed(const void *boxed_ptr) {
  return hey_native_v2_handle_type_name_boxed(boxed_ptr);
}
HEY_NATIVE_EXPORT int jyt_native_v2_handle_close_boxed(const void *boxed_ptr) {
  return hey_native_v2_handle_close_boxed(boxed_ptr);
}

typedef void (*HeyNativeV2BridgeFn)(void);
#if defined(__ELF__) && defined(__has_attribute)
#if __has_attribute(retain)
#define HEY_NATIVE_V2_KEEP __attribute__((used, retain))
#else
#define HEY_NATIVE_V2_KEEP __attribute__((used))
#endif
#elif defined(__GNUC__) || defined(__clang__)
#define HEY_NATIVE_V2_KEEP __attribute__((used))
#else
#define HEY_NATIVE_V2_KEEP
#endif
static const HeyNativeV2BridgeFn HEY_NATIVE_V2_KEEP hey_native_v2_abi_bridge_table[] = {
  (HeyNativeV2BridgeFn)hey_native_v2_fail,
  (HeyNativeV2BridgeFn)hey_native_v2_utf8_view,
  (HeyNativeV2BridgeFn)hey_native_v2_boxed_utf8_view,
  (HeyNativeV2BridgeFn)hey_native_v2_return_utf8,
  (HeyNativeV2BridgeFn)hey_native_v2_bytes_view,
  (HeyNativeV2BridgeFn)hey_native_v2_boxed_bytes_view,
  (HeyNativeV2BridgeFn)hey_native_v2_return_bytes,
  (HeyNativeV2BridgeFn)hey_native_v2_return_owned_bytes,
  (HeyNativeV2BridgeFn)hey_native_v2_boxed_handle,
  (HeyNativeV2BridgeFn)hey_native_v2_return_handle_nullable,
  (HeyNativeV2BridgeFn)hey_native_v2_handle_type_id,
  (HeyNativeV2BridgeFn)hey_native_v2_handle_new_typed,
  (HeyNativeV2BridgeFn)hey_native_v2_handle_unwrap_typed,
  (HeyNativeV2BridgeFn)hey_native_v2_handle_type_name,
  (HeyNativeV2BridgeFn)hey_native_v2_handle_close,
  (HeyNativeV2BridgeFn)hey_native_v2_handle_new_typed_boxed,
  (HeyNativeV2BridgeFn)hey_native_v2_handle_unwrap_typed_boxed,
  (HeyNativeV2BridgeFn)hey_native_v2_handle_unwrap_typed_consume_boxed,
  (HeyNativeV2BridgeFn)hey_native_v2_handle_type_name_boxed,
  (HeyNativeV2BridgeFn)hey_native_v2_handle_close_boxed,
  (HeyNativeV2BridgeFn)jyt_native_v2_fail,
  (HeyNativeV2BridgeFn)jyt_native_v2_utf8_view,
  (HeyNativeV2BridgeFn)jyt_native_v2_boxed_utf8_view,
  (HeyNativeV2BridgeFn)jyt_native_v2_return_utf8,
  (HeyNativeV2BridgeFn)jyt_native_v2_bytes_view,
  (HeyNativeV2BridgeFn)jyt_native_v2_boxed_bytes_view,
  (HeyNativeV2BridgeFn)jyt_native_v2_return_bytes,
  (HeyNativeV2BridgeFn)jyt_native_v2_return_owned_bytes,
  (HeyNativeV2BridgeFn)jyt_native_v2_boxed_handle,
  (HeyNativeV2BridgeFn)jyt_native_v2_return_handle_nullable,
  (HeyNativeV2BridgeFn)jyt_native_v2_handle_type_id,
  (HeyNativeV2BridgeFn)jyt_native_v2_handle_new_typed_boxed,
  (HeyNativeV2BridgeFn)jyt_native_v2_handle_unwrap_typed_boxed,
  (HeyNativeV2BridgeFn)jyt_native_v2_handle_unwrap_typed_consume_boxed,
  (HeyNativeV2BridgeFn)jyt_native_v2_handle_type_name_boxed,
  (HeyNativeV2BridgeFn)jyt_native_v2_handle_close_boxed
};
static const void *volatile HEY_NATIVE_V2_KEEP hey_native_v2_abi_bridge_anchor = NULL;

static void HEY_NATIVE_V2_KEEP hey_native_v2_retain_bridge(void) {
  hey_native_v2_abi_bridge_anchor = (const void *)hey_native_v2_abi_bridge_table;
}


