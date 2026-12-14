// SPDX-License-Identifier: Apache-2.0
#include "jyt_rt_internal.h"

static void jyt_rt_containers_ensure_ops(void);

typedef struct JytShapeEntry {
  char *name;
  unsigned long id;
  size_t name_len;
  unsigned long hash;
  struct JytShapeEntry *next;
} JytShapeEntry;

/* Shape interning: append-only list, lock-free probe index; NULL slot = absent (inserts serialized, slots never cleared); saturation falls back to the locked scan */
#define JYT_SHAPE_TABLE_CAP 16384u  /* power of two */

static pthread_mutex_t jyt_shape_mutex = PTHREAD_MUTEX_INITIALIZER;
static JytShapeEntry *jyt_shape_registry = NULL;
static unsigned long jyt_next_shape_id = 1;
static _Atomic(_Atomic(JytShapeEntry *) *) jyt_shape_table = NULL;

static _Atomic(JytShapeEntry *) *jyt_shape_table_ensure(void) {
  _Atomic(JytShapeEntry *) *table = atomic_load_explicit(&jyt_shape_table, memory_order_acquire);
  if (__builtin_expect(table != NULL, 1)) return table;
  _Atomic(JytShapeEntry *) *fresh = (_Atomic(JytShapeEntry *) *)calloc(JYT_SHAPE_TABLE_CAP, sizeof(_Atomic(JytShapeEntry *)));
  if (!fresh) return NULL;
  _Atomic(JytShapeEntry *) *expected = NULL;
  if (atomic_compare_exchange_strong_explicit(&jyt_shape_table, &expected, fresh, memory_order_acq_rel, memory_order_acquire)) {
    return fresh;
  }
  free(fresh);
  return expected;
}

static unsigned long jyt_shape_hash(const char *s, size_t *len_out) {
  /* FNV-1a over the name; also returns the length, used to size the copy and to length-gate the memcmp */
  unsigned long h = 1469598103934665603UL;
  size_t n = 0;
  for (; s[n]; n++) { h ^= (unsigned char)s[n]; h *= 1099511628211UL; }
  if (len_out) *len_out = n;
  return h;
}

static unsigned long jyt_shape_table_lookup(const char *name, unsigned long hash, size_t len) {
  _Atomic(JytShapeEntry *) *table = atomic_load_explicit(&jyt_shape_table, memory_order_acquire);
  if (!table) return 0;
  unsigned mask = JYT_SHAPE_TABLE_CAP - 1u;
  unsigned start = (unsigned)hash & mask;
  for (unsigned probe = 0; probe < JYT_SHAPE_TABLE_CAP; probe++) {
    unsigned slot = (start + probe) & mask;
    JytShapeEntry *entry = atomic_load_explicit(&table[slot], memory_order_acquire);
    if (!entry) return 0;  /* empty slot on probe path => not present */
    if (entry->hash == hash && entry->name_len == len && memcmp(entry->name, name, len) == 0) return entry->id;
  }
  return 0;  /* table saturated without a match (bounded shapes => unreachable) */
}

/* Interned shape names by id, filled under jyt_shape_mutex when an id is minted. Records keep only the
 * id (option A), so this is how a record's shape name is answered. Names are never freed while the
 * program runs. */
static const char **jyt_shape_names_by_id = NULL;
static size_t jyt_shape_names_capacity = 0;

static void jyt_shape_names_record(unsigned long id, const char *name) {
  if (id >= jyt_shape_names_capacity) {
    size_t next = jyt_shape_names_capacity ? jyt_shape_names_capacity * 2 : 64;
    while (next <= id) next *= 2;
    const char **grown = (const char **)realloc(jyt_shape_names_by_id, next * sizeof(const char *));
    if (!grown) { fprintf(stderr, "hey: out of memory\n"); abort(); }
    for (size_t i = jyt_shape_names_capacity; i < next; i++) grown[i] = NULL;
    jyt_shape_names_by_id = grown;
    jyt_shape_names_capacity = next;
  }
  jyt_shape_names_by_id[id] = name;
}

static const char *jyt_shape_registry_name(unsigned long id) {
  if (!id) return NULL;
  pthread_mutex_lock(&jyt_shape_mutex);
  const char *name = id < jyt_shape_names_capacity ? jyt_shape_names_by_id[id] : NULL;
  pthread_mutex_unlock(&jyt_shape_mutex);
  return name;
}

static unsigned long jyt_shape_intern_inner(const char *name, int count_stats) {
  const char *safe = name ? name : "";
  size_t len = 0;
  unsigned long hash = jyt_shape_hash(safe, &len);

  /* Fast path: fully lock-free read */
  unsigned long id = jyt_shape_table_lookup(safe, hash, len);
  if (id) {
    if (count_stats) jyt_alloc_stats_add(&jyt_alloc_stats.shape_reuses, 1);
    return id;
  }

  /* Slow path: a genuinely-new shape (or a rare table-full overflow key) */
  jyt_rt_containers_ensure_ops();
  pthread_mutex_lock(&jyt_shape_mutex);
  /* Re-check the authoritative list: another thread may have published between our lock-free miss and the lock */
  for (JytShapeEntry *entry = jyt_shape_registry; entry; entry = entry->next) {
    if (entry->hash == hash && entry->name_len == len && memcmp(entry->name, safe, len) == 0) {
      unsigned long found = entry->id;
      pthread_mutex_unlock(&jyt_shape_mutex);
      if (count_stats) jyt_alloc_stats_add(&jyt_alloc_stats.shape_reuses, 1);
      return found;
    }
  }
  JytShapeEntry *entry = (JytShapeEntry *)malloc(sizeof(JytShapeEntry));
  if (!entry) { fprintf(stderr, "hey: out of memory\n"); abort(); }
  entry->name = (char *)malloc(len + 1);
  if (!entry->name) { fprintf(stderr, "hey: out of memory\n"); abort(); }
  memcpy(entry->name, safe, len);
  entry->name[len] = '\0';
  entry->name_len = len;
  entry->hash = hash;
  entry->id = jyt_next_shape_id++;
  jyt_shape_names_record(entry->id, entry->name);
  entry->next = jyt_shape_registry;
  jyt_shape_registry = entry;
  id = entry->id;
  /* Publish at the first empty probe slot; the release store pairs with readers' acquire so they also see entry->{name,id,hash,len} */
  {
    _Atomic(JytShapeEntry *) *table = jyt_shape_table_ensure();
    if (table) {
      unsigned mask = JYT_SHAPE_TABLE_CAP - 1u;
      unsigned start = (unsigned)hash & mask;
      for (unsigned probe = 0; probe < JYT_SHAPE_TABLE_CAP; probe++) {
        unsigned slot = (start + probe) & mask;
        if (atomic_load_explicit(&table[slot], memory_order_relaxed) == NULL) {
          atomic_store_explicit(&table[slot], entry, memory_order_release);
          break;
        }
      }
    }
    /* Saturated table: the entry still lives in the authoritative list, so reads stay correct via the locked re-check (just not lock-free) */
  }
  pthread_mutex_unlock(&jyt_shape_mutex);
  if (count_stats) jyt_alloc_stats_add(&jyt_alloc_stats.shape_interns, 1);
  return id;
}

static unsigned long jyt_shape_intern(const char *name) {
  return jyt_shape_intern_inner(name, 1);
}

/* Lock-free transition caches for monotonic uint32_t record shape_ids:
 * 1) (parent_shape_id, static_key_ptr) -> child_shape_id
 * 2) (shaped_keys_ptr, count)          -> shape_id
 * Canonical IDs are minted via jyt_shape_intern_inner so identical key sequences across
 * separate compilation units always receive the exact same shape_id and match shape(v). */
#define JYT_SHAPE_MAX_CACHED_ID 0x3fffffffu
#define JYT_SHAPE_PTR_TRANS_CAP 16384u
#define JYT_SHAPED_KEYS_CAP     1024u

typedef struct {
  _Atomic uintptr_t key_ptr;
  _Atomic uint64_t ids; /* (parent_id << 32) | child_id; 0 while unpublished */
} JytShapePtrTransSlot;

typedef struct {
  _Atomic uintptr_t keys_ptr;
  _Atomic uint64_t count_and_id; /* (count << 32) | shape_id; 0 while unpublished */
} JytShapedKeysSlot;

static _Atomic uint32_t jyt_cached_empty_shape_id = 0;
static _Atomic(JytShapePtrTransSlot *) jyt_shape_ptr_trans_table = NULL;
static _Atomic(JytShapedKeysSlot *) jyt_shaped_keys_table = NULL;

static JytShapePtrTransSlot *jyt_shape_ptr_trans_ensure(void) {
  JytShapePtrTransSlot *table = atomic_load_explicit(&jyt_shape_ptr_trans_table, memory_order_acquire);
  if (__builtin_expect(table != NULL, 1)) return table;
  JytShapePtrTransSlot *fresh = (JytShapePtrTransSlot *)calloc(JYT_SHAPE_PTR_TRANS_CAP, sizeof(JytShapePtrTransSlot));
  if (!fresh) return NULL;
  JytShapePtrTransSlot *expected = NULL;
  if (atomic_compare_exchange_strong_explicit(&jyt_shape_ptr_trans_table, &expected, fresh, memory_order_acq_rel, memory_order_acquire)) {
    return fresh;
  }
  free(fresh);
  return expected;
}

static JytShapedKeysSlot *jyt_shaped_keys_ensure(void) {
  JytShapedKeysSlot *table = atomic_load_explicit(&jyt_shaped_keys_table, memory_order_acquire);
  if (__builtin_expect(table != NULL, 1)) return table;
  JytShapedKeysSlot *fresh = (JytShapedKeysSlot *)calloc(JYT_SHAPED_KEYS_CAP, sizeof(JytShapedKeysSlot));
  if (!fresh) return NULL;
  JytShapedKeysSlot *expected = NULL;
  if (atomic_compare_exchange_strong_explicit(&jyt_shaped_keys_table, &expected, fresh, memory_order_acq_rel, memory_order_acquire)) {
    return fresh;
  }
  free(fresh);
  return expected;
}

JYT_RT_INTERNAL uint32_t jyt_empty_object_shape_id(void) {
  uint32_t id = atomic_load_explicit(&jyt_cached_empty_shape_id, memory_order_relaxed);
  if (__builtin_expect(id != 0, 1)) return id;
  unsigned long minted = jyt_shape_intern_inner("{}", 0);
  id = (minted > 0 && minted <= JYT_SHAPE_MAX_CACHED_ID) ? (uint32_t)minted : 0u;
  atomic_store_explicit(&jyt_cached_empty_shape_id, id, memory_order_relaxed);
  return id;
}

static inline unsigned jyt_shape_ptr_trans_hash(uint32_t parent_id, const char *key) {
  uintptr_t k = (uintptr_t)key;
  uint64_t mix = ((uint64_t)parent_id * 0x9e3779b97f4a7c15ULL) ^ ((uint64_t)k >> 3) ^ ((uint64_t)k * 0xbf58476d1ce4e5b9ULL);
  return (unsigned)(mix ^ (mix >> 32));
}

static inline uint32_t jyt_shape_ptr_trans_lookup(uint32_t parent_id, const char *key) {
  JytShapePtrTransSlot *table = atomic_load_explicit(&jyt_shape_ptr_trans_table, memory_order_acquire);
  if (__builtin_expect(!table, 0)) return 0;
  unsigned mask = JYT_SHAPE_PTR_TRANS_CAP - 1u;
  unsigned start = jyt_shape_ptr_trans_hash(parent_id, key) & mask;
  uintptr_t want_key = (uintptr_t)key;
  for (unsigned probe = 0; probe < 8u; probe++) {
    JytShapePtrTransSlot *slot = &table[(start + probe) & mask];
    uint64_t ids = atomic_load_explicit(&slot->ids, memory_order_acquire);
    if (ids == 0) {
      if (atomic_load_explicit(&slot->key_ptr, memory_order_relaxed) == 0) break;
      continue;
    }
    if ((uint32_t)(ids >> 32) == parent_id &&
        atomic_load_explicit(&slot->key_ptr, memory_order_relaxed) == want_key) {
      return (uint32_t)ids;
    }
  }
  return 0;
}

__attribute__((noinline)) static uint32_t jyt_shape_transition_slow(uint32_t parent_id, const char *key, size_t key_len, int is_static_ptr) {
  if (!parent_id || parent_id > JYT_SHAPE_MAX_CACHED_ID || !key) return 0;
  if (key_len > 0 && memchr(key, '\0', key_len) != NULL) return 0;
  const char *parent_name = jyt_shape_registry_name(parent_id);
  if (!parent_name) return 0;
  size_t plen = strlen(parent_name);
  if (plen < 2 || parent_name[0] != '{' || parent_name[plen - 1] != '}') return 0;

  size_t extra = key_len ? 0 : 2;
  for (size_t i = 0; i < key_len; i++) {
    unsigned char byte = (unsigned char)key[i];
    size_t width = (byte < 32 || byte == 127) ? 4 :
      ((byte == '\\' || byte == ',' || byte == '{' || byte == '}') ? 2 : 1);
    extra += width;
  }
  int has_prior = (plen > 2);
  size_t total = plen + (size_t)(has_prior ? 1 : 0) + extra + 1;
  char *buf = (char *)malloc(total);
  if (!buf) abort();
  size_t off = plen - 1;
  memcpy(buf, parent_name, off);
  if (has_prior) buf[off++] = ',';
  static const char hex[] = "0123456789abcdef";
  if (!key_len) {
    buf[off++] = '\\';
    buf[off++] = 'e';
  } else {
    for (size_t i = 0; i < key_len; i++) {
      unsigned char byte = (unsigned char)key[i];
      if (byte < 32 || byte == 127) {
        buf[off++] = '\\';
        buf[off++] = 'x';
        buf[off++] = hex[byte >> 4];
        buf[off++] = hex[byte & 15];
      } else {
        if (byte == '\\' || byte == ',' || byte == '{' || byte == '}') buf[off++] = '\\';
        buf[off++] = (char)byte;
      }
    }
  }
  buf[off++] = '}';
  buf[off] = '\0';
  unsigned long minted = jyt_shape_intern_inner(buf, 0);
  free(buf);
  if (!minted || minted > JYT_SHAPE_MAX_CACHED_ID) return 0;
  uint32_t child_id = (uint32_t)minted;

  if (is_static_ptr) {
    JytShapePtrTransSlot *table = jyt_shape_ptr_trans_ensure();
    if (table) {
      unsigned mask = JYT_SHAPE_PTR_TRANS_CAP - 1u;
      unsigned start = jyt_shape_ptr_trans_hash(parent_id, key) & mask;
      uintptr_t want_key = (uintptr_t)key;
      uint64_t packed = ((uint64_t)parent_id << 32) | (uint64_t)child_id;
      for (unsigned probe = 0; probe < 8u; probe++) {
        JytShapePtrTransSlot *slot = &table[(start + probe) & mask];
        uintptr_t cur_key = atomic_load_explicit(&slot->key_ptr, memory_order_relaxed);
        if (cur_key == want_key) {
          uint64_t cur_ids = atomic_load_explicit(&slot->ids, memory_order_relaxed);
          if ((uint32_t)(cur_ids >> 32) == parent_id) break;
        }
        if (cur_key == 0) {
          uintptr_t expected = 0;
          if (atomic_compare_exchange_strong_explicit(&slot->key_ptr, &expected, want_key,
                                                      memory_order_relaxed, memory_order_relaxed)) {
            atomic_store_explicit(&slot->ids, packed, memory_order_release);
            break;
          }
        }
      }
    }
  }
  return child_id;
}

static inline uint32_t jyt_shape_transition_range(uint32_t parent_id, const char *key, size_t key_len, int is_static_ptr) {
  if (!parent_id || !key) return 0;
  if (is_static_ptr) {
    uint32_t hit = jyt_shape_ptr_trans_lookup(parent_id, key);
    if (__builtin_expect(hit != 0, 1)) return hit;
  }
  return jyt_shape_transition_slow(parent_id, key, key_len, is_static_ptr);
}

__attribute__((noinline)) static uint32_t jyt_shaped_keys_shape_id_slow(const char *const *keys, uint32_t count) {
  JytShapedKeysSlot *table = jyt_shaped_keys_ensure();
  unsigned mask = JYT_SHAPED_KEYS_CAP - 1u;
  uintptr_t kptr = (uintptr_t)keys;
  unsigned start = (unsigned)(((uint64_t)kptr >> 3) ^ ((uint64_t)count * 0x9e3779b9u)) & mask;
  if (table) {
    for (unsigned probe = 1u; probe < 8u; probe++) {
      JytShapedKeysSlot *slot = &table[(start + probe) & mask];
      uint64_t packed = atomic_load_explicit(&slot->count_and_id, memory_order_acquire);
      if (packed == 0) {
        if (atomic_load_explicit(&slot->keys_ptr, memory_order_relaxed) == 0) break;
        continue;
      }
      if ((uint32_t)(packed >> 32) == count &&
          atomic_load_explicit(&slot->keys_ptr, memory_order_relaxed) == kptr) {
        return (uint32_t)packed;
      }
    }
  }
  uint32_t id = jyt_empty_object_shape_id();
  for (uint32_t i = 0; i < count && id != 0; i++) {
    const char *k = keys[i] ? keys[i] : "";
    id = jyt_shape_transition_range(id, k, strlen(k), 1);
  }
  if (!id) return 0;
  if (table) {
    uint64_t packed = ((uint64_t)count << 32) | (uint64_t)id;
    for (unsigned probe = 0; probe < 8u; probe++) {
      JytShapedKeysSlot *slot = &table[(start + probe) & mask];
      uintptr_t cur = atomic_load_explicit(&slot->keys_ptr, memory_order_relaxed);
      if (cur == kptr && (uint32_t)(atomic_load_explicit(&slot->count_and_id, memory_order_relaxed) >> 32) == count) break;
      if (cur == 0) {
        uintptr_t expected = 0;
        if (atomic_compare_exchange_strong_explicit(&slot->keys_ptr, &expected, kptr,
                                                    memory_order_relaxed, memory_order_relaxed)) {
          atomic_store_explicit(&slot->count_and_id, packed, memory_order_release);
          break;
        }
      }
    }
  }
  return id;
}

static inline uint32_t jyt_shaped_keys_shape_id(const char *const *keys, uint32_t count) {
  if (__builtin_expect(!keys || count == 0, 0)) return jyt_empty_object_shape_id();
  JytShapedKeysSlot *table = atomic_load_explicit(&jyt_shaped_keys_table, memory_order_acquire);
  if (__builtin_expect(table != NULL, 1)) {
    unsigned mask = JYT_SHAPED_KEYS_CAP - 1u;
    uintptr_t kptr = (uintptr_t)keys;
    unsigned start = (unsigned)(((uint64_t)kptr >> 3) ^ ((uint64_t)count * 0x9e3779b9u)) & mask;
    JytShapedKeysSlot *slot = &table[start];
    uint64_t packed = atomic_load_explicit(&slot->count_and_id, memory_order_acquire);
    if (__builtin_expect(packed != 0 && (uint32_t)(packed >> 32) == count &&
                         atomic_load_explicit(&slot->keys_ptr, memory_order_relaxed) == kptr, 1)) {
      return (uint32_t)packed;
    }
  }
  return jyt_shaped_keys_shape_id_slow(keys, count);
}

JYT_RT_INTERNAL void jyt_shape_registry_shutdown(void) {
  pthread_mutex_lock(&jyt_shape_mutex);
  _Atomic(JytShapeEntry *) *st = atomic_exchange_explicit(&jyt_shape_table, NULL, memory_order_acq_rel);
  free(st);
  JytShapePtrTransSlot *pt = atomic_exchange_explicit(&jyt_shape_ptr_trans_table, NULL, memory_order_acq_rel);
  free(pt);
  JytShapedKeysSlot *kt = atomic_exchange_explicit(&jyt_shaped_keys_table, NULL, memory_order_acq_rel);
  free(kt);
  atomic_store_explicit(&jyt_cached_empty_shape_id, 0, memory_order_relaxed);
  JytShapeEntry *entry = jyt_shape_registry;
  while (entry) {
    JytShapeEntry *next = entry->next;
    free(entry->name);
    free(entry);
    entry = next;
  }
  jyt_shape_registry = NULL;
  free(jyt_shape_names_by_id);
  jyt_shape_names_by_id = NULL;
  jyt_shape_names_capacity = 0;
  jyt_next_shape_id = 1;
  pthread_mutex_unlock(&jyt_shape_mutex);
}

/* Shape names escape separators, backslashes and control bytes, so the intern
 * identity covers complete keys without confusing one key with several. Plain
 * identifier shapes retain their existing human-readable names. */
static char *jyt_json_object_shape_name(JytJsonObject *object) {
  size_t needed = 3;
  JYT_JSON_FOREACH_KV(entry_key, entry_value, object) {
    (void)entry_key; (void)entry_value;
    size_t length = jyt_json_key_length_at(object, entry_key__i);
    size_t extra = length ? 1 : 3;
    for (size_t i = 0; i < length; i++) {
      unsigned char byte = (unsigned char)entry_key[i];
      size_t width = byte < 32 || byte == 127 ? 4 :
        (byte == '\\' || byte == ',' || byte == '{' || byte == '}' ? 2 : 1);
      if (extra > SIZE_MAX - width) abort();
      extra += width;
    }
    if (needed > SIZE_MAX - extra) abort();
    needed += extra;
  }
  char *out = (char *)malloc(needed);
  if (!out) abort();
  static const char hex[] = "0123456789abcdef";
  size_t offset = 0;
  out[offset++] = '{';
  int first = 1;
  JYT_JSON_FOREACH_KV(entry_key, entry_value, object) {
    (void)entry_value;
    if (!first) out[offset++] = ',';
    first = 0;
    size_t length = jyt_json_key_length_at(object, entry_key__i);
    if (!length) { out[offset++] = '\\'; out[offset++] = 'e'; }
    for (size_t i = 0; i < length; i++) {
      unsigned char byte = (unsigned char)entry_key[i];
      if (byte < 32 || byte == 127) {
        out[offset++] = '\\'; out[offset++] = 'x';
        out[offset++] = hex[byte >> 4]; out[offset++] = hex[byte & 15];
      } else {
        if (byte == '\\' || byte == ',' || byte == '{' || byte == '}') out[offset++] = '\\';
        out[offset++] = (char)byte;
      }
    }
  }
  out[offset++] = '}'; out[offset] = '\0';
  return out;
}

static const char *jyt_shape_registry_name(unsigned long id);

static void jyt_json_object_refresh_shape(JytJsonObject *object) {
  if (!object) return;
  /* Only the id is kept; the name lives once, in the intern registry (jyt_shape_registry_name). */
  char *name = jyt_json_object_shape_name(object);
  object->shape_id = (uint32_t)jyt_shape_intern(name);
  free(name);
}

/* Lazy shape derivation: invalidate (shape_id = 0) rather than refresh; ids start at 1, so 0 is an unambiguous uncomputed sentinel */
static void jyt_json_object_invalidate_shape(JytJsonObject *object) {
  if (!object) return;
  object->shape_id = 0;
}


/* =============================== Perf-B ==================================
 * Insertion-order-preserving hash index.
 *
 * `entries` stays the single source of truth for ORDER (Hey objects iterate in
 * insertion order -- a pinned semantic guarantee, see spec 174/JSON round-trip).
 * The index is a pure O(1) side table mapping key -> position in `entries`; it
 * never reorders anything. Small maps skip it entirely (linear scan is cheaper
 * and cache-friendly, and typical Hey objects hold 2-6 keys). Past the switch
 * threshold the index is built lazily and maintained incrementally on append.
 *
 * Deletes never mutate in place: jyt_json_delete[_key] rebuild a fresh object by
 * re-appending every surviving key in order, so the index never has to handle
 * removal or slot compaction -- entries only ever grow or update-in-place. That
 * makes the entry positions stored in the index permanently stable. */

/* Switch threshold. Below this a map stays a linear association list. Chosen at
 * 16: linear strcmp over a contiguous <16-entry array beats hashing (no
 * allocation, one cache line or two, and the common 2-6 key object never pays
 * for an index); at 16+ the O(n) per-op search is what turns map build/lookup
 * quadratic, so that is where hashing starts to win. */
#define JYT_JSON_INDEX_THRESHOLD 16u

struct JytJsonHashIndex {
  size_t capacity;   /* power of two */
  size_t mask;       /* capacity - 1 */
  size_t used;       /* occupied slots == owning object's live key count */
  /* Each occupied slot packs the high 32 bits of its key's hash above entry_index + 1; 0 == empty. A probe
   * compares that tag before the key text, so a collision costs one integer compare instead of a strcmp. */
  uint64_t *slots;
  /* entry_index + 1 of the last key found, 0 for none. `if m.has?(k)`, then `m[k]`, then `m.put(k, v)` looks
   * the same key up three times in a row; the second and third are answered by one string compare here
   * instead of hashing the key again and probing. Entries are only ever appended (a delete builds a new
   * object), so a remembered position stays valid; the key is still compared, so a stale or different key
   * just falls through to the hashed lookup. Read and written relaxed: it is a hint, never a fact. */
  size_t last_hit;
};

static inline uint64_t jyt_wy_mix(uint64_t a, uint64_t b) {
#if defined(__SIZEOF_INT128__)
  __uint128_t r = (__uint128_t)a * (__uint128_t)b;
  return (uint64_t)r ^ (uint64_t)(r >> 64);
#else
  uint64_t h = a ^ b;
  h ^= h >> 33;
  h *= 0xff51afd7ed558ccdULL;
  h ^= h >> 33;
  h *= 0xc4ceb9fe1a85ec53ULL;
  return h ^ (h >> 33);
#endif
}

static inline uint64_t jyt_json_key_hash_raw(const char *key, size_t length) {
  /* Fast word-at-a-time wyhash mix for internal hash-index probing (order-preserving entries[] unaffected). */
  const unsigned char *p = (const unsigned char *)key;
  uint64_t a = 0, b = 0;
  if (__builtin_expect(length <= 16u, 1)) {
    if (length >= 4u) {
      uint32_t lo = 0, hi = 0;
      memcpy(&lo, p, 4);
      memcpy(&hi, p + length - 4u, 4);
      a = ((uint64_t)lo << 32) | (uint64_t)hi;
      if (length > 8u) {
        uint32_t m0 = 0, m1 = 0;
        memcpy(&m0, p + 4u, 4);
        memcpy(&m1, p + length - 8u, 4);
        b = ((uint64_t)m0 << 32) | (uint64_t)m1;
      }
    } else if (length > 0u) {
      a = ((uint64_t)p[0] << 16) | ((uint64_t)p[length >> 1] << 8) | (uint64_t)p[length - 1u];
    }
    return jyt_wy_mix(a ^ 0xa0761d6478bd642fULL, b ^ (uint64_t)length ^ 0xe7037ed1a0b428dbULL);
  }
  uint64_t seed = 0xa0761d6478bd642fULL ^ (uint64_t)length;
  size_t i = length;
  while (i > 16u) {
    uint64_t w0 = 0, w1 = 0;
    memcpy(&w0, p, 8);
    memcpy(&w1, p + 8, 8);
    seed = jyt_wy_mix(w0 ^ seed, w1 ^ 0xe7037ed1a0b428dbULL);
    p += 16;
    i -= 16;
  }
  memcpy(&a, p + i - 16u, 8);
  memcpy(&b, p + i - 8u, 8);
  return jyt_wy_mix(a ^ seed, b ^ 0x8ebc6af09c88c6e3ULL);
}

static inline uint32_t jyt_json_key_hash30(const char *key, size_t length) {
  uint64_t h = jyt_json_key_hash_raw(key, length);
  return ((uint32_t)h ^ (uint32_t)(h >> 32)) & 0x3fffffffu;
}

static inline uint64_t jyt_json_hash_expand(uint32_t h30) {
  return jyt_wy_mix((uint64_t)h30 ^ 0xa0761d6478bd642fULL, 0xe7037ed1a0b428dbULL);
}

static inline uint64_t jyt_json_key_hash(const char *key, size_t length) {
  return jyt_json_hash_expand(jyt_json_key_hash30(key, length));
}

static inline uint64_t jyt_json_key_hash_sds(const char *sds, size_t length) {
  if (__builtin_expect(sds != NULL && ((uintptr_t)sds & 15u) == 0u && !jyt_raw_string_is_shared_short(sds), 1)) {
    JytStringBacking *hdr = (JytStringBacking *)(void *)sds - 1;
    if (__builtin_expect(hdr->base == sds && hdr->length == length, 1)) {
      uint32_t h30 = 0;
      if (jyt_string_backing_cached_hash(hdr, &h30)) return jyt_json_hash_expand(h30);
      h30 = jyt_json_key_hash30(sds, length);
      jyt_string_backing_store_hash(hdr, h30);
      return jyt_json_hash_expand(h30);
    }
  }
  return jyt_json_key_hash(sds, length);
}

static inline uint64_t jyt_json_key_hash_str(const JytStr *s, const char *kdata, size_t klen) {
  if (!jyt_str_is_short(s) && jyt_str_class(s) == JYT_STR_OWNED) {
    return jyt_json_key_hash_sds(kdata, klen);
  }
  return jyt_json_key_hash(kdata, klen);
}

static void jyt_json_index_free_for(JytJsonObject *object, JytJsonHashIndex *index) {
  if (!index) return;
  if (object && (object->in_region & JYT_JSON_OBJ_REGION_INDEX)) {
    object->in_region &= (unsigned char)~JYT_JSON_OBJ_REGION_INDEX;
    return;
  }
  free(index->slots);
  free(index);
}

#define JYT_JSON_SLOT_TAG(hash) ((hash) & 0xffffffff00000000ULL)
#define JYT_JSON_SLOT_ENTRY(slot) ((size_t)((slot) & 0xffffffffULL))

/* Place entry `entry_index` (key known ABSENT) into `slots` by linear probing: the low hash bits pick the
 * position, the high bits are kept in the slot as its tag. */
static void jyt_json_index_place(JytJsonHashIndex *index, JytJsonObject *object, size_t entry_index) {
  JytJsonPair *entries = object->entries;
  size_t klen = jyt_json_key_length_at(object, (uint32_t)entry_index);
  uint64_t hash = object->keys_borrowed ? jyt_json_key_hash(entries[entry_index].key, klen)
                                        : jyt_json_key_hash_sds(entries[entry_index].key, klen);
  size_t pos = (size_t)hash & index->mask;
  while (index->slots[pos] != 0) pos = (pos + 1) & index->mask;
  index->slots[pos] = JYT_JSON_SLOT_TAG(hash) | (uint64_t)(entry_index + 1);
}

/* Allocate slots sized so `count` entries fit under a ~0.7 load factor, then
 * fill from `entries[0..count)` in order. capacity is the next power of two
 * >= count / 0.7, and never below 32. */
static int jyt_json_index_alloc(JytJsonHashIndex *index, JytJsonObject *object, size_t count, int use_region) {
  JytJsonPair *entries = object->entries;
  size_t want = (count * 10u) / 7u + 1u;
  size_t cap = 32u;
  while (cap < want) cap <<= 1u;
  uint64_t *slots = NULL;
  if (use_region) {
    slots = (uint64_t *)jyt_region_carve_aux_for(object, cap * sizeof(uint64_t));
    if (slots) memset(slots, 0, cap * sizeof(uint64_t));
  }
  if (!slots) {
    if (use_region) return 0;
    slots = (uint64_t *)calloc(cap, sizeof(uint64_t));
    if (!slots) return 0;
  }
  index->capacity = cap;
  index->mask = cap - 1u;
  index->used = 0;
  index->slots = slots;
  for (size_t i = 0; i < count; i++) {
    if (entries[i].key) { jyt_json_index_place(index, object, i); index->used++; }
  }
  return 1;
}

/* Build the index for `object` from its current entries. No-op if one already
 * exists, or for exact nodes (which never reach this). On allocation failure the
 * index stays NULL and callers transparently fall back to the linear scan. */
static void jyt_json_index_build(JytJsonObject *object) {
  if (object->index || object->count == 0) return;
  if (object->in_region & JYT_JSON_OBJ_REGION_HEADER) {
    JytJsonHashIndex *ridx = (JytJsonHashIndex *)jyt_region_carve_aux_for(object, sizeof(JytJsonHashIndex));
    if (ridx) {
      memset(ridx, 0, sizeof(JytJsonHashIndex));
      if (jyt_json_index_alloc(ridx, object, object->count, 1)) {
        object->index = ridx;
        object->in_region |= JYT_JSON_OBJ_REGION_INDEX;
        if (jyt_alloc_stats_enabled) jyt_alloc_shard_bump(jyt_alloc_shard_local(), JYT_SHARD_JSON_INDEX_BUILDS, 1);
        return;
      }
    }
  }
  JytJsonHashIndex *index = (JytJsonHashIndex *)calloc(1, sizeof(JytJsonHashIndex));
  if (!index) return;
  if (!jyt_json_index_alloc(index, object, object->count, 0)) { free(index); return; }
  object->index = index;
  object->in_region &= (unsigned char)~JYT_JSON_OBJ_REGION_INDEX;
  if (jyt_alloc_stats_enabled) jyt_alloc_shard_bump(jyt_alloc_shard_local(), JYT_SHARD_JSON_INDEX_BUILDS, 1);
}

/* Gives COPY an index equal to SOURCE_INDEX, for a copy whose entries sit at the same positions as the
 * source's. On allocation failure the copy keeps no index and lookups build one when needed. */
JYT_RT_INTERNAL void jyt_json_index_copy_into(JytJsonObject *copy, const JytJsonHashIndex *source_index) {
  size_t slot_bytes = source_index->capacity * sizeof(uint64_t);
  if (copy->in_region & JYT_JSON_OBJ_REGION_HEADER) {
    JytJsonHashIndex *ridx = (JytJsonHashIndex *)jyt_region_carve_aux_for(copy, sizeof(JytJsonHashIndex));
    uint64_t *rslots = ridx ? (uint64_t *)jyt_region_carve_aux_for(copy, slot_bytes) : NULL;
    if (ridx && rslots) {
      memset(ridx, 0, sizeof(JytJsonHashIndex));
      memcpy(rslots, source_index->slots, slot_bytes);
      ridx->capacity = source_index->capacity;
      ridx->mask = source_index->mask;
      ridx->used = source_index->used;
      ridx->slots = rslots;
      copy->index = ridx;
      copy->in_region |= JYT_JSON_OBJ_REGION_INDEX;
      if (jyt_alloc_stats_enabled) jyt_alloc_shard_bump(jyt_alloc_shard_local(), JYT_SHARD_JSON_INDEX_COPIES, 1);
      return;
    }
  }
  JytJsonHashIndex *index = (JytJsonHashIndex *)calloc(1, sizeof(JytJsonHashIndex));
  if (!index) return;
  uint64_t *slots = (uint64_t *)malloc(slot_bytes);
  if (!slots) { free(index); return; }
  memcpy(slots, source_index->slots, slot_bytes);
  index->capacity = source_index->capacity;
  index->mask = source_index->mask;
  index->used = source_index->used;
  index->slots = slots;
  copy->index = index;
  copy->in_region &= (unsigned char)~JYT_JSON_OBJ_REGION_INDEX;
  if (jyt_alloc_stats_enabled) jyt_alloc_shard_bump(jyt_alloc_shard_local(), JYT_SHARD_JSON_INDEX_COPIES, 1);
}

/* Grow + rehash so a fresh append keeps load factor under ~0.7. */
static int jyt_json_index_grow(JytJsonObject *object) {
  JytJsonHashIndex *index = object->index;
  size_t new_cap = index->capacity << 1u;
  uint64_t *slots = NULL;
  if (object->in_region & JYT_JSON_OBJ_REGION_INDEX) {
    slots = (uint64_t *)jyt_region_carve_aux_for(object, new_cap * sizeof(uint64_t));
    if (slots) memset(slots, 0, new_cap * sizeof(uint64_t));
    else return 0; /* caller rebuilds on heap via jyt_json_index_free_for + next lookup */
  } else {
    slots = (uint64_t *)calloc(new_cap, sizeof(uint64_t));
    if (!slots) return 0;
    free(index->slots);
  }
  index->slots = slots;
  index->capacity = new_cap;
  index->mask = new_cap - 1u;
  index->used = 0;
  for (size_t i = 0; i < object->count; i++) {
    if (object->entries[i].key) { jyt_json_index_place(index, object, i); index->used++; }
  }
  return 1;
}

/* Record a newly appended entry (at entries[entry_index]) in the index. */
static void jyt_json_index_add(JytJsonObject *object, size_t entry_index) {
  JytJsonHashIndex *index = object->index;
  if (!index) return;
  if ((index->used + 1u) * 10u >= index->capacity * 7u) {
    if (!jyt_json_index_grow(object)) { jyt_json_index_free_for(object, index); object->index = NULL; return; }
  }
  jyt_json_index_place(index, object, entry_index);
  index->used++;
}

/* O(1) hashed lookup. Returns the entry pointer or NULL. */
static JytJsonPair *jyt_json_index_lookup(JytJsonObject *object, const char *key, size_t length) {
  JytJsonHashIndex *index = object->index;
  size_t last = __atomic_load_n(&index->last_hit, __ATOMIC_RELAXED);
  if (last && last <= object->count) {
    JytJsonPair *pair = &object->entries[last - 1u];
    if (pair->key && jyt_json_key_equal_range(pair->key, jyt_json_pair_key_length(object, pair), key, length)) return pair;
  }
  uint64_t hash = jyt_json_key_hash(key, length);
  uint64_t tag = JYT_JSON_SLOT_TAG(hash);
  size_t pos = (size_t)hash & index->mask;
  for (;;) {
    uint64_t slot = index->slots[pos];
    if (slot == 0) return NULL;
    if ((slot & 0xffffffff00000000ULL) == tag) {
      size_t entry = JYT_JSON_SLOT_ENTRY(slot);
      JytJsonPair *pair = &object->entries[entry - 1u];
      if (pair->key && jyt_json_key_equal_range(pair->key, jyt_json_pair_key_length(object, pair), key, length)) {
        __atomic_store_n(&index->last_hit, entry, __ATOMIC_RELAXED);
        return pair;
      }
    }
    pos = (pos + 1) & index->mask;
  }
}

/* ============================= end Perf-B ================================ */

/* ================================ REGIONS =================================
 * Specification: docs/developers/regions-and-reuse.md. Read it before changing this section.
 *
 * While a region is the thread's ACTIVE region, the header block of a new record, array or inline string
 * backing is carved from the region's chunks (a pointer bump) instead of malloc'd, and the object's header
 * says so (jyt_json_object_in_region, jyt_json_array_in_region, jyt_string_backing_in_region). Everything
 * allocated later for such an object (grown entries, a hash index, an adopted buffer) comes from malloc and
 * is freed as usual. Reference counting is unchanged: the one difference is that an object whose count
 * reaches zero calls jyt_region_object_died where it would have called free on its header block.
 *
 * WHY THIS IS ALWAYS SAFE: region->held counts the objects carved from the region that are still alive,
 * plus one for the open scope. jyt_region_pop gives up the scope's hold, jyt_region_object_died gives up an
 * object's hold, and the region's chunks are returned only when held reaches zero. Reference counting
 * already guarantees an object dies only after its last reference is gone, so no reference into a chunk can
 * exist when the chunk is reused. MIR's region facts only choose WHERE regions are pushed; a wrong fact can
 * keep a region alive longer (counted in jyt_region_stat_outlived), never make memory unsafe.
 *
 * Carving happens only on the thread whose active region it is, and only while it is active, so a region's
 * chunk list is never touched by two threads. Objects may die on any thread: held is atomic, and an object
 * finds its region through the chunk it lies in (chunks are aligned to JYT_REGION_CHUNK_BYTES and every
 * header block starts inside the first JYT_REGION_CHUNK_BYTES of its chunk). */

/* Exact sizing, for every path that KNOWS the final size at the call and therefore does not want
 * the doubling rule. This comment said "used only by clone" until 2026-09-25 and that was false in
 * a load-bearing way: jyt_llvm_json_object_literal_seed_value calls it with a COMPILED OBJECT
 * LITERAL's exact key count, so a compiled record never takes jyt_json_object_reserve's ladder at
 * all. Reading the false version is what let the small-object inline-entries commit describe the
 * old cost as "JYT_JSON_OBJECT_MIN_CAPACITY rounded up to 4 pairs even for a 2-key record" -- true
 * of the interpreter, wrong for every compiled program, and it inverts the conclusion. The callers,
 * all of which pass a known size: the LLVM literal seed, jyt_json_object_clone (count + 1),
 * jyt_value_copy_isolated (count + 1), and jyt_json_delete.
 */
JYT_RT_INTERNAL void jyt_json_object_reserve_exact(JytJsonObject *object, size_t needed) {
  JYT_RC_ASSERT_LIVE("json_object", "jyt_json_object_reserve_exact", object);
  jyt_json_object_unshape(object);
  if (object->capacity >= needed) return;
  if (needed > JYT_JSON_OBJECT_MAX_CAPACITY) { fprintf(stderr, "hey: a record cannot hold more than %zu keys\n", JYT_JSON_OBJECT_MAX_CAPACITY); abort(); }
  JytJsonPair *grown = jyt_json_object_grow_entries(object, needed);
  object->entries = grown;
  object->capacity = needed;
}

static _Thread_local JytValue jyt_flat_tls_scratch[8];
static _Thread_local unsigned int jyt_flat_tls_scratch_idx = 0;

JYT_RT_INTERNAL JytValue *jyt_flat_tls_scratch_next(void) {
  unsigned int idx = jyt_flat_tls_scratch_idx++ & 7u;
  return &jyt_flat_tls_scratch[idx];
}

static _Atomic uint32_t jyt_flat_layout_id_counter = 1u;

static inline void jyt_flat_desc_ensure_ids(JytFlatRecordDesc *desc) {
  if (__builtin_expect(__atomic_load_n(&desc->layout_id, __ATOMIC_ACQUIRE) != 0u &&
                       __atomic_load_n(&desc->shape_id, __ATOMIC_ACQUIRE) != 0u, 1)) {
    return;
  }
  uint32_t sid = __atomic_load_n(&desc->shape_id, __ATOMIC_ACQUIRE);
  if (sid == 0u) {
    sid = jyt_shaped_keys_shape_id(desc->keys, desc->count);
    __atomic_store_n(&desc->shape_id, sid, __ATOMIC_RELEASE);
  }
  uint32_t lid = __atomic_load_n(&desc->layout_id, __ATOMIC_ACQUIRE);
  if (lid == 0u) {
    uint32_t fresh = atomic_fetch_add_explicit(&jyt_flat_layout_id_counter, 1u, memory_order_relaxed);
    uint32_t expected = 0u;
    (void)__atomic_compare_exchange_n(&desc->layout_id, &expected, fresh, 0, __ATOMIC_RELEASE, __ATOMIC_ACQUIRE);
  }
}

static JytJsonObject *jyt_json_flat_clone(JytJsonObject *object) {
  const JytFlatRecordDesc *desc = jyt_json_flat_desc(object);
  size_t bytes = (size_t)desc->total_bytes;
  JytJsonObject *copy = (JytJsonObject *)jyt_region_carve_object(bytes);
  uint32_t region_flag = copy ? JYT_JSON_SHAPED_REGION_FLAG : 0u;
  if (!copy) {
    copy = (JytJsonObject *)jyt_small_take(bytes);
    jyt_alloc_note_xmalloc(bytes);
  }
  memcpy(copy, object, bytes);
  copy->refs = 1u;
  copy->capacity = (uint32_t)object->count | JYT_JSON_FLAT_FLAG | region_flag;
  if ((desc->flags & 1u) != 0u) {
    for (uint32_t i = 0; i < object->count; i++) {
      if (desc->slot_kinds[i] == JYT_FLAT_SLOT_VALUE) {
        JytValue *dst_v = (JytValue *)(void *)((unsigned char *)copy + desc->offsets[i]);
        *dst_v = jyt_value_for_storage(jyt_value_clone(*dst_v));
      }
    }
  }
  return copy;
}

JYT_RT_INTERNAL JytJsonPair *jyt_json_find_pair_range(JytJsonObject *object, const char *key, size_t length) {
  if (!object || !key) return NULL;
  uint32_t refs = __atomic_load_n(&object->refs, __ATOMIC_ACQUIRE);
  int shared_or_immortal = (refs >= JYT_IMMORTAL_REFS32) || ((refs & JYT_RC_SHARED_ATOMIC_BIT32) != 0u);
  /* Readers use jyt_json_find_value; only a writer, which needs the pair, reaches here with a shaped/flat record. */
  if (shared_or_immortal) {
    if (__builtin_expect(jyt_json_object_is_shaped(object) || jyt_json_object_is_flat(object), 0)) {
      jyt_runtime_error("internal: jyt_json_find_pair_range called on shared shaped record");
      return NULL;
    }
  } else {
    jyt_json_object_unshape(object);
  }
  /* Perf-B: past the threshold, use (building if needed) the O(1) hash index so
   * neither get() nor set_take()'s duplicate check stays O(n). Shared-atomic/immortal maps
   * pre-seal their index before publish, so readers never mutate object->index. */
  if (!object->index && object->count >= JYT_JSON_INDEX_THRESHOLD && !shared_or_immortal) jyt_json_index_build(object);
  if (object->index) return jyt_json_index_lookup(object, key, length);
  JYT_JSON_FOREACH(pair, object) {
    /* Compiled keys are mergeable constants, so a read usually passes the very pointer the literal stored. */
    if (pair->key && jyt_json_key_equal_range(pair->key, jyt_json_pair_key_length(object, pair), key, length)) return pair;
  }
  return NULL;
}

static void jyt_json_object_set_take_keyed(JytJsonObject *object, const char *key, size_t length, JytValue value, int borrow) {
  value = jyt_value_for_storage(value);
  /* I5 (a): the receiver must be live at an in-place store and the stored child must not be the receiver (I5 acyclicity, O(1)) */
  JYT_RC_ASSERT_LIVE("json_object", "jyt_json_object_set_take", object);
  jyt_rc_assert_acyclic(object, value, "jyt_json_object_set_take");
  if (jyt_json_object_is_flat(object)) {
    int slot = jyt_json_flat_find_slot_range(object, key, length);
    if (slot >= 0 && jyt_json_flat_slot_try_write(object, (uint32_t)slot, value)) {
      return;
    }
    jyt_json_object_unshape(object);
  }
  JytValue *existing = jyt_json_find_value_range(object, key, length);
  if (existing) {
    /* DUPLICATE KEY: overwrite in place so the key keeps its ORIGINAL insertion position -- observable on the JSON round-trip, and pinned */
    JytValue old = *existing;
    *existing = value;
    jyt_value_release(old);
    return;
  }
  void *field_slots[] = {&value};
  JytFrameCleanup field_frame;
  jyt_frame_cleanup_push(&field_frame, field_slots, "V", 1);
  uint32_t prev_shape = object->shape_id;
  jyt_json_object_unshape(object);
  /* BORROW: 0 copies the key, 1 borrows a static key (only while every key is borrowed and NUL-free), 2 retains an SDS key. */
  if (borrow == 1 && ((object->count && !object->keys_borrowed) || (length > 0 && memchr(key, '\0', length) != NULL))) borrow = 0;
  if (borrow != 1) jyt_json_object_promote_borrowed_keys(object);
  jyt_json_object_reserve(object, object->count + 1);
  JytJsonPair *pair = &object->entries[object->count++];
  if (borrow == 2) jyt_sds_retain(key);
  pair->key = borrow ? (char *)key : jyt_json_key_copy_range(key, length);
  object->keys_borrowed = (unsigned char)(borrow == 1);
  pair->value = value;
  value = jyt_nil(); /* The collection now owns the field. */
  /* Perf-B: keep the index in step with the append. If it already exists, add
   * the one new slot (O(1) amortized); otherwise build it once we've crossed the
   * threshold. reserve() may have realloc'd entries, but the index stores
   * positions, not pointers, so it stays valid. */
  if (object->index) jyt_json_index_add(object, object->count - 1);
  else if (object->count >= JYT_JSON_INDEX_THRESHOLD) jyt_json_index_build(object);
  /* Deterministic shape transition for static borrowed keys; dynamic mutations fall back to dictionary mode (shape_id = 0). */
  if (borrow == 1 && prev_shape != 0) {
    object->shape_id = jyt_shape_transition_range(prev_shape, key, length, 1);
  } else {
    jyt_json_object_invalidate_shape(object);
  }
  jyt_frame_cleanup_pop(&field_frame);
}

JYT_RT_INTERNAL void jyt_json_object_set_take(JytJsonObject *object, const char *key, JytValue value) {
  jyt_json_object_set_take_keyed(object, key, strlen(key), value, 0);
}

JYT_RT_INTERNAL void jyt_json_object_set_take_range(JytJsonObject *object, const char *key, size_t length, JytValue value) {
  jyt_json_object_set_take_keyed(object, key, length, value, 0);
}

JYT_RT_INTERNAL void jyt_json_object_set_take_static(JytJsonObject *object, const char *key, JytValue value) {
  jyt_json_object_set_take_keyed(object, key, strlen(key), value, 1);
}

/* KEY is an SDS String from compiled code: the map shares it by refcount; NULL is the empty String. */
JYT_RT_INTERNAL void jyt_json_object_set_take_sds(JytJsonObject *object, const char *key, JytValue value) {
  if (!key) key = jyt_short_string_text[0];
  jyt_json_object_set_take_keyed(object, key, jyt_sds_length(key), value, 2);
}

/* Copy one value from a live source map without recopying its immutable key.
 * Source and destination own separate field credits; static schema/shape keys
 * remain borrowed, while ordinary counted SDS keys acquire a reference. The
 * caller keeps SOURCE alive through the store. No values are deep-shared. */
static void jyt_json_object_copy_entry(JytJsonObject *destination,
                                      JytJsonObject *source, uint32_t index) {
  const char *key = jyt_json_key_at(source, index);
  JytValue tmp;
  JytValue value = jyt_value_clone(*jyt_json_value_at_into(source, index, &tmp));
  if (jyt_json_object_is_shaped(source) || jyt_json_object_is_flat(source) || source->keys_borrowed)
    jyt_json_object_set_take_static(destination, key, value);
  else
    jyt_json_object_set_take_sds(destination, key, value);
}

JYT_RT_INTERNAL void jyt_json_object_release(JytJsonObject *object) {
  if (!object) return;
  int shaped = jyt_json_object_is_shaped(object);
  int flat = jyt_json_object_is_flat(object);
  /* I5 (a): CHOKEPOINT 3/6 -- death. A shared release is normal under copy-on-write; the LIVE assert
   * catches a release of a header that is already dead. */
  JYT_RC_ASSERT_LIVE("json_object", "jyt_json_object_release", object);
  uint32_t refs = __atomic_load_n(&object->refs, __ATOMIC_ACQUIRE);
  if (refs >= JYT_IMMORTAL_REFS32) return;
  if (refs & JYT_RC_SHARED_ATOMIC_BIT32) {
    uint32_t prev = __atomic_fetch_sub(&object->refs, 1u, __ATOMIC_ACQ_REL);
    if ((prev & ~JYT_RC_SHARED_ATOMIC_BIT32) > 1u) return;
  } else {
    while (refs > 1u) {
      if (__atomic_compare_exchange_n(&object->refs, &refs, refs - 1u, 1, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return;
    }
  }
  if (flat) {
    const JytFlatRecordDesc *desc = jyt_json_flat_desc(object);
    if ((desc->flags & 1u) != 0u) {
      for (uint32_t i = 0; i < object->count; i++) {
        if (desc->slot_kinds[i] == JYT_FLAT_SLOT_VALUE) {
          JytValue *sv = (JytValue *)(void *)((unsigned char *)object + desc->offsets[i]);
          jyt_value_release(*sv);
        }
      }
    }
    if (object->capacity & JYT_JSON_SHAPED_REGION_FLAG) jyt_region_object_died(object);
    else jyt_small_give(object, (size_t)desc->total_bytes);
    return;
  }
  if (shaped) {
    /* OPTION C2: the keys are compiled constants and the values live in the same block. */
    JytValue *values = jyt_json_shaped_values(object);
    for (uint32_t i = 0; i < object->count; i++) jyt_value_release(values[i]);
    if (object->capacity & JYT_JSON_SHAPED_REGION_FLAG) jyt_region_object_died(object);
    else jyt_small_give(object, JYT_JSON_SHAPED_VALUES_OFFSET + (size_t)object->count * sizeof(JytValue));
    return;
  }
  for (size_t i = 0; i < object->count; i++) {
    if (!object->keys_borrowed) jyt_sds_release(object->entries[i].key);
    jyt_value_release(object->entries[i].value);
  }
  if (!jyt_json_object_entries_inline(object) && !(object->in_region & JYT_JSON_OBJ_REGION_ENTRIES)) free(object->entries);
  jyt_json_index_free_for(object, object->index);  /* Perf-B: side table, NULL for small maps */
  /* A record unshaped in place keeps its larger shaped block, which still fits the general header class. */
  if (object->in_region & JYT_JSON_OBJ_REGION_HEADER) jyt_region_object_died(object);
  else jyt_small_give(object, sizeof(JytJsonObject));
}

JYT_RT_INTERNAL JytJsonObject *jyt_json_object_clone(JytJsonObject *object) {
  /* I5 (a): CHOKEPOINT 2/6 -- copy; the copy's refs comes from _new and the SOURCE is untouched, because clone is still a DEEP copy */
  JYT_RC_ASSERT_LIVE("json_object", "jyt_json_object_clone (source)", object);
  if (object && jyt_json_object_is_flat(object)) {
    const JytFlatRecordDesc *desc = jyt_json_flat_desc(object);
    if (__builtin_expect(jyt_opt_profile_enabled, 0)) {
      jyt_opt_note_cow_copy((size_t)desc->total_bytes, (uintptr_t)__builtin_return_address(0));
    }
#ifdef JYT_RUNTIME_TEST_HOOKS
    if (jyt_alloc_stats_enabled) {
      jyt_alloc_count(JYT_SHARD_DEEP_COPIES);
      jyt_alloc_shard_bump(jyt_alloc_shard_local(), JYT_SHARD_DEEP_COPY_BYTES, desc->total_bytes);
    }
#endif
    return jyt_json_flat_clone(object);
  }
  JytJsonObject *copy = jyt_json_object_new();
  if (!object || object->count == 0) return copy;
  if (__builtin_expect(jyt_opt_profile_enabled, 0)) {
    jyt_opt_note_cow_copy(sizeof(JytJsonObject) + (size_t)object->count * sizeof(copy->entries[0]),
                          (uintptr_t)__builtin_return_address(0));
  }
#ifdef JYT_RUNTIME_TEST_HOOKS
  if (jyt_alloc_stats_enabled) {
    jyt_alloc_count(JYT_SHARD_DEEP_COPIES);
    jyt_alloc_shard_bump(jyt_alloc_shard_local(), JYT_SHARD_DEEP_COPY_BYTES, object->count * sizeof(copy->entries[0]));
  }
#endif
  /* BULK COPY sized EXACTLY count+1, not by the doubling rule: a clone is the first half of a put, so the whole put is one allocation */
  jyt_json_object_reserve_exact(copy, object->count + 1);
  /* Map keys are immutable SDS Strings: COW copies entries, not their bytes.
   * Static keys have no SDS header and retain their borrowed representation. */
  int shaped_source = jyt_json_object_is_shaped(object);
  int borrow_keys = shaped_source || object->keys_borrowed;
  for (uint32_t i = 0; i < object->count; i++) {
    const char *key = jyt_json_key_at(object, i);
    if (!borrow_keys) jyt_sds_retain(key);
    copy->entries[i].key = (char *)key;
    copy->entries[i].value = jyt_value_clone(*jyt_json_value_at(object, i));
  }
  copy->keys_borrowed = (unsigned char)borrow_keys;
  copy->count = object->count;
  /* Same key sequence => same shape: carry the source's cached shape; shape_id 0 stays the uncomputed sentinel */
  copy->shape_id = object->shape_id;
  /* Every entry sits at its source position, so the source's hash index is valid for the copy as it stands:
   * copy the slots instead of letting the next lookup hash every key again (BOTTLENECKS row 13). A shaped
   * source has no index: its first value occupies that field. */
  if (!shaped_source && object->index) jyt_json_index_copy_into(copy, object->index);
  return copy;
}

JYT_RT_INTERNAL JytValue jyt_json_value_take(JytJsonObject *object) {
  JytValue value = {0};
  value.kind = JYT_JSON;
  value.as.json_value = object;
  return value;
}

JYT_RT_INTERNAL JytValue jyt_json_array_value_take(JytJsonArray *array) {
  JytValue value = {0};
  value.kind = JYT_ARRAY;
  value.as.array_value = array;
  return value;
}


JYT_RT_INTERNAL JytJsonObject *jyt_json_shaped_new_uninit(const char *const *keys, uint32_t count);

/* =========================================================================
 * Track B (Pos 991.3): JYT_ARRAY_REPR_RECORD -- Contiguous AoS Record Arrays
 *
 * Homogeneous arrays of flat or shaped records store fields contiguously in a
 * single JytRecordArrayBuf allocation (48-byte 16B-aligned header followed by
 * cap * elem_bytes payload). Pure-primitive records copy/drop in O(1) memcpy /
 * free with zero per-element JytJsonObject heap allocations; records containing
 * managed JytValue fields retain/release those slots cleanly under Perceus COW.
 * Inserting any incompatible shape or non-record widens once to BOXED.
 * ========================================================================= */
static inline unsigned char *jyt_record_array_data(const JytRecordArrayBuf *buf) {
  return (unsigned char *)(void *)(buf + 1);
}

static size_t jyt_record_array_total_bytes(size_t cap, uint32_t elem_bytes) {
  if (elem_bytes > 0u && cap > (SIZE_MAX - sizeof(JytRecordArrayBuf)) / (size_t)elem_bytes) {
    fprintf(stderr, "hey: out of memory\n");
    abort();
  }
  return sizeof(JytRecordArrayBuf) + cap * (size_t)elem_bytes;
}

static void jyt_record_array_alloc_buf(JytJsonArray *array, size_t cap,
                                       const JytFlatRecordDesc *desc,
                                       const char *const *keys,
                                       uint32_t shape_id, uint32_t layout_id,
                                       uint32_t field_count, uint32_t elem_bytes,
                                       uint32_t has_managed) {
  size_t total = jyt_record_array_total_bytes(cap, elem_bytes);
  int old_inline = jyt_json_array_values_inline(array);
  int old_reg_storage = jyt_json_array_storage_in_region(array);
  void *old_raw = array->storage.raw_data;
  size_t new_storage_flag = 0;
  JytRecordArrayBuf *buf = NULL;
  if (jyt_json_array_in_region(array)) {
    buf = (JytRecordArrayBuf *)jyt_region_carve_aux_for(array, total);
    if (buf) new_storage_flag = JYT_JSON_ARRAY_STORAGE_REGION_FLAG;
  }
  if (!buf) {
    buf = (JytRecordArrayBuf *)malloc(total);
    if (!buf) { fprintf(stderr, "hey: out of memory\n"); abort(); }
  }
  buf->desc = desc;
  buf->keys = keys;
  buf->shape_id = shape_id;
  buf->layout_id = layout_id;
  buf->field_count = field_count;
  buf->elem_bytes = elem_bytes;
  buf->has_managed = has_managed;
  buf->reserved = 0u;
  buf->pad_align = 0ULL;
  if (old_raw && !old_inline && !old_reg_storage) free(old_raw);
  array->storage.rec_buf = buf;
  array->capacity = cap | (array->capacity & JYT_JSON_ARRAY_REGION_FLAG) |
                    new_storage_flag | jyt_json_array_repr_bits(JYT_ARRAY_REPR_RECORD);
}

static void jyt_record_array_grow(JytJsonArray *array, size_t next_cap) {
  JytRecordArrayBuf *old_buf = array->storage.rec_buf;
  uint32_t elem_bytes = old_buf->elem_bytes;
  size_t total = jyt_record_array_total_bytes(next_cap, elem_bytes);
  size_t copy_bytes = sizeof(JytRecordArrayBuf) + array->count * (size_t)elem_bytes;
  int old_inline = jyt_json_array_values_inline(array);
  int old_reg_storage = jyt_json_array_storage_in_region(array);
  if (jyt_json_array_in_region(array)) {
    JytRecordArrayBuf *carved = (JytRecordArrayBuf *)jyt_region_carve_aux_for(array, total);
    if (carved) {
      memcpy(carved, old_buf, copy_bytes);
      if (!old_inline && !old_reg_storage) free(old_buf);
      array->storage.rec_buf = carved;
      array->capacity = next_cap | JYT_JSON_ARRAY_REGION_FLAG | JYT_JSON_ARRAY_STORAGE_REGION_FLAG |
                        jyt_json_array_repr_bits(JYT_ARRAY_REPR_RECORD);
      return;
    }
  }
  JytRecordArrayBuf *buf;
  if (old_inline || old_reg_storage) {
    buf = (JytRecordArrayBuf *)malloc(total);
    if (buf) memcpy(buf, old_buf, copy_bytes);
  } else {
    buf = (JytRecordArrayBuf *)realloc(old_buf, total);
  }
  if (!buf) { fprintf(stderr, "hey: out of memory\n"); abort(); }
  array->storage.rec_buf = buf;
  array->capacity = next_cap | (array->capacity & JYT_JSON_ARRAY_REGION_FLAG) |
                    jyt_json_array_repr_bits(JYT_ARRAY_REPR_RECORD);
}

static inline void jyt_record_array_zero_managed_slot(const JytRecordArrayBuf *buf, unsigned char *slot) {
  if (!buf->has_managed) return;
  if (buf->desc) {
    const JytFlatRecordDesc *desc = buf->desc;
    for (uint32_t k = 0; k < buf->field_count; k++) {
      if (desc->slot_kinds[k] == JYT_FLAT_SLOT_VALUE) {
        JytValue *sv = (JytValue *)(void *)(slot + desc->offsets[k] - JYT_JSON_SHAPED_VALUES_OFFSET);
        *sv = jyt_nil();
      }
    }
  } else {
    JytValue *vals = (JytValue *)(void *)slot;
    for (uint32_t k = 0; k < buf->field_count; k++) vals[k] = jyt_nil();
  }
}

static inline void jyt_record_array_release_slot(const JytRecordArrayBuf *buf, size_t index) {
  if (!buf->has_managed) return;
  unsigned char *slot = jyt_record_array_data(buf) + index * (size_t)buf->elem_bytes;
  if (buf->desc) {
    const JytFlatRecordDesc *desc = buf->desc;
    for (uint32_t k = 0; k < buf->field_count; k++) {
      if (desc->slot_kinds[k] == JYT_FLAT_SLOT_VALUE) {
        JytValue *sv = (JytValue *)(void *)(slot + desc->offsets[k] - JYT_JSON_SHAPED_VALUES_OFFSET);
        jyt_value_release(*sv);
      }
    }
  } else {
    JytValue *vals = (JytValue *)(void *)slot;
    for (uint32_t k = 0; k < buf->field_count; k++) jyt_value_release(vals[k]);
  }
}

static void jyt_record_array_retain_range(const JytRecordArrayBuf *buf, size_t start, size_t count) {
  if (!buf->has_managed || count == 0) return;
  unsigned char *base = jyt_record_array_data(buf) + start * (size_t)buf->elem_bytes;
  if (buf->desc) {
    const JytFlatRecordDesc *desc = buf->desc;
    for (size_t i = 0; i < count; i++) {
      unsigned char *slot = base + i * (size_t)buf->elem_bytes;
      for (uint32_t k = 0; k < buf->field_count; k++) {
        if (desc->slot_kinds[k] == JYT_FLAT_SLOT_VALUE) {
          JytValue *sv = (JytValue *)(void *)(slot + desc->offsets[k] - JYT_JSON_SHAPED_VALUES_OFFSET);
          *sv = jyt_value_for_storage(jyt_value_clone(*sv));
        }
      }
    }
  } else {
    JytValue *vals = (JytValue *)(void *)base;
    size_t total = count * (size_t)buf->field_count;
    for (size_t i = 0; i < total; i++) {
      vals[i] = jyt_value_for_storage(jyt_value_clone(vals[i]));
    }
  }
}

static inline int jyt_record_array_obj_compatible(const JytRecordArrayBuf *buf, const JytJsonObject *obj) {
  if (!buf || !obj) return 0;
  if (buf->desc) {
    if (!jyt_json_object_is_flat(obj)) return 0;
    const JytFlatRecordDesc *odesc = jyt_json_flat_desc(obj);
    if (__builtin_expect(odesc == buf->desc, 1)) return 1;
    if (buf->layout_id != 0u && odesc &&
        __atomic_load_n(&odesc->layout_id, __ATOMIC_RELAXED) == buf->layout_id) {
      return 1;
    }
    return 0;
  }
  return jyt_json_object_is_shaped(obj) &&
         obj->count == buf->field_count &&
         obj->shape_id != 0u &&
         obj->shape_id == buf->shape_id;
}

static inline void jyt_record_array_write_from_obj(const JytRecordArrayBuf *buf,
                                                   unsigned char *slot,
                                                   JytJsonObject *obj,
                                                   int consume_obj) {
  uint32_t refs = __atomic_load_n(&obj->refs, __ATOMIC_ACQUIRE);
  int move_fields = consume_obj && (refs == 1u);
  if (buf->desc) {
    memcpy(slot, (const unsigned char *)obj + JYT_JSON_SHAPED_VALUES_OFFSET, buf->elem_bytes);
    if (!move_fields && buf->has_managed) {
      const JytFlatRecordDesc *desc = buf->desc;
      for (uint32_t k = 0; k < buf->field_count; k++) {
        if (desc->slot_kinds[k] == JYT_FLAT_SLOT_VALUE) {
          JytValue *sv = (JytValue *)(void *)(slot + desc->offsets[k] - JYT_JSON_SHAPED_VALUES_OFFSET);
          *sv = jyt_value_for_storage(jyt_value_clone(*sv));
        }
      }
    }
    if (consume_obj) {
      if (move_fields) {
        if (obj->capacity & JYT_JSON_SHAPED_REGION_FLAG) jyt_region_object_died(obj);
        else jyt_small_give(obj, (size_t)buf->desc->total_bytes);
      } else {
        jyt_json_object_release(obj);
      }
    }
    return;
  }
  JytValue *dst = (JytValue *)(void *)slot;
  JytValue *src = jyt_json_shaped_values(obj);
  if (move_fields) {
    memcpy(dst, src, (size_t)buf->field_count * sizeof(JytValue));
    if (obj->capacity & JYT_JSON_SHAPED_REGION_FLAG) jyt_region_object_died(obj);
    else jyt_small_give(obj, JYT_JSON_SHAPED_VALUES_OFFSET + (size_t)obj->count * sizeof(JytValue));
  } else {
    for (uint32_t k = 0; k < buf->field_count; k++) {
      dst[k] = jyt_value_for_storage(jyt_value_clone(src[k]));
    }
    if (consume_obj) jyt_json_object_release(obj);
  }
}

static JytJsonObject *jyt_record_array_materialize_obj(const JytRecordArrayBuf *buf, size_t index, int move_fields) {
  const unsigned char *src = jyt_record_array_data(buf) + index * (size_t)buf->elem_bytes;
  if (buf->desc) {
    const JytFlatRecordDesc *desc = buf->desc;
    size_t bytes = (size_t)desc->total_bytes;
    JytJsonObject *obj = (JytJsonObject *)jyt_region_carve_object(bytes);
    uint32_t region_flag = obj ? JYT_JSON_SHAPED_REGION_FLAG : 0u;
    if (!obj) {
      obj = (JytJsonObject *)jyt_small_take(bytes);
      jyt_alloc_note_xmalloc(bytes);
    }
    obj->refs = 1u;
    obj->count = buf->field_count;
    obj->capacity = buf->field_count | JYT_JSON_FLAT_FLAG | region_flag;
    obj->shape_id = buf->shape_id;
    obj->entries = (JytJsonPair *)(void *)desc;
    memcpy((unsigned char *)obj + JYT_JSON_SHAPED_VALUES_OFFSET, src, buf->elem_bytes);
    if (!move_fields && buf->has_managed) {
      for (uint32_t k = 0; k < buf->field_count; k++) {
        if (desc->slot_kinds[k] == JYT_FLAT_SLOT_VALUE) {
          JytValue *sv = (JytValue *)(void *)((unsigned char *)obj + desc->offsets[k]);
          *sv = jyt_value_for_storage(jyt_value_clone(*sv));
        }
      }
    }
    return obj;
  }
  JytJsonObject *obj = jyt_json_shaped_new_uninit(buf->keys, buf->field_count);
  obj->shape_id = buf->shape_id;
  JytValue *dst = jyt_json_shaped_values(obj);
  const JytValue *svals = (const JytValue *)(const void *)src;
  if (move_fields) {
    memcpy(dst, svals, (size_t)buf->field_count * sizeof(JytValue));
  } else {
    for (uint32_t k = 0; k < buf->field_count; k++) {
      dst[k] = jyt_value_for_storage(jyt_value_clone(svals[k]));
    }
  }
  return obj;
}

JYT_RT_INTERNAL JytValue jyt_json_array_materialize_record_elem(const JytJsonArray *array, size_t index) {
  if (!array || jyt_json_array_repr(array) != JYT_ARRAY_REPR_RECORD || !array->storage.rec_buf) {
    return jyt_nil();
  }
  return jyt_json_value_take(jyt_record_array_materialize_obj(array->storage.rec_buf, index, 0));
}

static inline int jyt_record_array_buf_compatible(const JytRecordArrayBuf *a, const JytRecordArrayBuf *b) {
  if (!a || !b) return 0;
  if (a->desc || b->desc) {
    if (!a->desc || !b->desc) return 0;
    return a->desc == b->desc || (a->layout_id != 0u && a->layout_id == b->layout_id);
  }
  return a->field_count == b->field_count && a->shape_id != 0u && a->shape_id == b->shape_id;
}

/* The one place an array's element storage changes size inside a given representation. Inline values are copied
 * out to malloc (the inline flag is cleared); the region flag is kept. */
JYT_RT_INTERNAL void jyt_json_array_resize_storage(JytJsonArray *array, size_t next, JytArrayRepr repr) {
  size_t elem_sz = jyt_json_array_elem_size(repr);
  size_t bytes = next * elem_sz;
  int old_inline = jyt_json_array_values_inline(array);
  int old_reg_storage = jyt_json_array_storage_in_region(array);
  if (jyt_json_array_in_region(array)) {
    void *carved = jyt_region_carve_aux_for(array, bytes);
    if (carved) {
      if (array->count && array->storage.raw_data) memcpy(carved, array->storage.raw_data, array->count * elem_sz);
      if (array->storage.raw_data && !old_inline && !old_reg_storage) free(array->storage.raw_data);
      array->storage.raw_data = carved;
      array->capacity = next | JYT_JSON_ARRAY_REGION_FLAG | JYT_JSON_ARRAY_STORAGE_REGION_FLAG | jyt_json_array_repr_bits(repr);
      return;
    }
  }
  void *buf;
  if (old_inline || old_reg_storage || !array->storage.raw_data) {
    buf = malloc(bytes);
    if (buf && array->count && array->storage.raw_data) {
      memcpy(buf, array->storage.raw_data, array->count * elem_sz);
    }
  } else {
    buf = realloc(array->storage.raw_data, bytes);
  }
  if (!buf) { fprintf(stderr, "hey: out of memory\n"); abort(); }
  array->storage.raw_data = buf;
  array->capacity = next | (array->capacity & JYT_JSON_ARRAY_REGION_FLAG) | jyt_json_array_repr_bits(repr);
}

/* Transparent one-way widening to JYT_ARRAY_REPR_BOXED when a heterogeneous element is stored or a caller
 * requires addressable JytValue slots (e.g. generic qsort / merge-sort). */
static void jyt_json_array_ensure_boxed(JytJsonArray *array) {
  if (!array) return;
  JytArrayRepr repr = jyt_json_array_repr(array);
  if (repr == JYT_ARRAY_REPR_BOXED && array->storage.items) return;
  size_t count = array->count;
  size_t cap = jyt_json_array_capacity(array);
  size_t next_cap = cap >= count ? (cap ? cap : (count ? count : 4)) : count;
  size_t bytes = next_cap * sizeof(JytValue);
  size_t new_storage_flag = 0;
  JytValue *items = NULL;
  if (jyt_json_array_in_region(array)) {
    items = (JytValue *)jyt_region_carve_aux_for(array, bytes);
    if (items) new_storage_flag = JYT_JSON_ARRAY_STORAGE_REGION_FLAG;
  }
  if (!items) {
    items = (JytValue *)malloc(bytes);
    if (!items) { fprintf(stderr, "hey: out of memory\n"); abort(); }
  }
  if (repr == JYT_ARRAY_REPR_I64) {
    const int64_t *src = array->storage.i64_items;
    for (size_t i = 0; i < count; i++) items[i] = jyt_i64_to_value(src[i]);
  } else if (repr == JYT_ARRAY_REPR_F64) {
    const double *src = array->storage.f64_items;
    for (size_t i = 0; i < count; i++) items[i] = jyt_f64_to_value_unchecked(src[i]);
  } else if (repr == JYT_ARRAY_REPR_BOOL) {
    const uint8_t *src = array->storage.bool_items;
    for (size_t i = 0; i < count; i++) items[i] = jyt_bool(src[i] != 0);
  } else if (repr == JYT_ARRAY_REPR_RECORD && array->storage.rec_buf) {
    const JytRecordArrayBuf *buf = array->storage.rec_buf;
    for (size_t i = 0; i < count; i++) {
      items[i] = jyt_json_value_take(jyt_record_array_materialize_obj(buf, i, 1));
    }
  }
  if (!jyt_json_array_values_inline(array) && !jyt_json_array_storage_in_region(array)) free(array->storage.raw_data);
  array->storage.items = items;
  array->capacity = next_cap | (array->capacity & JYT_JSON_ARRAY_REGION_FLAG) | new_storage_flag | jyt_json_array_repr_bits(JYT_ARRAY_REPR_BOXED);
}

JYT_RT_INTERNAL JytJsonArray *jyt_json_array_new(void) {
  jyt_rt_containers_ensure_ops();
  JytJsonArray *array = (JytJsonArray *)jyt_region_carve_object(sizeof(JytJsonArray));
  size_t region_flag = array ? JYT_JSON_ARRAY_REGION_FLAG : 0;
  if (!array) {
    array = (JytJsonArray *)jyt_small_take(sizeof(JytJsonArray));
    jyt_alloc_note_xmalloc(sizeof(JytJsonArray));
  }
  array->refs = 1; /* I5 (a): CHOKEPOINT 4/6 -- birth. One allocation site */
  array->count = 0;
  array->capacity = region_flag;
  array->storage.raw_data = NULL;
  return array;
}

static void jyt_json_array_append_i64(JytJsonArray *array, int64_t value) {
  JYT_RC_ASSERT_LIVE("json_array", "jyt_json_array_append_i64", array);
  JytArrayRepr repr = jyt_json_array_repr(array);
  if (__builtin_expect(repr == JYT_ARRAY_REPR_I64, 1)) {
    size_t cap = jyt_json_array_capacity(array);
    if (__builtin_expect(array->count == cap || !array->storage.raw_data, 0)) {
      jyt_json_array_resize_storage(array, array->storage.raw_data ? (cap ? cap * 2 : 4) : (cap ? cap : 4), JYT_ARRAY_REPR_I64);
    }
    array->storage.i64_items[array->count++] = value;
    jyt_alloc_count(JYT_SHARD_ARRAY_APPENDS);
    return;
  }
  if (repr == JYT_ARRAY_REPR_EMPTY) {
    size_t cap = jyt_json_array_capacity(array);
    if (jyt_json_array_values_inline(array) && array->storage.raw_data && cap > 0) {
      array->capacity = (array->capacity & ~JYT_JSON_ARRAY_REPR_MASK) | jyt_json_array_repr_bits(JYT_ARRAY_REPR_I64);
    } else {
      jyt_json_array_resize_storage(array, cap ? cap : 4, JYT_ARRAY_REPR_I64);
    }
    array->storage.i64_items[array->count++] = value;
    jyt_alloc_count(JYT_SHARD_ARRAY_APPENDS);
    return;
  }
  jyt_json_array_ensure_boxed(array);
  size_t cap = jyt_json_array_capacity(array);
  if (array->count == cap) {
    jyt_json_array_resize_storage(array, cap ? cap * 2 : 4, JYT_ARRAY_REPR_BOXED);
  }
  array->storage.items[array->count++] = jyt_i64_to_value(value);
  jyt_alloc_count(JYT_SHARD_ARRAY_APPENDS);
}

static void jyt_json_array_append_f64_finite(JytJsonArray *array, double value) {
  JYT_RC_ASSERT_LIVE("json_array", "jyt_json_array_append_f64", array);
  JytArrayRepr repr = jyt_json_array_repr(array);
  if (__builtin_expect(repr == JYT_ARRAY_REPR_F64, 1)) {
    size_t cap = jyt_json_array_capacity(array);
    if (__builtin_expect(array->count == cap || !array->storage.raw_data, 0)) {
      jyt_json_array_resize_storage(array, array->storage.raw_data ? (cap ? cap * 2 : 4) : (cap ? cap : 4), JYT_ARRAY_REPR_F64);
    }
    array->storage.f64_items[array->count++] = value;
    jyt_alloc_count(JYT_SHARD_ARRAY_APPENDS);
    return;
  }
  if (repr == JYT_ARRAY_REPR_EMPTY) {
    size_t cap = jyt_json_array_capacity(array);
    if (jyt_json_array_values_inline(array) && array->storage.raw_data && cap > 0) {
      array->capacity = (array->capacity & ~JYT_JSON_ARRAY_REPR_MASK) | jyt_json_array_repr_bits(JYT_ARRAY_REPR_F64);
    } else {
      jyt_json_array_resize_storage(array, cap ? cap : 4, JYT_ARRAY_REPR_F64);
    }
    array->storage.f64_items[array->count++] = value;
    jyt_alloc_count(JYT_SHARD_ARRAY_APPENDS);
    return;
  }
  jyt_json_array_ensure_boxed(array);
  size_t cap = jyt_json_array_capacity(array);
  if (array->count == cap) {
    jyt_json_array_resize_storage(array, cap ? cap * 2 : 4, JYT_ARRAY_REPR_BOXED);
  }
  array->storage.items[array->count++] = jyt_f64_to_value_unchecked(value);
  jyt_alloc_count(JYT_SHARD_ARRAY_APPENDS);
}

static void jyt_json_array_set_i64(JytJsonArray *array, size_t index, int64_t value) {
  JYT_RC_ASSERT_LIVE("json_array", "jyt_json_array_set_i64", array);
  if (__builtin_expect(jyt_json_array_repr(array) == JYT_ARRAY_REPR_I64, 1)) {
    array->storage.i64_items[index] = value;
    return;
  }
  jyt_json_array_ensure_boxed(array);
  jyt_value_release(array->storage.items[index]);
  array->storage.items[index] = jyt_i64_to_value(value);
}

static void jyt_json_array_set_f64_finite(JytJsonArray *array, size_t index, double value) {
  JYT_RC_ASSERT_LIVE("json_array", "jyt_json_array_set_f64", array);
  if (__builtin_expect(jyt_json_array_repr(array) == JYT_ARRAY_REPR_F64, 1)) {
    array->storage.f64_items[index] = value;
    return;
  }
  jyt_json_array_ensure_boxed(array);
  jyt_value_release(array->storage.items[index]);
  array->storage.items[index] = jyt_f64_to_value_unchecked(value);
}

static void jyt_json_array_append_bool(JytJsonArray *array, int value) {
  JYT_RC_ASSERT_LIVE("json_array", "jyt_json_array_append_bool", array);
  uint8_t bv = value ? 1u : 0u;
  JytArrayRepr repr = jyt_json_array_repr(array);
  if (__builtin_expect(repr == JYT_ARRAY_REPR_BOOL, 1)) {
    size_t cap = jyt_json_array_capacity(array);
    if (__builtin_expect(array->count == cap || !array->storage.raw_data, 0)) {
      jyt_json_array_resize_storage(array, array->storage.raw_data ? (cap ? cap * 2 : 8) : (cap ? cap : 8), JYT_ARRAY_REPR_BOOL);
    }
    array->storage.bool_items[array->count++] = bv;
    jyt_alloc_count(JYT_SHARD_ARRAY_APPENDS);
    return;
  }
  if (repr == JYT_ARRAY_REPR_EMPTY) {
    size_t cap = jyt_json_array_capacity(array);
    if (jyt_json_array_values_inline(array) && array->storage.raw_data && cap > 0) {
      array->capacity = (array->capacity & ~JYT_JSON_ARRAY_REPR_MASK) | jyt_json_array_repr_bits(JYT_ARRAY_REPR_BOOL);
    } else {
      jyt_json_array_resize_storage(array, cap ? cap : 8, JYT_ARRAY_REPR_BOOL);
    }
    array->storage.bool_items[array->count++] = bv;
    jyt_alloc_count(JYT_SHARD_ARRAY_APPENDS);
    return;
  }
  jyt_json_array_ensure_boxed(array);
  size_t cap = jyt_json_array_capacity(array);
  if (array->count == cap) {
    jyt_json_array_resize_storage(array, cap ? cap * 2 : 4, JYT_ARRAY_REPR_BOXED);
  }
  array->storage.items[array->count++] = jyt_bool(bv != 0);
  jyt_alloc_count(JYT_SHARD_ARRAY_APPENDS);
}

static void jyt_json_array_set_bool(JytJsonArray *array, size_t index, int value) {
  JYT_RC_ASSERT_LIVE("json_array", "jyt_json_array_set_bool", array);
  if (__builtin_expect(jyt_json_array_repr(array) == JYT_ARRAY_REPR_BOOL, 1)) {
    array->storage.bool_items[index] = value ? 1u : 0u;
    return;
  }
  jyt_json_array_ensure_boxed(array);
  jyt_value_release(array->storage.items[index]);
  array->storage.items[index] = jyt_bool(value != 0);
}

JYT_RT_INTERNAL void jyt_json_array_append_take(JytJsonArray *array, JytValue value) {
  if (value.kind == JYT_INT) {
    jyt_json_array_append_i64(array, (int64_t)value.as.int_value);
    return;
  }
  if (value.kind == JYT_FLOAT) {
    jyt_json_array_append_f64_finite(array, value.as.float_value);
    return;
  }
  if (value.kind == JYT_BOOL) {
    jyt_json_array_append_bool(array, value.as.bool_value != 0);
    return;
  }
  if (value.kind == JYT_JSON && value.as.json_value != NULL) {
    JytJsonObject *obj = value.as.json_value;
    int is_flat = jyt_json_object_is_flat(obj);
    int is_shaped = !is_flat && jyt_json_object_is_shaped(obj);
    if ((is_flat || is_shaped) && obj->count >= 1u && obj->count <= JYT_RECORD_ARRAY_MAX_FIELDS) {
      JytArrayRepr repr = jyt_json_array_repr(array);
      if (repr == JYT_ARRAY_REPR_RECORD && array->storage.rec_buf &&
          jyt_record_array_obj_compatible(array->storage.rec_buf, obj)) {
        JYT_RC_ASSERT_LIVE("json_array", "jyt_json_array_append_take", array);
        jyt_rc_assert_acyclic(array, value, "jyt_json_array_append_take");
        size_t cap = jyt_json_array_capacity(array);
        if (__builtin_expect(array->count == cap, 0)) {
          jyt_record_array_grow(array, cap ? cap * 2 : 4);
        }
        JytRecordArrayBuf *buf = array->storage.rec_buf;
        unsigned char *slot = jyt_record_array_data(buf) + array->count * (size_t)buf->elem_bytes;
        jyt_record_array_write_from_obj(buf, slot, obj, 1);
        array->count++;
        jyt_alloc_count(JYT_SHARD_ARRAY_APPENDS);
        return;
      }
      if (repr == JYT_ARRAY_REPR_EMPTY) {
        JYT_RC_ASSERT_LIVE("json_array", "jyt_json_array_append_take", array);
        jyt_rc_assert_acyclic(array, value, "jyt_json_array_append_take");
        const JytFlatRecordDesc *desc = NULL;
        const char *const *keys = NULL;
        uint32_t sid = 0u, lid = 0u, eb = 0u, hm = 0u;
        if (is_flat) {
          JytFlatRecordDesc *fdesc = (JytFlatRecordDesc *)(void *)jyt_json_flat_desc(obj);
          jyt_flat_desc_ensure_ids(fdesc);
          desc = fdesc;
          keys = fdesc->keys;
          sid = __atomic_load_n(&fdesc->shape_id, __ATOMIC_RELAXED);
          lid = __atomic_load_n(&fdesc->layout_id, __ATOMIC_RELAXED);
          eb = (uint32_t)(fdesc->total_bytes - JYT_JSON_SHAPED_VALUES_OFFSET);
          hm = (fdesc->flags & 1u) != 0u ? 1u : 0u;
        } else {
          keys = jyt_json_shaped_keys(obj);
          sid = obj->shape_id ? obj->shape_id : jyt_shaped_keys_shape_id(keys, obj->count);
          if (sid) obj->shape_id = sid;
          eb = obj->count * (uint32_t)sizeof(JytValue);
          hm = 1u;
        }
        if (sid != 0u) {
          size_t cap = jyt_json_array_capacity(array);
          jyt_record_array_alloc_buf(array, cap ? cap : 4u, desc, keys, sid, lid, obj->count, eb, hm);
          JytRecordArrayBuf *buf = array->storage.rec_buf;
          jyt_record_array_write_from_obj(buf, jyt_record_array_data(buf), obj, 1);
          array->count = 1;
          jyt_alloc_count(JYT_SHARD_ARRAY_APPENDS);
          return;
        }
      }
    }
  }
  void *field_slots[] = {&value};
  JytFrameCleanup field_frame;
  jyt_frame_cleanup_push(&field_frame, field_slots, "V", 1);
  value = jyt_value_for_storage(value);
  /* I5 (a): see jyt_json_object_set_take */
  JYT_RC_ASSERT_LIVE("json_array", "jyt_json_array_append_take", array);
  jyt_rc_assert_acyclic(array, value, "jyt_json_array_append_take");
  if (jyt_json_array_repr(array) != JYT_ARRAY_REPR_BOXED || !array->storage.items) {
    if (jyt_json_array_repr(array) == JYT_ARRAY_REPR_EMPTY &&
        jyt_json_array_values_inline(array) && array->storage.raw_data && jyt_json_array_capacity(array) > 0) {
      array->capacity = (array->capacity & ~JYT_JSON_ARRAY_REPR_MASK) | jyt_json_array_repr_bits(JYT_ARRAY_REPR_BOXED);
    } else {
      jyt_json_array_ensure_boxed(array);
    }
  }
  if (array->count == jyt_json_array_capacity(array)) {
    size_t capacity = jyt_json_array_capacity(array);
    jyt_json_array_resize_storage(array, capacity ? capacity * 2 : 4, JYT_ARRAY_REPR_BOXED);
  }
  array->storage.items[array->count++] = value;
  value = jyt_nil();
  jyt_alloc_count(JYT_SHARD_ARRAY_APPENDS);
  jyt_frame_cleanup_pop(&field_frame);
}

/* An indexed store consumes the field under the same storage/borrow contract
 * as append. The caller owns the array and has already checked the index. */
JYT_RT_INTERNAL void jyt_json_array_set_take(JytJsonArray *array, size_t index, JytValue value) {
  if (value.kind == JYT_INT) {
    jyt_json_array_set_i64(array, index, (int64_t)value.as.int_value);
    return;
  }
  if (value.kind == JYT_FLOAT) {
    jyt_json_array_set_f64_finite(array, index, value.as.float_value);
    return;
  }
  if (value.kind == JYT_BOOL) {
    jyt_json_array_set_bool(array, index, value.as.bool_value != 0);
    return;
  }
  if (jyt_json_array_repr(array) == JYT_ARRAY_REPR_RECORD &&
      value.kind == JYT_JSON && value.as.json_value != NULL &&
      array->storage.rec_buf &&
      jyt_record_array_obj_compatible(array->storage.rec_buf, value.as.json_value)) {
    JYT_RC_ASSERT_LIVE("json_array", "jyt_json_array_set_take", array);
    jyt_rc_assert_acyclic(array, value, "jyt_json_array_set_take");
    JytRecordArrayBuf *buf = array->storage.rec_buf;
    jyt_record_array_release_slot(buf, index);
    jyt_record_array_write_from_obj(buf, jyt_record_array_data(buf) + index * (size_t)buf->elem_bytes,
                                    value.as.json_value, 1);
    return;
  }
  void *field_slots[] = {&value};
  JytFrameCleanup field_frame;
  jyt_frame_cleanup_push(&field_frame, field_slots, "V", 1);
  value = jyt_value_for_storage(value);
  JYT_RC_ASSERT_LIVE("json_array", "jyt_json_array_set_take", array);
  jyt_rc_assert_acyclic(array, value, "jyt_json_array_set_take");
  jyt_json_array_ensure_boxed(array);
  jyt_value_release(array->storage.items[index]);
  array->storage.items[index] = value;
  value = jyt_nil();
  jyt_frame_cleanup_pop(&field_frame);
}

JYT_RT_INTERNAL void jyt_json_array_release(JytJsonArray *array) {
  if (!array) return;
  /* I5 (a): CHOKEPOINT 6/6 -- death. See jyt_json_object_release */
  JYT_RC_ASSERT_LIVE("json_array", "jyt_json_array_release", array);
  size_t refs = __atomic_load_n(&array->refs, __ATOMIC_ACQUIRE);
  if (refs >= JYT_IMMORTAL_REFS_SZ) return;
  if (refs & JYT_RC_SHARED_ATOMIC_BIT_SZ) {
    size_t prev = __atomic_fetch_sub(&array->refs, 1u, __ATOMIC_ACQ_REL);
    if ((prev & ~JYT_RC_SHARED_ATOMIC_BIT_SZ) > 1u) return;
  } else {
    while (refs > 1u) {
      if (__atomic_compare_exchange_n(&array->refs, &refs, refs - 1u, 1, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return;
    }
  }
  JytArrayRepr rel_repr = jyt_json_array_repr(array);
  if (rel_repr == JYT_ARRAY_REPR_BOXED && array->storage.items) {
    for (size_t i = 0; i < array->count; i++) jyt_value_release(array->storage.items[i]);
  } else if (rel_repr == JYT_ARRAY_REPR_RECORD && array->storage.rec_buf) {
    JytRecordArrayBuf *buf = array->storage.rec_buf;
    if (buf->has_managed) {
      for (size_t i = 0; i < array->count; i++) jyt_record_array_release_slot(buf, i);
    }
  }
  if (!jyt_json_array_values_inline(array) && !jyt_json_array_storage_in_region(array)) free(array->storage.raw_data);
  if (jyt_json_array_in_region(array)) jyt_region_object_died(array);
  else jyt_small_give(array, sizeof(JytJsonArray));
}

JYT_RT_INTERNAL JytJsonArray *jyt_json_array_clone(JytJsonArray *array) {
  /* I5 (a): CHOKEPOINT 5/6 -- copy. See jyt_json_object_clone */
  JYT_RC_ASSERT_LIVE("json_array", "jyt_json_array_clone (source)", array);
  if (!array || !array->count) return jyt_json_array_new();
  JytArrayRepr repr = jyt_json_array_repr(array);
  size_t elem_sz = (repr == JYT_ARRAY_REPR_RECORD && array->storage.rec_buf)
                     ? (size_t)array->storage.rec_buf->elem_bytes
                     : jyt_json_array_elem_size(repr);
  size_t count = array->count;
  if (__builtin_expect(jyt_opt_profile_enabled, 0)) {
    jyt_opt_note_cow_copy(sizeof(JytJsonArray) + count * elem_sz,
                          (uintptr_t)__builtin_return_address(0));
  }
#ifdef JYT_RUNTIME_TEST_HOOKS
  if (jyt_alloc_stats_enabled) {
    jyt_alloc_count(JYT_SHARD_DEEP_COPIES);
    jyt_alloc_shard_bump(jyt_alloc_shard_local(), JYT_SHARD_DEEP_COPY_BYTES, count * elem_sz);
  }
#endif
  if (repr == JYT_ARRAY_REPR_RECORD && array->storage.rec_buf) {
    const JytRecordArrayBuf *src_buf = array->storage.rec_buf;
    JytJsonArray *copy = jyt_json_array_new();
    jyt_record_array_alloc_buf(copy, count, src_buf->desc, src_buf->keys,
                               src_buf->shape_id, src_buf->layout_id,
                               src_buf->field_count, src_buf->elem_bytes,
                               src_buf->has_managed);
    memcpy(jyt_record_array_data(copy->storage.rec_buf),
           jyt_record_array_data(src_buf),
           count * (size_t)src_buf->elem_bytes);
    if (src_buf->has_managed) {
      jyt_record_array_retain_range(copy->storage.rec_buf, 0, count);
    }
    copy->count = count;
    return copy;
  }
  /* Homogeneous I64 / F64 / BOOL arrays clone in one memcpy with zero per-element retain loop. */
  if (repr == JYT_ARRAY_REPR_I64 || repr == JYT_ARRAY_REPR_F64 || repr == JYT_ARRAY_REPR_BOOL) {
    size_t payload_bytes = count * elem_sz;
    if (count <= (JYT_SMALL_MAX_BYTES - sizeof(JytJsonArray)) / elem_sz) {
      size_t total_bytes = sizeof(JytJsonArray) + payload_bytes;
      JytJsonArray *copy = (JytJsonArray *)jyt_region_carve_object(total_bytes);
      size_t region_flag = copy ? JYT_JSON_ARRAY_REGION_FLAG : 0;
      if (!copy) {
        copy = (JytJsonArray *)jyt_small_take(total_bytes);
        jyt_alloc_note_xmalloc(total_bytes);
      }
      copy->refs = 1;
      copy->count = count;
      copy->capacity = count | region_flag | JYT_JSON_ARRAY_INLINE_FLAG | jyt_json_array_repr_bits(repr);
      copy->storage.raw_data = (void *)(copy + 1);
      memcpy(copy->storage.raw_data, array->storage.raw_data, payload_bytes);
      return copy;
    }
    JytJsonArray *copy = jyt_json_array_new();
    jyt_json_array_resize_storage(copy, count, repr);
    memcpy(copy->storage.raw_data, array->storage.raw_data, payload_bytes);
    copy->count = count;
    return copy;
  }
  /* Small boxed arrays fit inline in one small-block allocation. */
  if (count <= (JYT_SMALL_MAX_BYTES - sizeof(JytJsonArray)) / sizeof(JytValue)) {
    size_t total_bytes = sizeof(JytJsonArray) + count * sizeof(JytValue);
    JytJsonArray *copy = (JytJsonArray *)jyt_region_carve_object(total_bytes);
    size_t region_flag = copy ? JYT_JSON_ARRAY_REGION_FLAG : 0;
    if (!copy) {
      copy = (JytJsonArray *)jyt_small_take(total_bytes);
      jyt_alloc_note_xmalloc(total_bytes);
    }
    copy->refs = 1;
    copy->count = 0;
    copy->capacity = count | region_flag | JYT_JSON_ARRAY_INLINE_FLAG | jyt_json_array_repr_bits(JYT_ARRAY_REPR_BOXED);
    copy->storage.items = (JytValue *)(copy + 1);
    for (size_t i = 0; i < count; i++) {
      copy->storage.items[i] = jyt_value_clone(array->storage.items[i]);
      copy->count = i + 1;
    }
    return copy;
  }
  /* The copy's size is known: allocate it once instead of growing 4, 8, 16, ... through realloc. */
  JytJsonArray *copy = jyt_json_array_new();
  jyt_json_array_resize_storage(copy, count, JYT_ARRAY_REPR_BOXED);
  for (size_t i = 0; i < count; i++) jyt_json_array_append_take(copy, jyt_value_clone(array->storage.items[i]));
  return copy;
}

static void jyt_json_array_extend_from(JytJsonArray *array, const JytJsonArray *from) {
  size_t count = from ? from->count : 0;
  if (!count) return;
  JytArrayRepr dst_repr = jyt_json_array_repr(array);
  JytArrayRepr src_repr = jyt_json_array_repr(from);
  if ((dst_repr == JYT_ARRAY_REPR_EMPTY || dst_repr == src_repr) &&
      (src_repr == JYT_ARRAY_REPR_I64 || src_repr == JYT_ARRAY_REPR_F64 || src_repr == JYT_ARRAY_REPR_BOOL)) {
    size_t needed = array->count + count;
    size_t cap = jyt_json_array_capacity(array);
    if (dst_repr == JYT_ARRAY_REPR_EMPTY) {
      if (jyt_json_array_values_inline(array) && array->storage.raw_data && cap >= needed) {
        array->capacity = (array->capacity & ~JYT_JSON_ARRAY_REPR_MASK) | jyt_json_array_repr_bits(src_repr);
      } else {
        size_t next = cap * 2 > needed ? cap * 2 : needed;
        jyt_json_array_resize_storage(array, next, src_repr);
      }
    } else if (!array->storage.raw_data || cap < needed) {
      size_t next = cap * 2 > needed ? cap * 2 : needed;
      jyt_json_array_resize_storage(array, next, src_repr);
    }
    size_t elem_sz = jyt_json_array_elem_size(src_repr);
    const unsigned char *src_bytes = (const unsigned char *)from->storage.raw_data;
    unsigned char *dst_bytes = (unsigned char *)array->storage.raw_data + array->count * elem_sz;
    memmove(dst_bytes, src_bytes, count * elem_sz);
    array->count += count;
    return;
  }
  if (src_repr == JYT_ARRAY_REPR_RECORD && from->storage.rec_buf &&
      (dst_repr == JYT_ARRAY_REPR_EMPTY ||
       (dst_repr == JYT_ARRAY_REPR_RECORD &&
        jyt_record_array_buf_compatible(array->storage.rec_buf, from->storage.rec_buf)))) {
    size_t old_count = array->count;
    size_t needed = old_count + count;
    size_t cap = jyt_json_array_capacity(array);
    const JytRecordArrayBuf *sbuf_init = from->storage.rec_buf;
    if (dst_repr == JYT_ARRAY_REPR_EMPTY) {
      size_t next = cap * 2 > needed ? cap * 2 : needed;
      jyt_record_array_alloc_buf(array, next, sbuf_init->desc, sbuf_init->keys,
                                 sbuf_init->shape_id, sbuf_init->layout_id,
                                 sbuf_init->field_count, sbuf_init->elem_bytes,
                                 sbuf_init->has_managed);
    } else if (cap < needed) {
      size_t next = cap * 2 > needed ? cap * 2 : needed;
      jyt_record_array_grow(array, next);
    }
    const JytRecordArrayBuf *sbuf = from->storage.rec_buf;
    JytRecordArrayBuf *dbuf = array->storage.rec_buf;
    size_t eb = (size_t)dbuf->elem_bytes;
    memmove(jyt_record_array_data(dbuf) + old_count * eb,
            jyt_record_array_data(sbuf),
            count * eb);
    if (dbuf->has_managed) {
      jyt_record_array_retain_range(dbuf, old_count, count);
    }
    array->count = needed;
    return;
  }
  jyt_json_array_ensure_boxed(array);
  size_t needed = array->count + count;
  size_t cap = jyt_json_array_capacity(array);
  if (cap < needed) {
    jyt_json_array_resize_storage(array, cap * 2 > needed ? cap * 2 : needed, JYT_ARRAY_REPR_BOXED);
  }
  for (size_t i = 0; i < count; i++) {
    jyt_json_array_append_take(array, jyt_json_array_clone_elem(from, i));
  }
}

/* THE OWNERSHIP DECISION, COUNTED WHERE IT IS MADE.
 *
 * Reaching an `_owned` shim is NOT storage reuse: `jyt_llvm_json_put_value_owned` COW-handles a shared
 * backing, and `jyt_box_assert_sole` next to it tests box_refs (inert at R2), never the backing `refs`.
 * The reuse-vs-copy answer is decided ONLY at the four sites below, all of them off `jyt_rc_is_unique`.
 * `reuse` is 1 exactly when the mutation writes THROUGH the receiver's existing header, 0 when it must
 * first copy that header. Nothing else bumps these two counters, so `json_write_inplace` cannot be
 * misread as "an owned wrapper was entered" -- it is the wrapper's outcome, one level deeper.
 *
 * Deliberately NOT counted: the arms with NO existing backing to decide about -- `*_for_write`'s
 * fresh empty header, `unshare_*`'s NULL-backing passthrough -- and the immutable exact-node refusal.
 * json_puts / json_put_key_fast keep counting BOTH branches and stay comparable.
 *
 * The two counters exist only in the gates' build (JYT_RUNTIME_TEST_HOOKS). The shipped runtime makes
 * the same decision without recording it; the per-program answer to "which updates are proved in place"
 * comes from MIR's report instead. JYT_RC_COW_FORCE_SHARED=1 must drive json_write_inplace to 0 and
 * JYT_VIOLATE_COW_UNIQUENESS=1 must drive json_write_cow_copy to 0, because both hooks perturb
 * jyt_rc_count_is_unique, the single predicate these counters report. */
JYT_RT_INTERNAL int jyt_rc_write_decision(int reuse) {
#ifdef JYT_RUNTIME_TEST_HOOKS
  jyt_alloc_count(reuse ? JYT_SHARD_JSON_WRITE_INPLACE : JYT_SHARD_JSON_WRITE_COW_COPY);
#endif
  return reuse;
}

/* Only jyt_rc_cow_unshare_* reaches an in-place store: identity when refs==1, else shallow copy. The ABI shim clone MUST STAY -- borrowing it is unsound */
JYT_RT_INTERNAL JytValue jyt_rc_cow_unshare_object(JytValue collection) {
  JytJsonObject *object = collection.as.json_value;
  if (!object || jyt_rc_write_decision(jyt_rc_object_is_unique(object))) return collection;
  JytJsonObject *copy = jyt_json_object_clone(object);  /* shallow under COW */
  jyt_value_release(collection);
  return jyt_json_value_take(copy);
}

JYT_RT_INTERNAL JytValue jyt_rc_cow_unshare_array(JytValue collection) {
  JytJsonArray *array = collection.as.array_value;
  if (!array || jyt_rc_write_decision(jyt_rc_array_is_unique(array))) return collection;
  JytJsonArray *copy = jyt_json_array_clone(array);     /* shallow under COW */
  jyt_value_release(collection);
  return jyt_json_array_value_take(copy);
}

/* Barrier half for possibly-nil receivers: *inplace tells the caller the returned header IS the argument's backing, so it must not be released again */
static JytJsonObject *jyt_json_object_for_write(JytValue collection, int *inplace) {
  *inplace = 0;
  if (collection.kind != JYT_JSON || !collection.as.json_value) return jyt_json_object_new();
  if (jyt_rc_write_decision(jyt_rc_object_is_unique(collection.as.json_value))) {
    *inplace = 1;
    return collection.as.json_value;
  }
  return jyt_json_object_clone(collection.as.json_value);
}

static JytJsonArray *jyt_json_array_for_write(JytValue collection, int *inplace) {
  *inplace = 0;
  if (collection.kind != JYT_ARRAY || !collection.as.array_value) return jyt_json_array_new();
  if (jyt_rc_write_decision(jyt_rc_array_is_unique(collection.as.array_value))) {
    *inplace = 1;
    return collection.as.array_value;
  }
  return jyt_json_array_clone(collection.as.array_value);
}

JytValue jyt_json_array_new_values(size_t count, JytValue values[]) {
  JytJsonArray *array = jyt_json_array_new();
  for (size_t i = 0; i < count; i++) jyt_json_array_append_take(array, values[i]);
  return jyt_json_array_value_take(array);
}

JytValue jyt_json_empty_array(void) {
  return jyt_json_array_value_take(jyt_json_array_new());
}

JytValue jyt_json_empty_object(void) {
  return jyt_json_value_take(jyt_json_object_new());
}


/* A native builder owns its allocation base, including any reserved SDS header.
 * Before finish that header is not a JytStringBacking and cannot be released as
 * a String. Reserve may move the base; finish detaches it by clearing data. */
/* Core formatting & buffer helpers live in jyt_rt_errors.c (rt_core). */

static void jyt_json_append_value_mode(JytBuffer *buffer, JytValue value, int canonical);
static void jyt_json_append_map_key(JytBuffer *buffer, const char *key, size_t length);

static int jyt_json_key_is_plain_ascii(const char *key, size_t len) {
  if (!key) return 0;
  if (len >= 2 && (unsigned char)key[0] == 0xffu) return 0;
  for (size_t i = 0; i < len; i++) {
    unsigned char c = (unsigned char)key[i];
    if (c < 32u || c == '"' || c == '\\') return 0;
  }
  return 1;
}

static void jyt_json_append_record_array_mode(JytBuffer *buffer, const JytJsonArray *array, int canonical) {
  const JytRecordArrayBuf *buf = array->storage.rec_buf;
  uint32_t fc = buf->field_count;
  const char *const *keys = buf->keys;
  uint32_t order[JYT_RECORD_ARRAY_MAX_FIELDS];
  size_t key_lens[JYT_RECORD_ARRAY_MAX_FIELDS];
  for (uint32_t k = 0; k < fc; k++) {
    order[k] = k;
    key_lens[k] = keys[k] ? strlen(keys[k]) : 0u;
  }
  if (canonical && fc > 1u) {
    for (uint32_t i = 1u; i < fc; i++) {
      uint32_t cur = order[i];
      const char *ck = keys[cur] ? keys[cur] : "";
      size_t cl = key_lens[cur];
      uint32_t j = i;
      while (j > 0u) {
        uint32_t prev = order[j - 1u];
        const char *pk = keys[prev] ? keys[prev] : "";
        size_t pl = key_lens[prev];
        size_t shared = pl < cl ? pl : cl;
        int cmp = shared ? memcmp(pk, ck, shared) : 0;
        if (cmp == 0) cmp = (pl > cl) - (pl < cl);
        if (cmp <= 0) break;
        order[j] = prev;
        j--;
      }
      order[j] = cur;
    }
  }
  char pfx_buf[512];
  size_t pfx_off[JYT_RECORD_ARRAY_MAX_FIELDS];
  size_t pfx_len[JYT_RECORD_ARRAY_MAX_FIELDS];
  size_t pfx_used = 0u;
  int use_fast_pfx = 1;
  for (uint32_t m = 0; m < fc; m++) {
    uint32_t k = order[m];
    size_t kl = key_lens[k];
    size_t need = kl + 4u; /* `{"` or `,"` + key + `":` */
    if (!jyt_json_key_is_plain_ascii(keys[k], kl) || pfx_used + need > sizeof(pfx_buf)) {
      use_fast_pfx = 0;
      break;
    }
    pfx_off[m] = pfx_used;
    pfx_len[m] = need;
    pfx_buf[pfx_used++] = (m == 0u) ? '{' : ',';
    pfx_buf[pfx_used++] = '"';
    if (kl) {
      memcpy(pfx_buf + pfx_used, keys[k], kl);
      pfx_used += kl;
    }
    pfx_buf[pfx_used++] = '"';
    pfx_buf[pfx_used++] = ':';
  }
  size_t row_est = (use_fast_pfx ? pfx_used : (size_t)fc * 16u) + (size_t)fc * 10u + 2u;
  if (array->count <= (SIZE_MAX - 16u) / (row_est ? row_est : 1u)) {
    jyt_buffer_reserve(buffer, array->count * row_est + 2u);
  }
  const unsigned char *base = jyt_record_array_data(buf);
  size_t stride = (size_t)buf->elem_bytes;
  const JytFlatRecordDesc *desc = buf->desc;
  int display = jyt_display_rendering_active();
  char num[64];
  for (size_t i = 0; i < array->count; i++) {
    if (i > 0u) jyt_buffer_append_char(buffer, ',');
    if (!use_fast_pfx) jyt_buffer_append_char(buffer, '{');
    const unsigned char *row = base + i * stride;
    for (uint32_t m = 0; m < fc; m++) {
      uint32_t k = order[m];
      if (use_fast_pfx) {
        jyt_buffer_append_slice(buffer, pfx_buf + pfx_off[m], pfx_len[m]);
      } else {
        if (m > 0u) jyt_buffer_append_char(buffer, ',');
        jyt_json_append_map_key(buffer, keys[k] ? keys[k] : "", key_lens[k]);
        jyt_buffer_append_char(buffer, ':');
      }
      if (desc) {
        uint8_t sk = desc->slot_kinds[k];
        size_t foff = (size_t)(desc->offsets[k] - JYT_JSON_SHAPED_VALUES_OFFSET);
        if (sk == JYT_FLAT_SLOT_I64) {
          int64_t iv;
          memcpy(&iv, row + foff, sizeof(iv));
          int len = jyt_i64_to_decimal(num, iv);
          jyt_buffer_append_slice(buffer, num, (size_t)len);
        } else if (sk == JYT_FLAT_SLOT_F64) {
          double fv;
          memcpy(&fv, row + foff, sizeof(fv));
          if (!(display ? jyt_format_double_display(num, sizeof(num), fv)
                        : jyt_format_double_shortest(num, sizeof(num), fv))) {
            jyt_runtime_error("JSON cannot encode a non-finite float");
            jyt_buffer_append_slice(buffer, "null", 4u);
          } else {
            jyt_buffer_append(buffer, num);
          }
        } else if (sk == JYT_FLAT_SLOT_BOOL) {
          if (row[foff] != 0u) jyt_buffer_append_slice(buffer, "true", 4u);
          else jyt_buffer_append_slice(buffer, "false", 5u);
        } else if (sk == JYT_FLAT_SLOT_NIL) {
          jyt_buffer_append_slice(buffer, "null", 4u);
        } else {
          const JytValue *v = (const JytValue *)(const void *)(row + foff);
          if (v->kind == JYT_STRING) {
            jyt_buffer_append_json_string_range(buffer, jyt_string_value_data(v), jyt_string_value_length(v));
          } else if (v->kind == JYT_INT) {
            int len = jyt_i64_to_decimal(num, v->as.int_value);
            jyt_buffer_append_slice(buffer, num, (size_t)len);
          } else if (v->kind == JYT_BOOL) {
            if (v->as.bool_value) jyt_buffer_append_slice(buffer, "true", 4u);
            else jyt_buffer_append_slice(buffer, "false", 5u);
          } else if (v->kind == JYT_NIL) {
            jyt_buffer_append_slice(buffer, "null", 4u);
          } else {
            jyt_json_append_value_mode(buffer, *v, canonical);
          }
        }
      } else {
        const JytValue *v = &((const JytValue *)(const void *)row)[k];
        if (v->kind == JYT_STRING) {
          jyt_buffer_append_json_string_range(buffer, jyt_string_value_data(v), jyt_string_value_length(v));
        } else if (v->kind == JYT_INT) {
          int len = jyt_i64_to_decimal(num, v->as.int_value);
          jyt_buffer_append_slice(buffer, num, (size_t)len);
        } else if (v->kind == JYT_BOOL) {
          if (v->as.bool_value) jyt_buffer_append_slice(buffer, "true", 4u);
          else jyt_buffer_append_slice(buffer, "false", 5u);
        } else if (v->kind == JYT_NIL) {
          jyt_buffer_append_slice(buffer, "null", 4u);
        } else {
          jyt_json_append_value_mode(buffer, *v, canonical);
        }
      }
    }
    jyt_buffer_append_char(buffer, '}');
  }
}

static void jyt_json_append_array_mode(JytBuffer *buffer, JytJsonArray *array, int canonical) {
  jyt_buffer_append_char(buffer, '[');
  if (array && array->count) {
    JytArrayRepr repr = jyt_json_array_repr(array);
    if (repr == JYT_ARRAY_REPR_I64) {
      char num[24];
      const int64_t *vals = array->storage.i64_items;
      for (size_t i = 0; i < array->count; i++) {
        if (i > 0) jyt_buffer_append_char(buffer, ',');
        int len = jyt_i64_to_decimal(num, vals[i]);
        jyt_buffer_append_slice(buffer, num, (size_t)len);
      }
    } else if (repr == JYT_ARRAY_REPR_RECORD && array->storage.rec_buf) {
      jyt_json_append_record_array_mode(buffer, array, canonical);
    } else {
      for (size_t i = 0; i < array->count; i++) {
        if (i > 0) jyt_buffer_append_char(buffer, ',');
        jyt_json_append_value_mode(buffer, jyt_json_array_get_elem(array, i), canonical);
      }
    }
  }
  jyt_buffer_append_char(buffer, ']');
}

int64_t jyt_llvm_json_try_encode_record_array_str(JytValue *root, int64_t canonical, JytStr *out, int64_t consume_root) {
  if (__builtin_expect(!root || root->kind != JYT_ARRAY || !root->as.array_value ||
                       jyt_json_array_repr(root->as.array_value) != JYT_ARRAY_REPR_RECORD ||
                       !root->as.array_value->storage.rec_buf || !out, 1)) {
    return 0;
  }
  JytJsonArray *array = root->as.array_value;
  if (array->count == 0u) {
    *out = jyt_str_from_bytes("[]", 2u);
    if (consume_root) jyt_llvm_release_value_ptr(root);
    return 1;
  }
  JytBuffer buffer;
  jyt_buffer_init_sds(&buffer);
  JytValue *root_slot = consume_root ? root : NULL;
  void *buf_slots[] = {&buffer, &root_slot};
  JytFrameCleanup buf_frame;
  jyt_frame_cleanup_push(&buf_frame, buf_slots, "bv", consume_root ? 2 : 1);
  jyt_buffer_append_char(&buffer, '[');
  jyt_json_append_record_array_mode(&buffer, array, canonical != 0);
  jyt_buffer_append_char(&buffer, ']');
  char *sds = jyt_buffer_finish_sds(&buffer);
  root_slot = NULL;
  jyt_frame_cleanup_pop(&buf_frame);
  if (consume_root) jyt_llvm_release_value_ptr(root);
  *out = jyt_str_adopt_sds(sds);
  return 1;
}

typedef struct JytJsonKeyValueView {
  const char *key;
  size_t key_length;
  JytValue value;
} JytJsonKeyValueView;

static int jyt_json_pair_key_compare(const void *left, const void *right) {
  const JytJsonKeyValueView *a = (const JytJsonKeyValueView *)left;
  const JytJsonKeyValueView *b = (const JytJsonKeyValueView *)right;
  size_t length = a->key_length < b->key_length ? a->key_length : b->key_length;
  int order = length ? memcmp(a->key, b->key, length) : 0;
  return order ? order : (a->key_length > b->key_length) - (a->key_length < b->key_length);
}

/* Map keys are Strings or Ints (docket ruling Q1, Ruby's Hash): {1 => a} and {"1" => b} are different keys. The
 * object stores every key as bytes, so an Int key is stored as the byte 0xFF followed by its decimal digits. 0xFF
 * never occurs in UTF-8, so every UTF-8 String key is stored as itself and every existing lookup by name is
 * unchanged; the rare String key that does begin with 0xFF is stored behind a second 0xFF, which keeps the encoding
 * one-to-one. jyt_map_key_value turns stored bytes back into the key value; a key of any other kind fails fast. */
#define JYT_MAP_INT_KEY_MARK '\xff'

JYT_RT_INTERNAL const char *jyt_type_name_borrowed(const JytValue *value);

/* The language's name for a value's type, as a Hey program writes it. */
static const char *jyt_language_type_name(const JytValue *value) {
  switch (value ? value->kind : JYT_NIL) {
  case JYT_STRING: return "String";
  case JYT_BYTES: return "Bytes";
  case JYT_INT: case JYT_BIGINT: return "Int";
  case JYT_FLOAT: return "Float";
  case JYT_BOOL: return "Bool";
  case JYT_ACTOR: return "Actor";
  case JYT_CALLABLE: return "Callable";
  case JYT_JSON: return "Map";
  case JYT_ARRAY: return "Array";
  case JYT_NIL: return "nil";
  default: return jyt_type_name_borrowed(value);
  }
}

/* The message matches stdlib/JytHir.hey's map_key_kind diagnostic, which HIR states at compile time too. */
static void jyt_map_key_kind_error(const JytValue *key, const char *op) {
  char message[160];
  (void)op;
  snprintf(message, sizeof(message), "a Map key must be a String or an Int, not %s", jyt_language_type_name(key));
  jyt_runtime_error(message);
}

/* The stored bytes for KEY go to data and length; owned is set to a malloc'd buffer the caller frees, or NULL.
 * Returns 0, after a runtime error, for a key that is neither a String nor an Int. */
static int jyt_map_key_bytes(const JytValue *key, const char *op, char **owned, const char **data, size_t *length) {
  *owned = NULL;
  if (key->kind == JYT_STRING) {
    if (jyt_string_value_length(key) == 0 || jyt_string_value_data(key)[0] != JYT_MAP_INT_KEY_MARK) {
      *data = jyt_string_value_data(key) ? jyt_string_value_data(key) : "";
      *length = jyt_string_value_length(key);
      return 1;
    }
    *owned = (char *)jyt_xmalloc(jyt_string_value_length(key) + 2);
    (*owned)[0] = JYT_MAP_INT_KEY_MARK;
    memcpy(*owned + 1, jyt_string_value_data(key), jyt_string_value_length(key));
    (*owned)[jyt_string_value_length(key) + 1] = '\0';
    *data = *owned;
    *length = jyt_string_value_length(key) + 1;
    return 1;
  }
  if (key->kind == JYT_BYTES) {
    const char *bdata = (const char *)jyt_bytes_value_data(key);
    size_t blen = jyt_bytes_value_length(key);
    if (blen == 0 || bdata[0] != JYT_MAP_INT_KEY_MARK) {
      *data = bdata ? bdata : "";
      *length = blen;
      return 1;
    }
    *owned = (char *)jyt_xmalloc(blen + 2);
    (*owned)[0] = JYT_MAP_INT_KEY_MARK;
    memcpy(*owned + 1, bdata, blen);
    (*owned)[blen + 1] = '\0';
    *data = *owned;
    *length = blen + 1;
    return 1;
  }
  if (key->kind == JYT_INT || key->kind == JYT_BIGINT) {
    char *digits = jyt_value_to_owned_cstr(*key);
    size_t n = strlen(digits);
    *owned = (char *)jyt_xmalloc(n + 2);
    (*owned)[0] = JYT_MAP_INT_KEY_MARK;
    memcpy(*owned + 1, digits, n + 1);
    free(digits);
    *data = *owned;
    *length = n + 1;
    return 1;
  }
  jyt_map_key_kind_error(key, op);
  return 0;
}

/* Stored key bytes back to the key: an Int for 0xFF + digits, the String otherwise. */
static JytValue jyt_map_key_value(const char *key, size_t length) {
  if (length >= 2 && key[0] == JYT_MAP_INT_KEY_MARK) {
    if (key[1] == JYT_MAP_INT_KEY_MARK) return jyt_string_from_range(key + 1, length - 1);
    JytValue out;
    if (jyt_bigint_parse_decimal(key + 1, length - 1, &out)) return out;
  }
  return jyt_string_from_range(key, length);
}

/* A stored key in the JSON writer: an Int key displays as its digits and encodes as a JSON string of them (JSON
 * keys are strings, as Ruby's to_json writes them); a String key is written as itself. */
static void jyt_json_append_map_key(JytBuffer *buffer, const char *key, size_t length) {
  if (length >= 2 && key[0] == JYT_MAP_INT_KEY_MARK) {
    if (key[1] == JYT_MAP_INT_KEY_MARK) { jyt_buffer_append_json_string_range(buffer, key + 1, length - 1); return; }
    if (jyt_display_rendering_active()) {
      for (size_t i = 1; i < length; i++) jyt_buffer_append_char(buffer, key[i]);
    } else {
      jyt_buffer_append_json_string_range(buffer, key + 1, length - 1);
    }
    return;
  }
  jyt_buffer_append_json_string_range(buffer, key, length);
}

static void jyt_json_append_object_mode(JytBuffer *buffer, JytJsonObject *object, int canonical) {
  jyt_buffer_append_char(buffer, '{');
  int first = 1;
  if (object && canonical) {
    /* Shallow (key, value) views, sorted; the record itself is not touched. */
    size_t count = object->count;
    JytJsonKeyValueView *pairs = count ? (JytJsonKeyValueView *)jyt_xmalloc(count * sizeof(JytJsonKeyValueView)) : NULL;
    void *pair_slots[] = {&pairs};
    JytFrameCleanup pair_frame;
    jyt_frame_cleanup_push(&pair_frame, pair_slots, "f", 1);
    size_t live = 0;
    JYT_JSON_FOREACH_KV(entry_key, entry_value, object) {
      pairs[live].key = entry_key;
      pairs[live].key_length = jyt_json_key_length_at(object, entry_key__i);
      pairs[live].value = *entry_value;
      live++;
    }
    count = live;
    if (count > 1) qsort(pairs, count, sizeof(JytJsonKeyValueView), jyt_json_pair_key_compare);
    for (size_t i = 0; i < count; i++) {
      JytJsonKeyValueView *pair = &pairs[i];
      if (!first) jyt_buffer_append_char(buffer, ',');
      first = 0;
      jyt_json_append_map_key(buffer, pair->key, pair->key_length);
      jyt_buffer_append_char(buffer, ':');
      jyt_json_append_value_mode(buffer, pair->value, canonical);
    }
    free(pairs); pairs = NULL;
    jyt_frame_cleanup_pop(&pair_frame);
  } else if (object) {
    JYT_JSON_FOREACH_KV(entry_key, entry_value, object) {
      if (!first) jyt_buffer_append_char(buffer, ',');
      first = 0;
      jyt_json_append_map_key(buffer, entry_key, jyt_json_key_length_at(object, entry_key__i));
      jyt_buffer_append_char(buffer, ':');
      jyt_json_append_value_mode(buffer, *entry_value, canonical);
    }
  }
  jyt_buffer_append_char(buffer, '}');
}

static void jyt_json_append_value_mode(JytBuffer *buffer, JytValue value, int canonical) {
  char number[64];
  switch (value.kind) {
  case JYT_SECRET:
    if (jyt_display_rendering_active()) jyt_buffer_append(buffer, "[secret]");
    else jyt_runtime_error("Json.encode refuses a Secret; reveal it explicitly if it must be encoded");
    break;
  case JYT_TENSOR:
    if (jyt_rt_tensor_ops && jyt_rt_tensor_ops->append_json) {
      jyt_rt_tensor_ops->append_json(buffer, value.as.tensor_value, canonical);
    } else {
      jyt_buffer_append(buffer, "null");
    }
    break;
  case JYT_STRING:
    jyt_buffer_append_json_string_range(buffer, jyt_string_value_data(&value), jyt_string_value_length(&value));
    break;
  case JYT_BYTES: {
    char *hex = jyt_bytes_to_hex(jyt_bytes_value_data(&value), jyt_bytes_value_length(&value));
    jyt_buffer_append(buffer, "{\"$bytes\":");
    jyt_buffer_append_json_string(buffer, hex);
    jyt_buffer_append_char(buffer, '}');
    free(hex);
    break;
  }
  case JYT_INT:
    jyt_i64_to_decimal(number, value.as.int_value);
    jyt_buffer_append(buffer, number);
    break;
  case JYT_BIGINT: {
    char *digits = (jyt_rt_bigint_ops && jyt_rt_bigint_ops->to_decimal) ? jyt_rt_bigint_ops->to_decimal(value.as.bigint_value) : jyt_strdup("0");
    jyt_buffer_append(buffer, digits);
    free(digits);
    break;
  }
  case JYT_FLOAT:
    if (!(jyt_display_rendering_active() ? jyt_format_double_display(number, sizeof(number), value.as.float_value) : jyt_format_double_shortest(number, sizeof(number), value.as.float_value))) {
      jyt_runtime_error("JSON cannot encode a non-finite float");
      jyt_buffer_append(buffer, "null");
    } else {
      jyt_buffer_append(buffer, number);
    }
    break;
  case JYT_BOOL:
    jyt_buffer_append(buffer, value.as.bool_value ? "true" : "false");
    break;
  case JYT_JSON:
    jyt_json_append_object_mode(buffer, value.as.json_value, canonical);
    break;
  case JYT_ARRAY:
    jyt_json_append_array_mode(buffer, value.as.array_value, canonical);
    break;
  case JYT_NIL:
    jyt_buffer_append(buffer, "null");
    break;
  case JYT_IO_HANDLE:
  case JYT_NATIVE_HANDLE:
  case JYT_ACTOR:
  case JYT_ACTOR_DEFINITION:
  case JYT_STOP:
    /* A runtime resource is not data: displayed it shows its own text, encoded it is refused, never a silent null. */
    if (jyt_display_rendering_active()) {
      char *text = jyt_value_to_owned_cstr(value);
      jyt_buffer_append(buffer, text);
      free(text);
    } else {
      char message[128];
      snprintf(message, sizeof(message), "Json.encode refuses %s; it is a runtime resource, not data", jyt_type_name_borrowed(&value));
      jyt_runtime_error(message);
      jyt_buffer_append(buffer, "null");
    }
    break;
  case JYT_CALLABLE:
    /* Never encode a function to JSON -- a document that can name a callable is a deserialization gadget (DECISIONS-authority-extract-2026-08-11.txt:148-153) */
    jyt_runtime_error("JSON cannot encode a function");
    jyt_buffer_append(buffer, "null");
    break;
  }
}

static char *jyt_json_owned_text_mode(JytValue value, int canonical) {
  JytBuffer buffer;
  jyt_buffer_init(&buffer);
  void *buffer_slots[] = {&buffer.data};
  JytFrameCleanup buffer_frame;
  jyt_frame_cleanup_push(&buffer_frame, buffer_slots, "f", 1);
  jyt_json_append_value_mode(&buffer, value, canonical);
  jyt_frame_cleanup_pop(&buffer_frame);
  return buffer.data;
}

static char *jyt_json_owned_text(JytValue value) {
  return jyt_json_owned_text_mode(value, 0);
}


JYT_RT_INTERNAL const char *jyt_shape_kind_name(JytValue value) {
  switch (value.kind) {
  case JYT_JSON: return "map";
  case JYT_ARRAY: return "array";
  case JYT_STRING: return "string";
  case JYT_BYTES: return "bytes";
  case JYT_INT: return "int";
  case JYT_BIGINT: return "int";
  case JYT_SECRET: return "secret";
  case JYT_TENSOR: return "tensor";
  case JYT_NATIVE_HANDLE: return "native_handle";
  case JYT_FLOAT: return "float";
  case JYT_BOOL: return "bool";
  case JYT_ACTOR: return "actor";
  case JYT_CALLABLE: return "callable";
  case JYT_ACTOR_DEFINITION: return "actor_definition";
  case JYT_STOP: return "stop";
  case JYT_NIL:
  default: return "nil";
  }
}

static unsigned long jyt_shape_id_for_value(JytValue value, const char **name_out) {
  if (value.kind == JYT_JSON && value.as.json_value) {
    JytJsonObject *obj = value.as.json_value;
    uint32_t sid = obj->shape_id;
    if (!sid) {
      uint32_t refs = __atomic_load_n(&obj->refs, __ATOMIC_ACQUIRE);
      if (refs < JYT_IMMORTAL_REFS32 && !(refs & JYT_RC_SHARED_ATOMIC_BIT32)) {
        jyt_json_object_refresh_shape(obj);
        sid = obj->shape_id;
      } else {
        char *name = jyt_json_object_shape_name(obj);
        sid = (uint32_t)jyt_shape_intern(name);
        free(name);
      }
    }
    if (name_out) {
      const char *registered = jyt_shape_registry_name(sid);
      *name_out = registered ? registered : "{}";
    }
    return sid;
  }
  if (value.kind == JYT_ARRAY) {
    if (name_out) *name_out = "[]";
    return jyt_shape_intern("[]");
  }
  const char *kind = jyt_shape_kind_name(value);
  if (name_out) *name_out = kind;
  return jyt_shape_intern(kind);
}

JytValue jyt_shape_id_value(JytValue value) {
  jyt_alloc_stats_add(&jyt_alloc_stats.shape_queries, 1);
  unsigned long id = jyt_shape_id_for_value(value, NULL);
  jyt_value_release(value);
  return jyt_int((long)id);
}

JytValue jyt_shape_value(JytValue value) {
  jyt_alloc_stats_add(&jyt_alloc_stats.shape_queries, 1);
  const char *shape_name = NULL;
  unsigned long id = jyt_shape_id_for_value(value, &shape_name);
  JytJsonObject *object = jyt_json_object_new();
  jyt_json_object_set_take(object, "id", jyt_int((long)id));
  jyt_json_object_set_take(object, "kind", jyt_string(jyt_shape_kind_name(value)));
  jyt_json_object_set_take(object, "name", jyt_string(shape_name ? shape_name : ""));
  if (value.kind == JYT_JSON && value.as.json_value) {
    JytJsonArray *keys = jyt_json_array_new();
    long arity = 0;
    JYT_JSON_FOREACH_KV(entry_key, entry_value, value.as.json_value) {
      jyt_json_array_append_take(keys, jyt_map_key_value(entry_key, jyt_json_key_length_at(value.as.json_value, entry_key__i)));
      arity++;
    }
    jyt_json_object_set_take(object, "keys", jyt_json_array_value_take(keys));
    jyt_json_object_set_take(object, "arity", jyt_int(arity));
  } else if (value.kind == JYT_ARRAY && value.as.array_value) {
    jyt_json_object_set_take(object, "keys", jyt_json_empty_array());
    jyt_json_object_set_take(object, "arity", jyt_int((long)value.as.array_value->count));
  } else {
    jyt_json_object_set_take(object, "keys", jyt_json_empty_array());
    jyt_json_object_set_take(object, "arity", jyt_int(0));
  }
  jyt_value_release(value);
  return jyt_json_value_take(object);
}

int jyt_value_is_stop(JytValue value) {
  return value.kind == JYT_STOP && value.as.int_value != JYT_STOP_CHILD_DOWN && value.as.int_value != JYT_STOP_ACTOR_INIT;
}

JYT_RT_INTERNAL int jyt_value_is_child_down(JytValue value) {
  return value.kind == JYT_STOP && value.as.int_value == JYT_STOP_CHILD_DOWN;
}

/* jyt_value_to_owned_cstr lives in jyt_rt_errors.c (rt_core). */

/* A Range owns exact language Int endpoints. Borrowed views never narrow them
 * to a machine counter or manufacture ownership credits. */
static int jyt_range_values(const JytValue *value, const JytValue **start_out, const JytValue **stop_out) {
  if (!value || value->kind != JYT_JSON || !value->as.json_value) return 0;
  JytValue *kind = jyt_json_find_value(value->as.json_value, "kind");
  JytValue *start = jyt_json_find_value(value->as.json_value, "start");
  JytValue *stop = jyt_json_find_value(value->as.json_value, "stop");
  if (!kind || kind->kind != JYT_STRING || jyt_string_value_compare_cstr(kind, "range") != 0) return 0;
  if (!start || !jyt_value_is_int(*start) || !stop || !jyt_value_is_int(*stop)) return 0;
  if (start_out) *start_out = start;
  if (stop_out) *stop_out = stop;
  return 1;
}

static int jyt_range_is_exclusive(const JytValue *value) {
  if (!value || value->kind != JYT_JSON || !value->as.json_value) return 1;
  JytValue *excl = jyt_json_find_value(value->as.json_value, "exclusive");
  if (!excl) return 1;
  return excl->kind == JYT_BOOL ? excl->as.bool_value != 0 : 1;
}

static JytValue jyt_range_stop_excl_cloned(const JytValue *range_val, const JytValue *stop) {
  if (jyt_range_is_exclusive(range_val)) return jyt_value_clone(*stop);
  return jyt_int_add_any(jyt_value_clone(*stop), jyt_int(1));
}

/* Legacy machine-counter consumers must refuse an unrepresentable range;
 * canonical length, indexing and iteration use the exact endpoint view. */
static int jyt_range_bounds(const JytValue *value, long *start_out, long *stop_out) {
  const JytValue *start, *stop;
  if (!jyt_range_values(value, &start, &stop)) return 0;
  int excl = jyt_range_is_exclusive(value);
  if (start->kind != JYT_INT || stop->kind != JYT_INT || (!excl && stop->as.int_value == LONG_MAX)) {
    jyt_runtime_error("range exceeds machine-counter ABI");
    return 0;
  }
  long eff_stop = excl ? stop->as.int_value : stop->as.int_value + 1;
  if (start->as.int_value < 0 && eff_stop > LONG_MAX + start->as.int_value) {
    jyt_runtime_error("range exceeds machine-counter ABI");
    return 0;
  }
  if (start_out) *start_out = start->as.int_value;
  if (stop_out) *stop_out = eff_stop;
  return 1;
}

static JytValue jyt_range_length_borrowed(const JytValue *range_val, const JytValue *start, const JytValue *stop) {
  JytValue eff_stop = jyt_range_stop_excl_cloned(range_val, stop);
  if (jyt_int_compare_any(eff_stop, *start) <= 0) {
    jyt_value_release(eff_stop);
    return jyt_int(0);
  }
  return jyt_int_sub_any(eff_stop, jyt_value_clone(*start));
}

static JytValue jyt_range_index_borrowed(const JytValue *range_val, const JytValue *start, const JytValue *stop, const JytValue *index) {
  if (!jyt_value_is_int(*index)) return jyt_nil();
  JytValue eff_stop = jyt_range_stop_excl_cloned(range_val, stop);
  if (jyt_int_compare_any(*index, jyt_int(0)) < 0) {
    JytValue len = jyt_int_compare_any(eff_stop, *start) <= 0 ? jyt_int(0) : jyt_int_sub_any(jyt_value_clone(eff_stop), jyt_value_clone(*start));
    JytValue norm = jyt_int_add_any(len, jyt_value_clone(*index));
    if (jyt_int_compare_any(norm, jyt_int(0)) < 0) {
      jyt_value_release(norm);
      jyt_value_release(eff_stop);
      return jyt_nil();
    }
    JytValue candidate = jyt_int_add_any(jyt_value_clone(*start), norm);
    int ok = jyt_int_compare_any(candidate, eff_stop) < 0;
    jyt_value_release(eff_stop);
    if (ok) return candidate;
    jyt_value_release(candidate);
    return jyt_nil();
  }
  JytValue candidate = jyt_int_add_any(jyt_value_clone(*start), jyt_value_clone(*index));
  int ok = jyt_int_compare_any(candidate, eff_stop) < 0;
  jyt_value_release(eff_stop);
  if (ok) return candidate;
  jyt_value_release(candidate);
  return jyt_nil();
}

static JytValue jyt_range_make(JytValue start_value, JytValue stop_value, int exclusive) {
  void *slots[] = {&start_value, &stop_value};
  JytFrameCleanup frame;
  jyt_frame_cleanup_push(&frame, slots, "VV", 2);
  if (!jyt_value_is_int(start_value) || !jyt_value_is_int(stop_value)) {
    jyt_runtime_error(exclusive ? "half-open ranges require integer bounds" : "closed ranges require integer bounds");
    jyt_value_release(start_value); start_value = jyt_nil();
    jyt_value_release(stop_value); stop_value = jyt_nil();
    jyt_frame_cleanup_pop(&frame);
    return jyt_nil();
  }
  JytJsonObject *range = jyt_json_object_new();
  jyt_json_object_set_take(range, "kind", jyt_string("range"));
  jyt_json_object_set_take(range, "start", start_value); start_value = jyt_nil();
  jyt_json_object_set_take(range, "stop", stop_value); stop_value = jyt_nil();
  jyt_json_object_set_take(range, "step", jyt_int(1));
  jyt_json_object_set_take(range, "exclusive", jyt_bool(exclusive ? 1 : 0));
  jyt_frame_cleanup_pop(&frame);
  return jyt_json_value_take(range);
}

JytValue jyt_range_until(JytValue start_value, JytValue stop_value) {
  return jyt_range_make(start_value, stop_value, 1);
}

JytValue jyt_range_closed(JytValue start_value, JytValue stop_value) {
  return jyt_range_make(start_value, stop_value, 0);
}

/* `xs[i]`: a List or Bytes read at an Int position fails fast with kind index when the position is outside the
 * value (docket C4); every other read is get's. `get(xs, i)` (jyt_json_get) is the one read that answers nil.
 * Answers 1 when the read may go ahead; otherwise the unit has failed with kind index. */
/* The one message and failure of a subscript read outside a List or Bytes (interpreter and native alike). */
static void jyt_index_outside_fail(long index, size_t count, const char *what) {
  char message[128];
  snprintf(message, sizeof(message), "index %ld is %s a %s of %zu", index, index < 0 ? "before the start of" : "past the end of",
           what, count);
  jyt_runtime_fail(JYT_FAILURE_INDEX, message);
}

static int jyt_index_position_in_range(const JytValue *collection, long index) {
  long rs = 0, re = 0;
  if (collection && jyt_range_bounds(collection, &rs, &re)) {
    long length = re > rs ? re - rs : 0;
    long norm = index < 0 ? length + index : index;
    if (norm >= 0 && norm < length) return 1;
    jyt_index_outside_fail(index, (size_t)length, "Range");
    return 0;
  }
  if (!collection || (collection->kind != JYT_ARRAY && collection->kind != JYT_BYTES)) return 1;
  size_t count = collection->kind == JYT_ARRAY ? (collection->as.array_value ? collection->as.array_value->count : 0)
                                               : jyt_bytes_value_length(collection);
  if (index >= 0 && (size_t)index < count) return 1;
  jyt_index_outside_fail(index, count, collection->kind == JYT_ARRAY ? "List" : "Bytes");
  return 0;
}

/* A put (`put(xs, i, v)` or `set xs[i] = v`) outside a List: the one failure and message of the interpreter and the boxed List. */
static void jyt_llvm_list_put_outside(void) {
  jyt_runtime_fail(JYT_FAILURE_INDEX, "put array index out of bounds");
}

/* Full semantic Int positions are checked before any narrowing. Map keys are
 * not positions and retain the counted String/BigInt key contract. */
static int jyt_index_value_in_range(const JytValue *collection, const JytValue *key) {
  if (!collection || !key || (collection->kind != JYT_ARRAY && collection->kind != JYT_BYTES) || !jyt_value_is_int(*key)) return 1;
  size_t count = collection->kind == JYT_ARRAY ? (collection->as.array_value ? collection->as.array_value->count : 0) : jyt_bytes_value_length(collection);
  size_t position;
  if (jyt_int_index_size_borrowed(key, &position) && position < count) return 1;
  if (key->kind == JYT_INT) {
    jyt_index_outside_fail(key->as.int_value, count, collection->kind == JYT_ARRAY ? "List" : "Bytes");
    return 0;
  }
  char *digits = NULL;
  JytBuffer message;
  jyt_buffer_init(&message);
  void *slots[] = {&digits, &message.data};
  JytFrameCleanup frame;
  jyt_frame_cleanup_push(&frame, slots, "ff", 2);
  digits = jyt_value_to_owned_cstr(*key);
  jyt_buffer_append(&message, "index ");
  jyt_buffer_append(&message, digits);
  jyt_buffer_append(&message, digits[0] == '-' ? " is before the start of a " : " is past the end of a ");
  jyt_buffer_append(&message, collection->kind == JYT_ARRAY ? "List of " : "Bytes of ");
  char length[32];
  snprintf(length, sizeof(length), "%zu", count);
  jyt_buffer_append(&message, length);
  jyt_runtime_fail_range(JYT_FAILURE_INDEX, message.data, message.length);
  free(digits); free(message.data);
  jyt_frame_cleanup_pop(&frame);
  return 0;
}

JytValue jyt_json_get_key(JytValue collection, const char *key) {
  jyt_alloc_count(JYT_SHARD_JSON_GET_KEY_FAST);
  if (collection.kind != JYT_JSON) {
    /* Print the offending VALUE, not just its kind: it is often the only thing naming the producer. */
    char message[224];
    char detail[48];
    detail[0] = '\0';
    if (collection.kind == JYT_INT) snprintf(detail, sizeof(detail), " (value %lld)", (long long)collection.as.int_value);
    else if (collection.kind == JYT_BOOL) snprintf(detail, sizeof(detail), " (value %s)", collection.as.int_value ? "true" : "false");
    snprintf(message, sizeof(message), "get string-key fast path expects a JSON object; got %s%s for key %s", jyt_shape_kind_name(collection), detail, key ? key : "");
    jyt_runtime_error(message);
    jyt_value_release(collection);
    return jyt_nil();
  }
  JytValue *found = jyt_json_find_value(collection.as.json_value, key ? key : "");
  JytValue result = found ? jyt_value_clone(*found) : jyt_nil();
  jyt_value_release(collection);
  return result;
}

JYT_RT_INTERNAL const char *jyt_type_name_borrowed(const JytValue *value);

JytValue jyt_json_put(JytValue collection, JytValue key, JytValue value) {
  jyt_alloc_count(JYT_SHARD_JSON_PUTS);
  char *owned_key = NULL;
  void *owned_slots[] = {&collection, &key, &value, &owned_key};
  JytFrameCleanup owned_frame;
  jyt_frame_cleanup_push(&owned_frame, owned_slots, "VVVf", 4);
  JytValue result = jyt_nil();
  if (collection.kind == JYT_JSON || collection.kind == JYT_NIL) {
    int inplace = 0;
    JytJsonObject *copy = jyt_json_object_for_write(collection, &inplace);
    /* Move the COW result into the guarded credit before key/storage can fail. */
    if (!inplace) jyt_value_release(collection);
    collection = jyt_json_value_take(copy);
    const char *key_bytes = NULL;
    size_t key_length = 0;
    if (!jyt_map_key_bytes(&key, "put", &owned_key, &key_bytes, &key_length)) goto done;
    JytValue field = value;
    value = jyt_nil(); /* set_take consumes the field even when it rejects it. */
    jyt_json_object_set_take_range(copy, key_bytes, key_length, field);
    result = collection;
    collection = jyt_nil();
    goto done;
  }
  if (collection.kind == JYT_ARRAY) {
    if (!jyt_value_is_int(key)) {
      jyt_runtime_error("put array index must be an integer");
      goto done;
    }
    JytJsonArray *source = collection.as.array_value;
    size_t index;
    if (!source || !jyt_int_index_size_borrowed(&key, &index) || index >= source->count) {
      jyt_llvm_list_put_outside();
      goto done;
    }
    int inplace = 0;
    JytJsonArray *copy = jyt_json_array_for_write(collection, &inplace);
    if (!inplace) jyt_value_release(collection);
    collection = jyt_json_array_value_take(copy);
    JytValue field = value;
    value = jyt_nil();
    jyt_json_array_set_take(copy, (size_t)index, field);
    result = collection;
    collection = jyt_nil();
    goto done;
  }
  jyt_runtime_error("put expects a JSON object, array, or nil");
done:
  jyt_value_release(collection);
  jyt_value_release(key);
  jyt_value_release(value);
  free(owned_key);
  jyt_frame_cleanup_pop(&owned_frame);
  return result;
}

JytValue jyt_json_put_key(JytValue collection, const char *key, JytValue value) {
  jyt_alloc_count(JYT_SHARD_JSON_PUT_KEY_FAST);
  if (collection.kind == JYT_JSON || collection.kind == JYT_NIL) {
    int inplace = 0;  /* I5 (b): see jyt_json_put's object arm */
    JytJsonObject *copy = jyt_json_object_for_write(collection, &inplace);
    jyt_json_object_set_take(copy, key ? key : "", value);
    if (!inplace) jyt_value_release(collection);
    return jyt_json_value_take(copy);
  }
  jyt_runtime_error("put string-key fast path expects a JSON object or nil");
  jyt_value_release(collection);
  jyt_value_release(value);
  return jyt_nil();
}

JytValue jyt_json_push(JytValue collection, JytValue value) {
  /* These are the two incoming credits, including a cloned field rejected by
   * storage. Publish a COW replacement to this same owner slot before storage
   * can unwind. append_take consumes the field on success and rejection. */
  void *owned_slots[] = {&collection, &value};
  JytFrameCleanup owned_frame;
  jyt_frame_cleanup_push(&owned_frame, owned_slots, "VV", 2);
  if (collection.kind != JYT_ARRAY) {
    jyt_runtime_error("push expects a JSON array");
    jyt_value_release(collection);
    jyt_value_release(value);
    collection = jyt_nil();
    value = jyt_nil();
    jyt_frame_cleanup_pop(&owned_frame);
    return jyt_nil();
  }
  /* In-place append keeps push O(1) amortized (spec 635 pins the semantics); under copy-on-write the argument can alias, so jyt_rc_cow_unshare_array is load-bearing. */
  if (!collection.as.array_value) collection.as.array_value = jyt_json_array_new();
  collection = jyt_rc_cow_unshare_array(collection);
  JytValue field = value;
  value = jyt_nil();
  jyt_json_array_append_take(collection.as.array_value, field);
  JytValue result = collection;
  collection = jyt_nil();
  jyt_frame_cleanup_pop(&owned_frame);
  return result;
}

#ifdef JYT_RUNTIME_TEST_HOOKS
/* Mutates the existing backing in place and returns the same JytValue with no release, so the guard measures semantics, not a use-after-free. */
JYT_RT_INTERNAL JytValue jyt_value_semantics_violation_perturb(JytValue value) {
  /* Idempotent on purpose: one marker applied once keeps every forced-violation transcript deterministic. */
  switch (value.kind) {
  case JYT_JSON:
    if (!value.as.json_value) value.as.json_value = jyt_json_object_new();
    if (!jyt_json_find_value(value.as.json_value, "__violated__"))
      jyt_json_object_set_take(value.as.json_value, "__violated__", jyt_int(1));
    return value;
  case JYT_ARRAY: {
    if (!value.as.array_value) value.as.array_value = jyt_json_array_new();
    JytJsonArray *array = value.as.array_value;
    JytValue last = array->count ? jyt_json_array_get_elem(array, array->count - 1) : jyt_nil();
    if (!(last.kind == JYT_STRING &&
          jyt_string_value_compare_cstr(&last, "__violated__") == 0))
      jyt_json_array_append_take(array, jyt_string("__violated__"));
    return value;
  }
  default: {
    static int reported = 0;
    if (!reported) {
      reported = 1;
      fprintf(stderr, "hey: JYT_VIOLATE_VALUE_SEMANTICS cannot perturb kind %d in place; "
                      "that site injected NOTHING (this is a gap in the falsification "
                      "hook, not a green guard)\n", (int)value.kind);
    }
    return value;
  }
  }
}
#endif

JYT_RT_INTERNAL JytValue jyt_big_make(const uint64_t *d, size_t n, int neg);

static JytValue jyt_json_len_value_borrowed(const JytValue *value) {
  uint64_t result = 0;
  const JytValue *range_start, *range_stop;
  JytValue view = *value;
  if (jyt_range_values(&view, &range_start, &range_stop)) {
    return jyt_range_length_borrowed(&view, range_start, range_stop);
  } else if (view.kind == JYT_JSON) {
    result = jyt_json_object_count(view.as.json_value);
  } else if (view.kind == JYT_ARRAY) {
    result = view.as.array_value ? view.as.array_value->count : 0;
  } else if (view.kind == JYT_STRING) {
    result = jyt_string_length(&view);
  } else if (view.kind == JYT_BYTES) {
    result = jyt_bytes_value_length(&view);
  } else {
    jyt_runtime_error("len expects a JSON object, JSON array, string, or bytes");
  }
  return jyt_big_make(&result, 1, 0);
}

JytValue jyt_json_len(JytValue value) {
  void *slots[] = {&value};
  JytFrameCleanup frame;
  jyt_frame_cleanup_push(&frame, slots, "V", 1);
  JytValue result = jyt_json_len_value_borrowed(&value);
  jyt_value_release(value); value = jyt_nil();
  jyt_frame_cleanup_pop(&frame);
  return result;
}

JytValue jyt_json_delete(JytValue collection, JytValue key) {
  if (collection.kind == JYT_JSON) {
    char *owned_key = NULL;
    const char *key_bytes = NULL;
    size_t key_length = 0;
    if (!jyt_map_key_bytes(&key, "delete", &owned_key, &key_bytes, &key_length)) {
      jyt_value_release(collection); jyt_value_release(key); return jyt_nil();
    }
    /* Preserve typed/counted key validation before taking the ordinary-map no-op. */
    if (!jyt_json_find_value_range(collection.as.json_value, key_bytes, key_length)) {
      free(owned_key);
      jyt_value_release(key);
      return collection;
    }
    JytJsonObject *copy = jyt_json_object_new();
    /* Size the entry array once from the known result size instead of reallocating up the doubling ladder. */
    jyt_json_object_reserve_exact(copy, jyt_json_object_count(collection.as.json_value));
    JYT_JSON_FOREACH_KV(entry_key, entry_value, collection.as.json_value) {
      if (!jyt_json_key_equal_range(entry_key, jyt_json_key_length_at(collection.as.json_value, entry_key__i), key_bytes, key_length))
        jyt_json_object_copy_entry(copy, collection.as.json_value, entry_key__i);
    }
    copy->shape_id = 0;
    free(owned_key);
    jyt_value_release(collection); jyt_value_release(key);
    return jyt_json_value_take(copy);
  }
  if (collection.kind == JYT_ARRAY) {
    if (key.kind != JYT_INT) {
      jyt_runtime_error("delete array index must be an integer");
      jyt_value_release(collection); jyt_value_release(key); return jyt_nil();
    }
    JytJsonArray *copy = jyt_json_array_new();
    long index = key.as.int_value;
    JytJsonArray *array = collection.as.array_value;
    for (size_t i = 0; array && i < array->count; i++) if ((long)i != index) jyt_json_array_append_take(copy, jyt_json_array_clone_elem(array, i));
    jyt_value_release(collection); jyt_value_release(key);
    return jyt_json_array_value_take(copy);
  }
  jyt_runtime_error("delete expects a JSON object or array");
  jyt_value_release(collection); jyt_value_release(key);
  return jyt_nil();
}

JytValue jyt_json_keys(JytValue value) {
  JytJsonArray *array = jyt_json_array_new();
  JytValue result_owner = jyt_json_array_value_take(array);
  void *owned_slots[] = {&value, &result_owner};
  JytFrameCleanup owned_frame;
  jyt_frame_cleanup_push(&owned_frame, owned_slots, "VV", 2);
  if (value.kind == JYT_JSON) {
    JYT_JSON_FOREACH_KV(entry_key, entry_value, value.as.json_value) jyt_json_array_append_take(array, jyt_map_key_value(entry_key, jyt_json_key_length_at(value.as.json_value, entry_key__i)));
  } else if (value.kind == JYT_ARRAY) {
    for (size_t i = 0; value.as.array_value && i < value.as.array_value->count; i++) jyt_json_array_append_take(array, jyt_int((long)i));
  } else {
    jyt_runtime_error("keys expects a JSON object or array");
  }
  jyt_value_release(value); value = jyt_nil();
  jyt_frame_cleanup_pop(&owned_frame);
  return result_owner;
}

JytValue jyt_json_values(JytValue value) {
  JytJsonArray *array = jyt_json_array_new();
  JytValue result_owner = jyt_json_array_value_take(array);
  void *owned_slots[] = {&value, &result_owner};
  JytFrameCleanup owned_frame;
  jyt_frame_cleanup_push(&owned_frame, owned_slots, "VV", 2);
  if (value.kind == JYT_JSON) {
    JYT_JSON_FOREACH_KV(entry_key, entry_value, value.as.json_value) jyt_json_array_append_take(array, jyt_value_clone(*entry_value));
  } else if (value.kind == JYT_ARRAY) {
    if (value.as.array_value) jyt_json_array_extend_from(array, value.as.array_value);
  } else {
    jyt_runtime_error("values expects a JSON object or array");
  }
  jyt_value_release(value); value = jyt_nil();
  jyt_frame_cleanup_pop(&owned_frame);
  return result_owner;
}

JytValue jyt_json_entries(JytValue value) {
  JytJsonArray *array = jyt_json_array_new();
  JytValue result_owner = jyt_json_array_value_take(array), entry_owner = jyt_nil();
  void *owned_slots[] = {&value, &result_owner, &entry_owner};
  JytFrameCleanup owned_frame;
  jyt_frame_cleanup_push(&owned_frame, owned_slots, "VVV", 3);
  if (value.kind == JYT_JSON) {
    JYT_JSON_FOREACH_KV(entry_key, entry_value, value.as.json_value) {
      JytJsonArray *entry = jyt_json_array_new(); entry_owner = jyt_json_array_value_take(entry);
      jyt_json_array_append_take(entry, jyt_map_key_value(entry_key, jyt_json_key_length_at(value.as.json_value, entry_key__i)));
      jyt_json_array_append_take(entry, jyt_value_clone(*entry_value));
      JytValue moved_entry = entry_owner; entry_owner = jyt_nil();
      jyt_json_array_append_take(array, moved_entry);
    }
  } else if (value.kind == JYT_ARRAY) {
    for (size_t i = 0; value.as.array_value && i < value.as.array_value->count; i++) {
      JytJsonArray *entry = jyt_json_array_new(); entry_owner = jyt_json_array_value_take(entry);
      jyt_json_array_append_take(entry, jyt_int((long)i));
      jyt_json_array_append_take(entry, jyt_json_array_clone_elem(value.as.array_value, i));
      JytValue moved_entry = entry_owner; entry_owner = jyt_nil();
      jyt_json_array_append_take(array, moved_entry);
    }
  } else {
    jyt_runtime_error("entries expects a map/object or array");
  }
  jyt_value_release(value); value = jyt_nil();
  jyt_frame_cleanup_pop(&owned_frame);
  return result_owner;
}

JYT_RT_INTERNAL const char *jyt_type_name_borrowed(const JytValue *value);

JytValue jyt_type(JytValue value) {
  /* ONE mapping shared with the borrowed read path, so the consuming and borrowing spellings of `type` cannot drift. */
  const char *name = jyt_type_name_borrowed(&value);
  jyt_value_release(value);
  return jyt_string(name);
}

JytValue jyt_json_stringify(JytValue value) {
  char *text = NULL;
  void *owned_slots[] = {&value, &text};
  JytFrameCleanup owned_frame;
  jyt_frame_cleanup_push(&owned_frame, owned_slots, "Vf", 2);
  text = jyt_json_owned_text(value);
  jyt_value_release(value); value = jyt_nil();
  JytValue result = jyt_string(text);
  free(text); text = NULL;
  jyt_frame_cleanup_pop(&owned_frame);
  return result;
}

JytValue jyt_json_stringify_canonical(JytValue value) {
  char *text = NULL;
  void *owned_slots[] = {&value, &text};
  JytFrameCleanup owned_frame;
  jyt_frame_cleanup_push(&owned_frame, owned_slots, "Vf", 2);
  text = jyt_json_owned_text_mode(value, 1);
  jyt_value_release(value); value = jyt_nil();
  JytValue result = jyt_string(text);
  free(text); text = NULL;
  jyt_frame_cleanup_pop(&owned_frame);
  return result;
}

/* Borrowed readers never release the pointee on any path, errors included (the originals do -> double free), and bump the same counter once. Specs 250/365/645. */

static JytValue jyt_json_get_key_borrowed_range(const JytValue *object, const char *key, size_t length) {
  if (!object) return jyt_nil();
  jyt_alloc_count(JYT_SHARD_JSON_GET_KEY_FAST);
  if (object->kind != JYT_JSON) {
    /* Marked BORROWED so the two identically-worded messages can be told apart in a log. */
    char message[224];
    char detail[48];
    detail[0] = '\0';
    if (object->kind == JYT_INT) snprintf(detail, sizeof(detail), " (value %lld)", (long long)object->as.int_value);
    else if (object->kind == JYT_BOOL) snprintf(detail, sizeof(detail), " (value %s)", object->as.int_value ? "true" : "false");
    snprintf(message, sizeof(message), "get string-key fast path [borrowed] expects a JSON object; got %s%s for key %s", jyt_shape_kind_name(*object), detail, key);
    jyt_runtime_error(message);
    /* NO jyt_value_release here: jyt_json_get_key releases because it OWNS its argument; we borrow the caller's box. */
    return jyt_nil();
  }
  JytValue *found = jyt_json_find_value_range(object->as.json_value, key, length);
  return found ? jyt_value_clone(*found) : jyt_nil();
}

JYT_RT_INTERNAL JytValue jyt_json_get_key_borrowed(const JytValue *object, const char *key) {
  if (!key) key = "";
  return jyt_json_get_key_borrowed_range(object, key, strlen(key));
}

/* KEY is an SDS String from compiled code (NULL reads as the empty String). */
static JytValue jyt_json_get_key_borrowed_sds(const JytValue *object, const char *key) {
  return key ? jyt_json_get_key_borrowed_range(object, key, jyt_sds_length(key)) : jyt_json_get_key_borrowed_range(object, "", 0);
}

JYT_RT_INTERNAL JytValue jyt_json_get_borrowed(const JytValue *collection, const JytValue *key) {
  if (!collection || !key) return jyt_nil();
  if (collection->kind == JYT_JSON && (key->kind == JYT_STRING || key->kind == JYT_BYTES)) {
    const char *kdata = key->kind == JYT_STRING ? jyt_string_value_data(key) : (const char *)jyt_bytes_value_data(key);
    size_t klen = key->kind == JYT_STRING ? jyt_string_value_length(key) : jyt_bytes_value_length(key);
    if (klen == 0 || kdata[0] != JYT_MAP_INT_KEY_MARK) {
      jyt_alloc_count(JYT_SHARD_JSON_GETS);
      JytValue *found = jyt_json_find_value_range(collection->as.json_value, kdata ? kdata : "", klen);
      return found ? jyt_value_clone(*found) : jyt_nil();
    }
  }
  JytValue receiver = *collection;
  JytValue position = *key;
  collection = &receiver; key = &position;
  jyt_alloc_count(JYT_SHARD_JSON_GETS);
  const JytValue *range_start, *range_stop;
  if (jyt_value_is_int(*key) && jyt_range_values(collection, &range_start, &range_stop)) {
    return jyt_range_index_borrowed(collection, range_start, range_stop, key);
  }
  if (collection->kind == JYT_JSON) {
    char *owned_key = NULL;
    const char *key_bytes = NULL;
    size_t key_length = 0;
    void *slots[] = {&owned_key};
    JytFrameCleanup frame;
    jyt_frame_cleanup_push(&frame, slots, "f", 1);
    JytValue result = jyt_nil();
    if (jyt_map_key_bytes(key, "get", &owned_key, &key_bytes, &key_length)) {
      JytValue *found = jyt_json_find_value_range(collection->as.json_value, key_bytes, key_length);
      result = found ? jyt_value_clone(*found) : jyt_nil();
    }
    free(owned_key); owned_key = NULL;
    jyt_frame_cleanup_pop(&frame);
    return result;
  }
  if (collection->kind == JYT_ARRAY) {
    if (!jyt_value_is_int(*key)) {
      jyt_runtime_error("get array index must be an integer");
      return jyt_nil();
    }
    if (!jyt_index_value_in_range(collection, key)) return jyt_nil();
    size_t index = 0;
    JytJsonArray *array = collection->as.array_value;
    jyt_int_index_size_borrowed(key, &index);
    return jyt_json_array_clone_elem(array, index);
  }
  if (collection->kind == JYT_BYTES) {
    if (!jyt_value_is_int(*key)) {
      jyt_runtime_error("get bytes index must be an integer");
      return jyt_nil();
    }
    if (!jyt_index_value_in_range(collection, key)) return jyt_nil();
    size_t index = 0;
    jyt_int_index_size_borrowed(key, &index);
    return jyt_int((long)jyt_bytes_value_data(collection)[index]);
  }
  if (collection->kind == JYT_STRING) {
    jyt_runtime_error("a String has no position index; loop with `for ch in s`, or index the bytes with `bytes(s)[i]`");
    return jyt_nil();
  }
  jyt_runtime_error("get expects a JSON object or array");

  return jyt_nil();
}

/* One `has` dispatch for both lanes: JSON+string, ARRAY+int, else raise. Fail-closed, no default arm; a NULL side answers emptily. */
JYT_RT_INTERNAL int jyt_json_has_borrowed(const JytValue *collection, const JytValue *key) {
  /* R5b: `has?` is a query -- views only, neither side released, and the int result carries no borrow. */
  JytValue collection_view, key_view;
  if (!collection || !key) return 0;
  if (collection->kind == JYT_JSON && (key->kind == JYT_STRING || key->kind == JYT_BYTES)) {
    const char *kdata = key->kind == JYT_STRING ? jyt_string_value_data(key) : (const char *)jyt_bytes_value_data(key);
    size_t klen = key->kind == JYT_STRING ? jyt_string_value_length(key) : jyt_bytes_value_length(key);
    if (klen == 0 || kdata[0] != JYT_MAP_INT_KEY_MARK) {
      jyt_alloc_count(JYT_SHARD_JSON_HAS_KEY_FAST);
      return jyt_json_find_value_range(collection->as.json_value, kdata ? kdata : "", klen) != NULL;
    }
  }
  collection_view = *collection;
  key_view = *key;
  collection = &collection_view;
  key = &key_view;
  if (collection->kind == JYT_JSON) {
    char *owned_key = NULL;
    const char *key_bytes = NULL;
    size_t key_length = 0;
    if (!jyt_map_key_bytes(key, "has?", &owned_key, &key_bytes, &key_length)) return 0;
    int found = jyt_json_find_value_range(collection->as.json_value, key_bytes, key_length) != NULL;
    free(owned_key);
    return found;
  }
  if (collection->kind == JYT_ARRAY) {
    if (key->kind != JYT_INT) {
      jyt_runtime_error("has array index must be an integer");
      return 0;
    }
    return key->as.int_value >= 0 && collection->as.array_value &&
           (size_t)key->as.int_value < collection->as.array_value->count;
  }
  jyt_runtime_error("has expects a JSON object or array");
  return 0;
}

static JytValue jyt_json_keys_borrowed(const JytValue *value) {
  JytJsonArray *array = jyt_json_array_new();
  if (value && value->kind == JYT_JSON) {
    JYT_JSON_FOREACH_KV(entry_key, entry_value, value->as.json_value) jyt_json_array_append_take(array, jyt_map_key_value(entry_key, jyt_json_key_length_at(value->as.json_value, entry_key__i)));
  } else if (value && value->kind == JYT_ARRAY) {
    for (size_t i = 0; value->as.array_value && i < value->as.array_value->count; i++) jyt_json_array_append_take(array, jyt_int((long)i));
  } else {
    jyt_runtime_error("keys expects a JSON object or array");
  }
  return jyt_json_array_value_take(array);
}

static JytValue jyt_json_values_borrowed(const JytValue *value) {
  JytJsonArray *array = jyt_json_array_new();
  if (value && value->kind == JYT_JSON) {
    JYT_JSON_FOREACH_KV(entry_key, entry_value, value->as.json_value) jyt_json_array_append_take(array, jyt_value_clone(*entry_value));
  } else if (value && value->kind == JYT_ARRAY) {
    if (value->as.array_value) jyt_json_array_extend_from(array, value->as.array_value);
  } else {
    jyt_runtime_error("values expects a JSON object or array");
  }
  return jyt_json_array_value_take(array);
}

static JytValue jyt_json_entries_borrowed(const JytValue *value) {
  JytJsonArray *array = jyt_json_array_new();
  if (value && value->kind == JYT_JSON) {
    JYT_JSON_FOREACH_KV(entry_key, entry_value, value->as.json_value) {
      JytJsonArray *entry = jyt_json_array_new();
      jyt_json_array_append_take(entry, jyt_map_key_value(entry_key, jyt_json_key_length_at(value->as.json_value, entry_key__i)));
      jyt_json_array_append_take(entry, jyt_value_clone(*entry_value));
      jyt_json_array_append_take(array, jyt_json_array_value_take(entry));
    }
  } else if (value && value->kind == JYT_ARRAY) {
    for (size_t i = 0; value->as.array_value && i < value->as.array_value->count; i++) {
      JytJsonArray *entry = jyt_json_array_new();
      jyt_json_array_append_take(entry, jyt_int((long)i));
      jyt_json_array_append_take(entry, jyt_json_array_clone_elem(value->as.array_value, i));
      jyt_json_array_append_take(array, jyt_json_array_value_take(entry));
    }
  } else {
    jyt_runtime_error("entries expects a map/object or array");
  }
  return jyt_json_array_value_take(array);
}

/* A PRESENT KEY WINS AT ITS OWN ACCESS SITE.
 *
 * `rec.count` on a record that HAS a `count` key must answer that key, not the receiver protocol's
 * field count. Before this function that rule existed for exactly ONE spelling -- `items`, granted
 * jyt_json_dot_items above because one report was filed about it -- while the other thirteen native
 * bare-dot accessors kept shadowing. The rule is now the PROTOCOL's, not a per-name whitelist: the
 * bare dot asks the receiver first and only then falls through to the accessor.
 *
 * The fallback consumes the generated property row before dispatching its canonical callable. Every
 * canonical arm here is TOTAL on a JSON object, so the own-key check can never mask a refusal the
 * reader would otherwise have seen. Selector aliases never appear in this backend mapping.
 *
 * NOT here, and deliberately: the `Collections.*` bare-dot protocols (reverse, uniq, sort, ...).
 * They are implemented in stdlib/Collections.hey, in Hey, so the shared runtime cannot dispatch
 * them; on an object receiver they refuse -- loudly and identically, with or without the key --
 * so they are a fail-closed refusal, not a silent wrong answer. */
static JytValue jyt_json_dot_property_fallback_counted(JytValue value, const JytValue *name) {
  void *owned_slots[] = {&value};
  JytFrameCleanup owned_frame;
  jyt_frame_cleanup_push(&owned_frame, owned_slots, "V", 1);
  JytValue (*owner)(JytValue) = NULL;
  if (jyt_string_value_compare_cstr(name, "len") == 0 ||
      jyt_string_value_compare_cstr(name, "length") == 0 ||
      jyt_string_value_compare_cstr(name, "count") == 0 ||
      jyt_string_value_compare_cstr(name, "size") == 0) {
    owner = jyt_json_len;
  } else if (jyt_string_value_compare_cstr(name, "keys") == 0) {
    owner = jyt_json_keys;
  } else if (jyt_string_value_compare_cstr(name, "values") == 0) {
    owner = jyt_json_values;
  } else if (jyt_string_value_compare_cstr(name, "entries") == 0 ||
             jyt_string_value_compare_cstr(name, "items") == 0 ||
             jyt_string_value_compare_cstr(name, "pairs") == 0) {
    owner = jyt_json_entries;
  } else if (jyt_string_value_compare_cstr(name, "to_json") == 0) {
    owner = jyt_json_stringify;
  } else if (jyt_string_value_compare_cstr(name, "json_canonical_text") == 0) {
    owner = jyt_json_stringify_canonical;
  } else if (jyt_string_value_compare_cstr(name, "type") == 0) {
    owner = jyt_type;
  } else if (jyt_string_value_compare_cstr(name, "to_i") == 0) {
    owner = jyt_to_i_builtin;
  } else if (jyt_string_value_compare_cstr(name, "to_f") == 0) {
    owner = jyt_to_f_builtin;
  } else if (jyt_string_value_compare_cstr(name, "to_s") == 0) {
    owner = jyt_to_s_builtin;
  }
  if (!owner) {
    /* Absent non-accessor key on a JSON object answers nil; non-record receivers refuse loudly. */
    if (value.kind == JYT_JSON) {
      jyt_value_release(value); value = jyt_nil();
      jyt_frame_cleanup_pop(&owned_frame); return jyt_nil();
    }
    /* Name the access: a compiled binary dies here with no other clue, and "which property on what" is the
     * whole diagnosis (first request previously failed with only the bare message). */
    {
      char message[256];
      JytValue kind_name = jyt_type(jyt_value_clone(value));
      snprintf(message, sizeof(message), "dot_property: .%.*s is not a receiver accessor on a %.*s value",
               (int)jyt_string_length(name), jyt_string_value_data(name), kind_name.kind == JYT_STRING ? (int)jyt_string_length(&kind_name) : 1,
               kind_name.kind == JYT_STRING ? jyt_string_value_data(&kind_name) : "?");
      jyt_value_release(kind_name);
      jyt_runtime_error(message);
    }
    jyt_value_release(value); value = jyt_nil();
    jyt_frame_cleanup_pop(&owned_frame); return jyt_nil();
  }
  JytValue moved = value; value = jyt_nil();
  jyt_frame_cleanup_pop(&owned_frame);
  return owner(moved);
}
/* Keep the existing declared C-string ABI for compiled callers. This view
 * borrows the caller's terminated storage only for the counted dispatch. */
static JytValue jyt_json_dot_property_fallback(JytValue value, const char *name) {
  const char *text = name ? name : "";
#ifdef JYT_VALUE_LAYOUT_COMPACT16
  JytValue selector = jyt_string(text);
  JytValue out = jyt_json_dot_property_fallback_counted(value, &selector);
  jyt_value_release(selector);
  return out;
#else
  JytValue selector = jyt_nil();
  selector.kind = JYT_STRING;
  selector.as.str = jyt_str_borrow_bytes(text, strlen(text));
  return jyt_json_dot_property_fallback_counted(value, &selector);
#endif
}

/* I4-a2: the NULL branch must reproduce the old fallback spelling's counter bump and diagnostic; specs 250/365/645. */

/* jyt_value_to_owned_cstr_borrowed retired (use jyt_value_to_owned_cstr directly). */

/* Exactly jyt_type's mapping; jyt_type routes through it so the two cannot drift apart. */
JYT_RT_INTERNAL const char *jyt_type_name_borrowed(const JytValue *value) {
  switch (value ? value->kind : JYT_NIL) {
  case JYT_STRING: return "string";
  case JYT_BYTES: return "bytes";
  case JYT_IO_HANDLE: return "io_handle";
  case JYT_INT: return "integer";
  case JYT_BIGINT: return "integer";
  case JYT_SECRET: return "secret";
  case JYT_TENSOR: return "tensor";
  case JYT_NATIVE_HANDLE: return "native_handle";
  case JYT_FLOAT: return "float";
  case JYT_BOOL: return "boolean";
  case JYT_ACTOR: return "actor";
  case JYT_CALLABLE: return "callable";
  case JYT_ACTOR_DEFINITION: return "actor_definition";
  case JYT_JSON: return "object";
  case JYT_ARRAY: return "array";
  case JYT_STOP: return "stop";
  case JYT_NIL: default: return "nil";
  }
}




long jyt_llvm_json_get_key_i64(JytValue *object, const char *key) {
  if (!object) return 0;
  JytValue value = jyt_json_get_key_borrowed_sds(object, key);
  long out = 0;
  if (value.kind == JYT_INT) out = value.as.int_value;
  else if (value.kind == JYT_BOOL) out = value.as.bool_value ? 1 : 0;
  else if (value.kind == JYT_FLOAT) out = (long)value.as.float_value;
  else if (value.kind == JYT_STRING) {
    /* This legacy numeric projection intentionally accepts a prefix. The owned
     * terminated copy makes its existing strtol contract safe for inline12. */
    char *text = jyt_value_to_owned_cstr(value);
    out = strtol(text, NULL, 10);
    free(text);
  }
  jyt_value_release(value);
  return out;
}

long jyt_llvm_parse_int_value_i64(JytValue *value) {
  JytValue parsed = jyt_parse_int_builtin(value ? jyt_value_clone(*value) : jyt_string(""));
  long out = parsed.kind == JYT_INT ? parsed.as.int_value : 0;
  jyt_value_release(parsed);
  return out;
}

long jyt_llvm_parse_fixed_boxed_i64(JytValue *text, JytValue *scale) {
  JytValue tv = text ? *text : jyt_nil();
  JytValue sv = scale ? *scale : jyt_nil();
  if (tv.kind == JYT_STRING && sv.kind == JYT_INT) {
    JytStr ts = jyt_value_to_heystr_borrowed(&tv);
    return (long)jyt_llvm_parse_fixed_str_i64(&ts, (int64_t)sv.as.int_value);
  }
  JytValue parsed = jyt_parse_fixed_builtin(text ? jyt_value_clone(*text) : jyt_nil(),
                                          scale ? jyt_value_clone(*scale) : jyt_nil());
  long out = parsed.kind == JYT_INT ? parsed.as.int_value : 0;
  jyt_value_release(parsed);
  return out;
}

__attribute__((noinline)) static long jyt_llvm_parse_fixed_str_boxed_i64_slow(const JytStr *text, JytValue *scale) {
  JytValue tv = text ? jyt_string_from_str_owned(jyt_str_to_owned(text)) : jyt_string("");
  JytValue parsed = jyt_parse_fixed_builtin(tv,
                                            scale ? jyt_value_clone(*scale) : jyt_nil());
  long out = parsed.kind == JYT_INT ? parsed.as.int_value : 0;
  jyt_value_release(parsed);
  return out;
}

JYT_ALWAYS_INLINE long jyt_llvm_parse_fixed_str_boxed_i64(const JytStr *text, JytValue *scale) {
  if (__builtin_expect(text != NULL && scale != NULL && scale->kind == JYT_INT, 1)) {
    return (long)jyt_llvm_parse_fixed_str_i64(text, (int64_t)scale->as.int_value);
  }
  return jyt_llvm_parse_fixed_str_boxed_i64_slow(text, scale);
}

long jyt_llvm_parse_fixed_value_i64(JytValue *value, long scale) {
  if (value) {
    JytValue tv = *value;
    if (tv.kind == JYT_STRING) {
      JytStr ts = jyt_value_to_heystr_borrowed(&tv);
      return (long)jyt_llvm_parse_fixed_str_i64(&ts, (int64_t)scale);
    }
  }
  JytValue parsed = jyt_parse_fixed_builtin(value ? jyt_value_clone(*value) : jyt_string(""), jyt_int(scale));
  long out = parsed.kind == JYT_INT ? parsed.as.int_value : 0;
  jyt_value_release(parsed);
  return out;
}

JytValue *jyt_llvm_float_value(double value) {
  return jyt_llvm_box_value(jyt_float(value));
}

/* Ordinary resolved calls BORROW their operand. Keep that contract separate
 * from the legacy consuming adapter below until its native-C callers retire. */
JytValue *jyt_llvm_to_f_borrowed_value(JytValue *value) {
  JytValue viewed = value ? *value : jyt_nil();
  return jyt_llvm_box_value(jyt_to_f_builtin(jyt_value_clone(viewed)));
}

double jyt_llvm_to_f_f64(JytValue *value) {
  JytValue viewed = value ? *value : jyt_nil();
  JytValue conv = jyt_to_f_builtin(jyt_value_clone(viewed));
  return conv.as.float_value;
}

double jyt_llvm_str_to_f_f64(const JytStr *text) {
  if (!text) return 0.0;
  JytValue conv = jyt_to_f_builtin(jyt_string_from_str_owned(jyt_str_to_owned(text)));
  return conv.as.float_value;
}

/* Object-literal seed: the literal's entry count is known at emission, so the accumulator is CONSTRUCTED at that capacity instead of being parsed out of a text "{}". */
/* Structured array literal seed (MIR4213). MIR declares the exact element count, so the backing store is
 * allocated once and every following MIR4235 push appends in place without growth. */
JytValue *jyt_llvm_json_array_literal_seed_value(long capacity) {
  if (jyt_region_current_ptr() && capacity > 0 && (size_t)capacity <= 64) {
    /* Inside a region a known-size literal keeps its values inline, in the same carved block; repr starts EMPTY
     * and promotes on the first push (I64, F64, or BOXED) with zero heap allocation. */
    JytJsonArray *inline_array = (JytJsonArray *)jyt_region_carve_object(sizeof(JytJsonArray) + (size_t)capacity * sizeof(JytValue));
    inline_array->refs = 1;
    inline_array->count = 0;
    inline_array->capacity = (size_t)capacity | JYT_JSON_ARRAY_REGION_FLAG | JYT_JSON_ARRAY_INLINE_FLAG;
    inline_array->storage.raw_data = (void *)(inline_array + 1);
    return jyt_llvm_box_value(jyt_json_array_value_take(inline_array));
  }
  if (capacity > 0 && (size_t)capacity <= (JYT_SMALL_MAX_BYTES - sizeof(JytJsonArray)) / sizeof(JytValue)) {
    size_t bytes = sizeof(JytJsonArray) + (size_t)capacity * sizeof(JytValue);
    JytJsonArray *inline_array = (JytJsonArray *)jyt_small_take(bytes);
    jyt_alloc_note_xmalloc(bytes);
    inline_array->refs = 1;
    inline_array->count = 0;
    inline_array->capacity = (size_t)capacity | JYT_JSON_ARRAY_INLINE_FLAG;
    inline_array->storage.raw_data = (void *)(inline_array + 1);
    return jyt_llvm_box_value(jyt_json_array_value_take(inline_array));
  }
  JytJsonArray *array = jyt_json_array_new();
  if (capacity > 0) array->capacity = (size_t)capacity | (array->capacity & JYT_JSON_ARRAY_REGION_FLAG);
  return jyt_llvm_box_value(jyt_json_array_value_take(array));
}

JytValue *jyt_llvm_small_array_seed_init(void *raw, long capacity) {
  jyt_rt_containers_ensure_ops();
  JytJsonArray *array = (JytJsonArray *)raw;
  size_t bytes = sizeof(JytJsonArray) + (capacity > 0 ? (size_t)capacity * sizeof(JytValue) : 0u);
  jyt_alloc_note_xmalloc(bytes);
  array->refs = 1;
  array->count = 0;
  if (capacity > 0) {
    array->capacity = (size_t)capacity | JYT_JSON_ARRAY_INLINE_FLAG;
    array->storage.raw_data = (void *)(array + 1);
  } else {
    array->capacity = 0;
    array->storage.raw_data = NULL;
  }
  return jyt_llvm_box_value(jyt_json_array_value_take(array));
}

/* Structured spread (MIR4215). MIR moves the literal's accumulator in and borrows the source: the
 * source's entries are appended to the accumulator in place, each one a clone (a reference-count bump
 * under copy-on-write), so neither the accumulator nor the source container is copied. The result is the
 * same box. Kinds follow jyt_json_merge exactly: Array into Array appends in order; Object into Object
 * overwrites an existing key where it already sits and appends new keys in source order; anything else
 * is merge's runtime error and leaves nil. */
static inline JytValue *jyt_box_cow_unshare(JytValue *object) {
  if (!object || jyt_box_is_sole(object)) return object;
  JytValue cloned = jyt_value_clone(*object);
  cloned.box_refs = 0;
  jyt_llvm_release_value_ptr(object);
  return jyt_llvm_box_value(cloned);
}

JytValue *jyt_llvm_json_spread_value_owned_take(JytValue *collection, JytValue *source) {
  if (!collection) return jyt_llvm_box_value(jyt_nil());
  collection = jyt_box_cow_unshare(collection);
  jyt_box_assert_sole(collection, __func__);
  JytValue accumulator = jyt_nil();
  JytValue input = jyt_nil();
  void *owned_slots[] = {&accumulator, &input};
  JytFrameCleanup owned_frame;
  jyt_frame_cleanup_push(&owned_frame, owned_slots, "VV", 2);
  /* Retain a shallow source snapshot before taking the prefix. It may be the
   * same box, or a borrowed field within the backing that COW will release. */
  JYT_VALUE_SEMANTICS_VIOLATION_SITE(source);  /* falsification-site merge -- borrowed spread/merge source clone */
  if (source) input = jyt_value_clone(*source);
  accumulator = *collection;
  jyt_box_store(collection, jyt_nil());
  if (accumulator.kind == JYT_ARRAY && input.kind == JYT_ARRAY) {
    if (!accumulator.as.array_value) accumulator.as.array_value = jyt_json_array_new();
    accumulator = jyt_rc_cow_unshare_array(accumulator);
    if (__builtin_expect(jyt_opt_profile_enabled, 0) &&
        input.as.array_value && input.as.array_value->count > 0) {
      size_t esz = jyt_json_array_elem_size(jyt_json_array_repr(input.as.array_value));
      jyt_opt_note_cow_copy(input.as.array_value->count * esz,
                            (uintptr_t)__builtin_return_address(0));
    }
    jyt_json_array_extend_from(accumulator.as.array_value, input.as.array_value);
  } else if (accumulator.kind == JYT_JSON && input.kind == JYT_JSON) {
    if (!accumulator.as.json_value) accumulator.as.json_value = jyt_json_object_new();
    accumulator = jyt_rc_cow_unshare_object(accumulator);
    JytJsonObject *dst = accumulator.as.json_value;
    JytJsonObject *src = input.as.json_value;
    if (__builtin_expect(jyt_opt_profile_enabled, 0) && src && src->count > 0) {
      jyt_opt_note_cow_copy((size_t)src->count * sizeof(JytJsonPair),
                            (uintptr_t)__builtin_return_address(0));
    }
    if (dst->count == 0 && src && src->count > 0 && !jyt_json_object_is_shaped(dst) && !jyt_json_object_is_flat(dst)) {
      size_t want_cap = dst->capacity > src->count ? (size_t)dst->capacity : (size_t)src->count;
      jyt_json_object_reserve_exact(dst, want_cap);
      int shaped_or_flat_src = jyt_json_object_is_shaped(src) || jyt_json_object_is_flat(src);
      int borrow_keys = shaped_or_flat_src || src->keys_borrowed;
      for (uint32_t i = 0; i < src->count; i++) {
        const char *k = jyt_json_key_at(src, i);
        if (!borrow_keys) jyt_sds_retain(k);
        dst->entries[i].key = (char *)k;
        JytValue tmp_v;
        dst->entries[i].value = jyt_value_clone(*jyt_json_value_at_into(src, i, &tmp_v));
      }
      dst->keys_borrowed = (unsigned char)borrow_keys;
      dst->count = src->count;
      dst->shape_id = src->shape_id;
      if (!shaped_or_flat_src && src->index) jyt_json_index_copy_into(dst, src->index);
    } else {
      JYT_JSON_FOREACH_KV(entry_key, entry_value, src)
        jyt_json_object_copy_entry(dst, src, entry_key__i);
    }
  } else {
    jyt_runtime_error("merge expects two JSON objects or two JSON arrays");
    jyt_value_release(accumulator);
    accumulator = jyt_nil();
  }
  jyt_box_store(collection, accumulator);
  accumulator = jyt_nil();
  jyt_value_release(input);
  input = jyt_nil();
  jyt_frame_cleanup_pop(&owned_frame);
  return collection;
}

JytValue *jyt_llvm_json_object_literal_seed_value(long capacity) {
  if (jyt_region_current_ptr() && capacity > 0 && (size_t)capacity < JYT_JSON_INDEX_THRESHOLD) {
    JytJsonObject *inline_object = (JytJsonObject *)jyt_region_carve_object(sizeof(JytJsonObject) + (size_t)capacity * sizeof(JytJsonPair));
    inline_object->refs = 1;
    inline_object->count = 0;
    inline_object->capacity = (uint32_t)capacity;
    inline_object->shape_id = jyt_empty_object_shape_id();
    inline_object->entries = (JytJsonPair *)(void *)(inline_object + 1);
    inline_object->index = NULL;
    inline_object->keys_borrowed = 0;
    inline_object->in_region = 1;
    return jyt_llvm_box_value(jyt_json_value_take(inline_object));
  }
  if (capacity > 0 && (size_t)capacity < JYT_JSON_INDEX_THRESHOLD &&
      (size_t)capacity <= (JYT_SMALL_MAX_BYTES - sizeof(JytJsonObject)) / sizeof(JytJsonPair)) {
    size_t bytes = sizeof(JytJsonObject) + (size_t)capacity * sizeof(JytJsonPair);
    JytJsonObject *inline_object = (JytJsonObject *)jyt_small_take(bytes);
    jyt_alloc_note_xmalloc(bytes);
    inline_object->refs = 1;
    inline_object->count = 0;
    inline_object->capacity = (uint32_t)capacity;
    inline_object->shape_id = jyt_empty_object_shape_id();
    inline_object->entries = (JytJsonPair *)(void *)(inline_object + 1);
    inline_object->index = NULL;
    inline_object->keys_borrowed = 0;
    inline_object->in_region = 0;
    return jyt_llvm_box_value(jyt_json_value_take(inline_object));
  }
  JytJsonObject *object = jyt_json_object_new();
  if (capacity > 0) jyt_json_object_reserve_exact(object, (size_t)capacity);
  return jyt_llvm_box_value(jyt_json_value_take(object));
}

JytValue *jyt_llvm_small_object_seed_init(void *raw, long capacity) {
  jyt_rt_containers_ensure_ops();
  JytJsonObject *object = (JytJsonObject *)raw;
  size_t bytes = sizeof(JytJsonObject) + (capacity > 0 ? (size_t)capacity * sizeof(JytJsonPair) : 0u);
  jyt_alloc_note_xmalloc(bytes);
  object->refs = 1;
  object->count = 0;
  object->capacity = (uint32_t)(capacity > 0 ? capacity : 0);
  object->shape_id = jyt_empty_object_shape_id();
  object->entries = capacity > 0 ? (JytJsonPair *)(void *)(object + 1) : NULL;
  object->index = NULL;
  object->keys_borrowed = 0;
  object->in_region = 0;
  return jyt_llvm_box_value(jyt_json_value_take(object));
}

/* READ PATH: every shim through jyt_llvm_json_entries_value routes to a BORROWED sibling -- scan in place, clone only what is returned. */
JytValue *jyt_llvm_json_get_key_value(JytValue *object, const char *key) {
  if (!object) return jyt_llvm_box_value(jyt_nil());
  return jyt_llvm_box_value(jyt_json_get_key_borrowed_sds(object, key));
}

JytValue *jyt_llvm_json_get_value(JytValue *collection, JytValue *key) {
  if (!collection || !key) return jyt_llvm_box_value(jyt_nil());
  return jyt_llvm_box_value(jyt_json_get_borrowed(collection, key));
}

JytValue *jyt_llvm_json_get_index_value(JytValue *collection, long index) {
  long range_start = 0, range_stop = 0;
  if (collection && jyt_range_bounds(collection, &range_start, &range_stop)) {
    long length = range_stop > range_start ? range_stop - range_start : 0;
    return jyt_llvm_box_value(index >= 0 && index < length ? jyt_int(range_start + index) : jyt_nil());
  }
  if (collection && collection->kind == JYT_BYTES) {
    if (!jyt_index_position_in_range(collection, index)) return jyt_llvm_box_value(jyt_nil());
    return jyt_llvm_box_value(jyt_int((long)jyt_bytes_value_data(collection)[index]));
  }
  if (collection && collection->kind == JYT_ARRAY) {
    if (!jyt_index_position_in_range(collection, index)) return jyt_llvm_box_value(jyt_nil());
    /* Borrow the collection and clone only the selected element; deep-cloning the whole array per indexed read makes ordinary loops O(n^2). */
    return jyt_llvm_box_value(jyt_json_array_clone_elem(collection->as.array_value, (size_t)index));
  }
  return jyt_llvm_box_value(jyt_nil());
}

/* The cold path of MIR's checked arithmetic (__fail_arithmetic): an Int / or % by zero, or a Float result that is
 * not finite, fails the unit with kind arithmetic and the message the plan carries (never the native kind). */
JYT_RT_INTERNAL void jyt_rt_fail_arithmetic(const char *message) {
  jyt_runtime_fail(JYT_FAILURE_ARITHMETIC, message ? message : "arithmetic failure");
}

/* The cold paths of MIR's checked f64 operations (__fail_float_not_finite, __fail_float_zero_divisor): the same
 * failures, with the same messages, as the boxed Float operations (jyt_float and the Float divide). */
void jyt_llvm_fail_float_not_finite(void) {
  jyt_runtime_fail(JYT_FAILURE_ARITHMETIC, "a Float operation produced infinity or NaN; Hey Floats are always finite");
}

void jyt_llvm_fail_float_zero_divisor(void) {
  jyt_runtime_fail(JYT_FAILURE_ARITHMETIC, "/ by zero");
}

/* MIR's subscript read (`xs[i]`, failure_kind index): the json_get reads above, except that a List or Bytes read
 * outside the value fails the unit with kind index instead of answering nil. get(xs, i) stays json_get's. The
 * collection and key are borrowed; the result is owned, or, for the borrowed twin, lent as
 * jyt_llvm_json_get_index_borrowed_value lends it. */
JytValue *jyt_llvm_index_read_value(JytValue *collection, JytValue *key) {
  if (!collection || !key) return jyt_llvm_box_value(jyt_nil());
  if (collection->kind == JYT_JSON && key->kind == JYT_STRING) {
    const char *kdata = jyt_string_value_data(key);
    size_t klen = jyt_string_value_length(key);
    if (klen == 0 || kdata[0] != JYT_MAP_INT_KEY_MARK) {
      jyt_alloc_count(JYT_SHARD_JSON_GETS);
      JytValue *found = jyt_json_find_value_range(collection->as.json_value, kdata ? kdata : "", klen);
      if (__builtin_expect(!jyt_alloc_stats_enabled && found != NULL && found->kind == JYT_INT, 1)) return jyt_llvm_box_int(found->as.int_value);
      return jyt_llvm_box_value(found ? jyt_value_clone(*found) : jyt_nil());
    }
  }
  JytValue receiver = *collection;
  JytValue position = *key;
  if (!jyt_index_value_in_range(&receiver, &position)) return jyt_llvm_box_value(jyt_nil());
  return jyt_llvm_box_value(jyt_json_get_borrowed(&receiver, &position));
}

/* __index_read_int: the subscript read xs[i] whose position MIR already holds as an i64. It is exactly
 * jyt_llvm_index_read_value with that Int as the key, so every receiver kind (List, Bytes, range, Map, String,
 * compiler-node borrow) answers and fails as the boxed read does; only the key box is gone. */
JytValue *jyt_llvm_index_read_int_value(JytValue *collection, long index) {
  if (collection && collection->kind == JYT_ARRAY && collection->as.array_value &&
      index >= 0 && (size_t)index < collection->as.array_value->count) {
    jyt_alloc_count(JYT_SHARD_JSON_GETS);
    return jyt_llvm_box_value(jyt_json_array_clone_elem(collection->as.array_value, (size_t)index));
  }
  JytValue key = jyt_int(index);
  return jyt_llvm_index_read_value(collection, &key);
}

/* __container_length: the length of a receiver HIR proved a List, as an i64 inside the declared container interval
 * [0, 2^32] (stdlib/JytMirIntrinsics.hey). MIR proves loop counters from that interval, so the
 * interval is a promise of this function: a longer List fails here rather than answer outside it. */
long jyt_llvm_container_length_i64(JytValue *collection) {
  if (__builtin_expect(collection != NULL, 1)) {
    if (collection->kind == JYT_ARRAY && collection->as.array_value != NULL) {
      size_t n = collection->as.array_value->count;
      if (__builtin_expect((uint64_t)n <= (uint64_t)LONG_MAX && (uint64_t)n <= UINT64_C(4294967296), 1)) {
        return (long)n;
      }
    } else if (collection->kind == JYT_BYTES) {
      size_t n = jyt_bytes_value_length(collection);
      if (__builtin_expect((uint64_t)n <= (uint64_t)LONG_MAX && (uint64_t)n <= UINT64_C(4294967296), 1)) {
        return (long)n;
      }
    }
  }
  long count = jyt_llvm_json_len_i64(collection);
  if (count < 0 || (uint64_t)count > UINT64_C(4294967296)) {
    jyt_runtime_fail(JYT_FAILURE_NATIVE, "a List longer than 2^32 elements has no length inside the container interval");
  }
  return count;
}

JytValue *jyt_llvm_index_read_index_value(JytValue *collection, long index) {
  if (!jyt_index_position_in_range(collection, index)) return jyt_llvm_box_value(jyt_nil());
  return jyt_llvm_json_get_index_value(collection, index);
}

/* STRING-BORROW lever: the no-malloc twin of json_get_index_value. For an in-bounds ARRAY element
   it returns a BORROWED pointer straight into the array's storage (&values[index]) -- no clone, no
   box -- so a read-then-consume site (compare / says / len / arith) pays zero allocation. The
   caller MUST NOT release it and MUST NOT let it escape the statement (the emitter's read_is_borrow
   safety gate guarantees both). OOB / non-array / range falls back to a normal OWNED box, which the
   caller is free to release -- but the emitter only omits the release on the borrow-eligible shapes,
   and those never hit these fallbacks in a way that leaks (an OOB owned nil is one tiny box). */
/* A borrowed read is never released, so it never returns a fresh box. A missing element reads a
 * permanent nil; a range element (an Int, nothing to release) is written to this thread's one slot,
 * which is enough because MIR lends at most one indexed operand per statement. */
static const JytValue jyt_borrowed_index_nil = {.kind = JYT_NIL, .box_refs = JYT_IMMORTAL_REFS32};
static _Thread_local JytValue jyt_borrowed_index_range_slot;

#define JYT_BORROWED_SMALL_INT_MIN (-1024)
#define JYT_BORROWED_SMALL_INT_MAX 7167
#define JYT_BORROWED_SMALL_INT_COUNT (JYT_BORROWED_SMALL_INT_MAX - JYT_BORROWED_SMALL_INT_MIN + 1)
static JytValue jyt_borrowed_small_int_table[JYT_BORROWED_SMALL_INT_COUNT];
static _Atomic int jyt_borrowed_small_ints_state = 0;

static inline JytValue *jyt_borrowed_small_int_ptr(int64_t v) {
#if LONG_MAX < INT64_MAX
  if (v < (int64_t)LONG_MIN || v > (int64_t)LONG_MAX) return NULL;
#endif
  if (v < JYT_BORROWED_SMALL_INT_MIN || v > JYT_BORROWED_SMALL_INT_MAX) return NULL;
  if (atomic_load_explicit(&jyt_borrowed_small_ints_state, memory_order_acquire) != 2) {
    int expected = 0;
    if (atomic_compare_exchange_strong_explicit(&jyt_borrowed_small_ints_state, &expected, 1,
                                                memory_order_acq_rel, memory_order_acquire)) {
      for (int i = 0; i < JYT_BORROWED_SMALL_INT_COUNT; i++) {
        jyt_borrowed_small_int_table[i] = jyt_int((long)(JYT_BORROWED_SMALL_INT_MIN + i));
        jyt_borrowed_small_int_table[i].box_refs = JYT_IMMORTAL_REFS32;
      }
      atomic_store_explicit(&jyt_borrowed_small_ints_state, 2, memory_order_release);
    } else {
      while (atomic_load_explicit(&jyt_borrowed_small_ints_state, memory_order_acquire) != 2) {
      }
    }
  }
  return &jyt_borrowed_small_int_table[v - JYT_BORROWED_SMALL_INT_MIN];
}

JytValue *jyt_llvm_json_get_index_borrowed_value(JytValue *collection, long index) {
  long range_start = 0, range_stop = 0;
  if (collection && jyt_range_bounds(collection, &range_start, &range_stop)) {
    long length = range_stop > range_start ? range_stop - range_start : 0;
    long norm = index < 0 ? length + index : index;
    if (norm < 0 || norm >= length) return (JytValue *)&jyt_borrowed_index_nil;
    JytValue *small_rng = jyt_borrowed_small_int_ptr((int64_t)(range_start + norm));
    if (small_rng) return small_rng;
    jyt_borrowed_index_range_slot = jyt_int(range_start + norm);
    jyt_borrowed_index_range_slot.box_refs = JYT_IMMORTAL_REFS32;
    return &jyt_borrowed_index_range_slot;
  }
  if (collection && (collection->kind == JYT_ARRAY || collection->kind == JYT_BYTES)) {
    if (!jyt_index_position_in_range(collection, index)) return (JytValue *)&jyt_borrowed_index_nil;
  }
  if (!collection || collection->kind != JYT_ARRAY || !collection->as.array_value || index < 0 || (size_t)index >= collection->as.array_value->count) {
    return (JytValue *)&jyt_borrowed_index_nil;
  }
  JytJsonArray *array = collection->as.array_value;
  JytArrayRepr repr = jyt_json_array_repr(array);
  if (repr == JYT_ARRAY_REPR_I64) {
    JytValue *small_ptr = jyt_borrowed_small_int_ptr(array->storage.i64_items[index]);
    if (small_ptr) return small_ptr;
  }
  if (repr != JYT_ARRAY_REPR_BOXED) {
    jyt_json_array_ensure_boxed(array);
  }
  return &array->storage.items[index];
}

JytValue *jyt_llvm_index_read_index_borrowed_value(JytValue *collection, long index) {
  if (!jyt_index_position_in_range(collection, index)) return (JytValue *)&jyt_borrowed_index_nil;
  return jyt_llvm_json_get_index_borrowed_value(collection, index);
}

/* MIR's string-concat-i64 plan: prefix + the decimal digits of value + suffix, returned as a fresh owned box --
 * the same text the generic add produces for a String and an integer. The text is written straight into the
 * string's own storage, so the String is one allocation (plus the box the plan returns). */

long jyt_llvm_json_len_i64(JytValue *collection) {
  if (!collection) return 0;
  const JytValue *rs_val = NULL, *re_val = NULL;
  if (jyt_range_values(collection, &rs_val, &re_val)) {
    JytValue rlen = jyt_range_length_borrowed(collection, rs_val, re_val);
    if (rlen.kind == JYT_INT) return rlen.as.int_value;
    jyt_value_release(rlen);
    jyt_runtime_error("range exceeds machine-counter ABI");
    return 0;
  }
  if (collection->kind == JYT_ARRAY && collection->as.array_value) return (long)collection->as.array_value->count;
  if (collection->kind == JYT_JSON && collection->as.json_value) {
    return (long)jyt_json_object_count(collection->as.json_value);
  }
  if (collection->kind == JYT_STRING) return (long)jyt_string_value_length(collection);
  if (collection->kind == JYT_BYTES) return (long)jyt_bytes_value_length(collection);
  if (collection->kind == JYT_ARRAY || collection->kind == JYT_JSON || collection->kind == JYT_STRING) return 0;
  /* Any other kind (nil, a number, a Bool) raises exactly as the interpreter's len does; answering 0 let
   * an Int-typed len(nil) succeed compiled while the same program fails interpreted. */
  jyt_runtime_error("len expects a JSON object, JSON array, string, or bytes");
  return 0;
}

long jyt_llvm_json_has_value_i64(JytValue *collection, JytValue *key) {
  if (!collection || !key) return 0;
  return jyt_json_has_borrowed(collection, key) ? 1 : 0;
}

JytValue *jyt_llvm_json_keys_value(JytValue *collection) {
  if (!collection) return jyt_llvm_box_value(jyt_json_empty_array());
  return jyt_llvm_box_value(jyt_json_keys_borrowed(collection));
}

JytValue *jyt_llvm_json_values_value(JytValue *collection) {
  if (!collection) return jyt_llvm_box_value(jyt_json_empty_array());
  return jyt_llvm_box_value(jyt_json_values_borrowed(collection));
}

JytValue *jyt_llvm_json_entries_value(JytValue *collection) {
  if (!collection) return jyt_llvm_box_value(jyt_json_empty_array());
  return jyt_llvm_box_value(jyt_json_entries_borrowed(collection));
}

/* The compiled lane's window on jyt_json_dot_property -- SAME own-key rule and SAME fallback table, so
 * the interpreter and the native executable cannot answer a bare dot differently. The accessor name is
 * a literal at every call site the sugar builds, so it arrives as a C string exactly like the key of
 * jyt_llvm_json_get_key_value. The own-key hit is answered from the borrowed receiver; only the
 * fallback pays for a clone, exactly as the put shims do. */
/* Tail-transfer read for a PLAIN record property. MIR permits this only when
 * the selector is absent from the generated receiver-protocol authority, so a
 * missing key semantically answers nil and no computed accessor result exists.
 * Returning the pair's storage avoids a clone/heap box and is safe while the
 * caller-owned record receiver remains alive across the tail transfer. */
JytValue *jyt_llvm_json_plain_property_borrowed_value(JytValue *collection, const char *name) {
  static _Thread_local JytValue nil_sentinel;
  if (!collection || !name) {
    nil_sentinel = jyt_nil();
    return &nil_sentinel;
  }
  if (collection->kind == JYT_JSON) {
    JytValue *own = jyt_json_find_value(collection->as.json_value, name);
    if (own) return own;
    nil_sentinel = jyt_nil();
    return &nil_sentinel;
  }
  {
    char message[256];
    JytValue kind_name = jyt_type(jyt_value_clone(*collection));
    snprintf(message, sizeof(message), "dot_property: .%s is not a receiver accessor on a %.*s value",
             name, kind_name.kind == JYT_STRING ? (int)jyt_string_value_length(&kind_name) : 1,
             kind_name.kind == JYT_STRING ? jyt_string_value_data(&kind_name) : "?");
    jyt_value_release(kind_name);
    jyt_runtime_error(message);
  }
  nil_sentinel = jyt_nil();
  return &nil_sentinel;
}

JytValue *jyt_llvm_json_dot_property_value(JytValue *collection, const char *name) {
  if (!collection || !name) return jyt_llvm_box_value(jyt_nil());
  if (collection->kind == JYT_JSON) {
    JytValue *own = jyt_json_find_value(collection->as.json_value, name);
    if (own) return jyt_llvm_box_value(jyt_value_clone(*own));
  }
  return jyt_llvm_box_value(jyt_json_dot_property_fallback(jyt_value_clone(*collection), name));
}

/* The entry a put may overwrite in place: the record is uniquely owned (the copy-on-write rule every write
 * already follows) and already holds this exact key pointer. Anything else -- an exact node, a shared
 * record, an assert or counting run, a compiler-node borrow -- takes the ordinary path, which does the same
 * overwrite with its checks. */
static inline JytValue *jyt_json_owned_overwrite_slot(JytValue *object, const char *key) {
  if (!jyt_box_is_sole(object) || object->kind != JYT_JSON || !key) return NULL;
  JytJsonObject *record = object->as.json_value;
  if (!record || jyt_json_object_is_flat(record)) return NULL;
  if (jyt_json_object_is_shaped(record)) {
    /* A shaped record is never an exact node; the remaining conditions are the same as below. */
    const char *const *keys = jyt_json_shaped_keys(record);
    uint32_t i = 0;
    while (i < record->count && keys[i] != key) i++;
    if (i == record->count || jyt_rc_assert_enabled || jyt_alloc_stats_enabled) return NULL;
    if (!jyt_rc_object_is_unique(record)) return NULL;
    return &jyt_json_shaped_values(record)[i];
  }
  /* Find the key pointer first: a miss is the common case for an ordinary record and costs one short scan;
   * every condition below is checked only on a hit. */
  JytValue *slot = NULL;
  for (uint32_t i = 0; i < record->count; i++) {
    if (record->entries[i].key == key) { slot = &record->entries[i].value; break; }
  }
  if (!slot) {
    if (jyt_rc_assert_enabled || jyt_alloc_stats_enabled) return NULL;
    if (record->index || record->count >= record->capacity || record->count + 1u >= JYT_JSON_INDEX_THRESHOLD) return NULL;
    if (record->count > 0 && !record->keys_borrowed) return NULL;
    if (!jyt_rc_object_is_unique(record)) return NULL;
    for (uint32_t i = 0; i < record->count; i++) {
      if (record->entries[i].key && strcmp(record->entries[i].key, key) == 0) return &record->entries[i].value;
    }
    JytJsonPair *pair = &record->entries[record->count++];
    pair->key = (char *)key;
    pair->value = jyt_nil();
    record->keys_borrowed = 1;
    record->shape_id = 0;
    return &pair->value;
  }
  if (jyt_rc_assert_enabled || jyt_alloc_stats_enabled) return NULL;
  if (!jyt_rc_object_is_unique(record)) return NULL;
  return slot;
}

/* Overwrite an entry found by jyt_json_owned_overwrite_slot. A freshly seeded slot holds nil, which owns
 * nothing, so it is not released. */
static inline void jyt_json_owned_overwrite(JytValue *slot, JytValue value) {
  if (slot->kind != JYT_NIL) jyt_value_release(*slot);
  *slot = jyt_value_for_storage(value);
}

/* The in-place overwrite for the copying _owned shims below. It counts exactly what the general path counts for
 * the same store (one json_put_key_fast and the always-on copy-on-write decision), because those
 * counters are readable without JYT_ALLOC_STATS; it only skips the general path's key lookup by spelling. */
static inline void jyt_json_owned_overwrite_count(void) {
  jyt_alloc_count(JYT_SHARD_JSON_PUT_KEY_FAST);
  (void)jyt_rc_write_decision(1);
}

/* _owned shims: caller must uniquely own the box AND the value (emitter-discharged) and they return the ARGUMENT box; json_put_key_fast unchanged (specs 250/365/645). */

JytValue *jyt_llvm_json_put_key_value_owned(JytValue *object, const char *key, JytValue *value) {
  if (!object || !value) return jyt_llvm_box_value(jyt_nil());
  JYT_VALUE_SEMANTICS_VIOLATION_SITE(value);  /* falsification-site reverse-reachability -- literal element stored into a transient accumulator */
  int same_self = (value == object);
  object = jyt_box_cow_unshare(object);
  /* The slot test reads the value's kind only; the copy is made once the store is certain. */
  JytValue *slot = (!same_self && value != object) ? jyt_json_owned_overwrite_slot(object, key) : NULL;
  if (slot) {
    if (!jyt_json_object_is_shaped(object->as.json_value)) jyt_json_owned_overwrite_count();
    jyt_json_owned_overwrite(slot, jyt_value_clone(*value));
    return object;
  }
  jyt_box_assert_sole(object, __func__);
  jyt_box_store(object, jyt_json_put_key_owned_static(*object, key ? key : "", jyt_value_clone(*value)));
  return object;
}

/* _take CONSUMES the value box; call it only where the emitter proved the register fresh (a borrowed box gets double-owned); value==object keeps the cloning path (spec 1237 leak). */

/* OPTIONS C1a and C2: a record literal whose layout MIR proved (JytMir.record_literal_shape_plan: no spread,
 * every key a distinct bare name) is a SHAPED record -- one block holding a 24-byte header that points at the
 * compiled key array, then the values alone, every one nil. The literal's puts then overwrite values in
 * place. The record becomes a general one only if a key is later added. */
/* A shaped record of COUNT keys (1 to JYT_JSON_INDEX_THRESHOLD - 1) whose key array KEYS outlives it, every value
 * nil. Compiled record literals and the runtime's own fixed-layout results (jyt_result_make) both build here. */
JYT_RT_INTERNAL JytJsonObject *jyt_json_shaped_new_uninit(const char *const *keys, uint32_t count) {
  jyt_rt_containers_ensure_ops();
  size_t bytes = JYT_JSON_SHAPED_VALUES_OFFSET + (size_t)count * sizeof(JytValue);
  JytJsonObject *object = (JytJsonObject *)jyt_region_carve_object(bytes);
  uint32_t region_flag = object ? JYT_JSON_SHAPED_REGION_FLAG : 0u;
  if (!object) {
    object = (JytJsonObject *)jyt_small_take(bytes);
    jyt_alloc_note_xmalloc(bytes);
  }
  object->refs = 1;
  object->count = (uint32_t)count;
  object->capacity = (uint32_t)count | JYT_JSON_SHAPED_FLAG | region_flag;
  object->shape_id = jyt_shaped_keys_shape_id(keys, count);
  object->entries = (JytJsonPair *)(void *)keys;
  return object;
}

JYT_RT_INTERNAL JytJsonObject *jyt_json_shaped_new(const char *const *keys, uint32_t count) {
  JytJsonObject *object = jyt_json_shaped_new_uninit(keys, count);
  JytValue *values = jyt_json_shaped_values(object);
  for (uint32_t i = 0; i < count; i++) values[i] = jyt_nil();
  return object;
}

static inline JytValue jyt_json_shaped_take_or_clone(JytValue *v, int take) {
  if (!v) return jyt_nil();
  if (__builtin_expect(v->kind == JYT_INT && !jyt_alloc_stats_enabled && !jyt_opt_profile_enabled, 1)) {
    JytValue iv = *v;
    iv.box_refs = 0;
    if (take) {
      unsigned int br = v->box_refs;
      if (br == 0u) jyt_box_cell_retire(v);
      else if (br < JYT_IMMORTAL_REFS32) jyt_llvm_release_value_ptr(v);
    }
    return iv;
  }
  if (!take) {
    JytValue cloned = jyt_value_clone(*v);
    cloned.box_refs = 0;
    return cloned;
  }
  if (__builtin_expect(!jyt_box_is_sole(v), 0)) {
    JytValue cloned = jyt_value_clone(*v);
    cloned.box_refs = 0;
    jyt_llvm_release_value_ptr(v);
    return cloned;
  }
  JytValue taken = *v;
  taken.box_refs = 0;
  jyt_box_cell_retire(v);
  return taken;
}

JytValue *jyt_llvm_json_record_seed_value(const char *const *keys, long count) {
  if (!keys || count <= 0 || (size_t)count >= JYT_JSON_INDEX_THRESHOLD) return jyt_llvm_json_object_literal_seed_value(count);
  return jyt_llvm_box_value(jyt_json_value_take(jyt_json_shaped_new(keys, (uint32_t)count)));
}

JytValue *jyt_llvm_small_record_seed_init(void *raw, const char *const *keys, long count) {
  jyt_rt_containers_ensure_ops();
  JytJsonObject *object = (JytJsonObject *)raw;
  size_t bytes = JYT_JSON_SHAPED_VALUES_OFFSET + (size_t)count * sizeof(JytValue);
  jyt_alloc_note_xmalloc(bytes);
  object->refs = 1;
  object->count = (uint32_t)count;
  object->capacity = (uint32_t)count | JYT_JSON_SHAPED_FLAG;
  object->shape_id = jyt_shaped_keys_shape_id(keys, (uint32_t)count);
  object->entries = (JytJsonPair *)(void *)keys;
  JytValue *values = jyt_json_shaped_values(object);
  for (uint32_t i = 0; i < (uint32_t)count; i++) values[i] = jyt_nil();
  return jyt_llvm_box_value(jyt_json_value_take(object));
}

__attribute__((noinline)) static JytValue jyt_json_shaped_take_or_clone_cold(JytValue *v, int take) {
  return jyt_json_shaped_take_or_clone(v, take);
}

static inline void jyt_json_shaped_store_zrc(JytValue *dst, JytValue *v, int take, void *slab, size_t slab_size) {
  if (__builtin_expect(v != NULL, 1)) {
    unsigned int br = v->box_refs;
    int fast_ok = (br >= JYT_IMMORTAL_REFS32) |
                  (take && br == 0u && slab != NULL &&
                   (uintptr_t)((const unsigned char *)v - (const unsigned char *)slab) < slab_size);
    if (__builtin_expect(fast_ok, 1)) {
      *dst = *v;
      dst->box_refs = 0;
      return;
    }
    if (take && br == 0u && v->kind == JYT_JSON && v->as.json_value != NULL &&
        (v->as.json_value->capacity & JYT_JSON_SHAPED_REGION_FLAG) != 0u &&
        (((uintptr_t)v ^ (uintptr_t)v->as.json_value) < JYT_REGION_CHUNK_BYTES)) {
      *dst = *v;
      dst->box_refs = 0;
      return;
    }
    *dst = jyt_json_shaped_take_or_clone_cold(v, take);
    return;
  }
  *dst = jyt_nil();
}

static inline JytValue jyt_json_shaped_take_or_clone_zrc(JytValue *v, int take, void *slab, size_t slab_size) {
  JytValue out;
  jyt_json_shaped_store_zrc(&out, v, take, slab, slab_size);
  return out;
}

__attribute__((noinline)) static JytValue *jyt_llvm_json_record_new_2_slow(const char *const *keys, JytValue *v0, JytValue *v1, int64_t take_mask) {
  JytJsonObject *object = jyt_json_shaped_new_uninit(keys, 2u);
  JytValue *values = jyt_json_shaped_values(object);
  values[0] = jyt_json_shaped_take_or_clone(v0, (take_mask & 1) != 0);
  values[1] = jyt_json_shaped_take_or_clone(v1, (take_mask & 2) != 0);
  return jyt_llvm_box_value(jyt_json_value_take(object));
}

JYT_ALWAYS_INLINE JytValue *jyt_llvm_json_record_new_2(const char *const *keys, JytValue *v0, JytValue *v1, int64_t take_mask) {
  const size_t obj_aligned = (JYT_JSON_SHAPED_VALUES_OFFSET + 2u * sizeof(JytValue) + 15u) & ~(size_t)15u;
  const size_t box_aligned = (sizeof(JytValue) + 15u) & ~(size_t)15u;
  void *slab = NULL;
  size_t slab_size = 0;
  unsigned char *raw = (unsigned char *)jyt_region_carve_zero_rc_bytes(obj_aligned + box_aligned, &slab, &slab_size);
  if (__builtin_expect(raw != NULL, 1)) {
    JytJsonObject *object = (JytJsonObject *)raw;
    JytValue *box = (JytValue *)(raw + obj_aligned);
    object->refs = 1;
    object->count = 2u;
    object->capacity = 2u | JYT_JSON_SHAPED_FLAG | JYT_JSON_SHAPED_REGION_FLAG;
    object->shape_id = jyt_shaped_keys_shape_id(keys, 2u);
    object->entries = (JytJsonPair *)(void *)keys;
    JytValue *values = jyt_json_shaped_values(object);
    jyt_json_shaped_store_zrc(&values[0], v0, (take_mask & 1) != 0, slab, slab_size);
    jyt_json_shaped_store_zrc(&values[1], v1, (take_mask & 2) != 0, slab, slab_size);
    box->kind = JYT_JSON;
    box->box_refs = 0;
    box->as.json_value = object;
    return box;
  }
  return jyt_llvm_json_record_new_2_slow(keys, v0, v1, take_mask);
}

__attribute__((noinline)) static JytValue *jyt_llvm_json_record_new_3_slow(const char *const *keys, JytValue *v0, JytValue *v1, JytValue *v2, int64_t take_mask) {
  JytJsonObject *object = jyt_json_shaped_new_uninit(keys, 3u);
  JytValue *values = jyt_json_shaped_values(object);
  values[0] = jyt_json_shaped_take_or_clone(v0, (take_mask & 1) != 0);
  values[1] = jyt_json_shaped_take_or_clone(v1, (take_mask & 2) != 0);
  values[2] = jyt_json_shaped_take_or_clone(v2, (take_mask & 4) != 0);
  return jyt_llvm_box_value(jyt_json_value_take(object));
}

JYT_ALWAYS_INLINE JytValue *jyt_llvm_json_record_new_3(const char *const *keys, JytValue *v0, JytValue *v1, JytValue *v2, int64_t take_mask) {
  const size_t obj_aligned = (JYT_JSON_SHAPED_VALUES_OFFSET + 3u * sizeof(JytValue) + 15u) & ~(size_t)15u;
  const size_t box_aligned = (sizeof(JytValue) + 15u) & ~(size_t)15u;
  void *slab = NULL;
  size_t slab_size = 0;
  unsigned char *raw = (unsigned char *)jyt_region_carve_zero_rc_bytes(obj_aligned + box_aligned, &slab, &slab_size);
  if (__builtin_expect(raw != NULL, 1)) {
    JytJsonObject *object = (JytJsonObject *)raw;
    JytValue *box = (JytValue *)(raw + obj_aligned);
    object->refs = 1;
    object->count = 3u;
    object->capacity = 3u | JYT_JSON_SHAPED_FLAG | JYT_JSON_SHAPED_REGION_FLAG;
    object->shape_id = jyt_shaped_keys_shape_id(keys, 3u);
    object->entries = (JytJsonPair *)(void *)keys;
    JytValue *values = jyt_json_shaped_values(object);
    jyt_json_shaped_store_zrc(&values[0], v0, (take_mask & 1) != 0, slab, slab_size);
    jyt_json_shaped_store_zrc(&values[1], v1, (take_mask & 2) != 0, slab, slab_size);
    jyt_json_shaped_store_zrc(&values[2], v2, (take_mask & 4) != 0, slab, slab_size);
    box->kind = JYT_JSON;
    box->box_refs = 0;
    box->as.json_value = object;
    return box;
  }
  return jyt_llvm_json_record_new_3_slow(keys, v0, v1, v2, take_mask);
}

__attribute__((noinline)) static JytValue *jyt_llvm_json_record_new_4_slow(const char *const *keys, JytValue *v0, JytValue *v1, JytValue *v2, JytValue *v3, int64_t take_mask) {
  JytJsonObject *object = jyt_json_shaped_new_uninit(keys, 4u);
  JytValue *values = jyt_json_shaped_values(object);
  values[0] = jyt_json_shaped_take_or_clone(v0, (take_mask & 1) != 0);
  values[1] = jyt_json_shaped_take_or_clone(v1, (take_mask & 2) != 0);
  values[2] = jyt_json_shaped_take_or_clone(v2, (take_mask & 4) != 0);
  values[3] = jyt_json_shaped_take_or_clone(v3, (take_mask & 8) != 0);
  return jyt_llvm_box_value(jyt_json_value_take(object));
}

JYT_ALWAYS_INLINE JytValue *jyt_llvm_json_record_new_4(const char *const *keys, JytValue *v0, JytValue *v1, JytValue *v2, JytValue *v3, int64_t take_mask) {
  const size_t obj_aligned = (JYT_JSON_SHAPED_VALUES_OFFSET + 4u * sizeof(JytValue) + 15u) & ~(size_t)15u;
  const size_t box_aligned = (sizeof(JytValue) + 15u) & ~(size_t)15u;
  void *slab = NULL;
  size_t slab_size = 0;
  unsigned char *raw = (unsigned char *)jyt_region_carve_zero_rc_bytes(obj_aligned + box_aligned, &slab, &slab_size);
  if (__builtin_expect(raw != NULL, 1)) {
    JytJsonObject *object = (JytJsonObject *)raw;
    JytValue *box = (JytValue *)(raw + obj_aligned);
    object->refs = 1;
    object->count = 4u;
    object->capacity = 4u | JYT_JSON_SHAPED_FLAG | JYT_JSON_SHAPED_REGION_FLAG;
    object->shape_id = jyt_shaped_keys_shape_id(keys, 4u);
    object->entries = (JytJsonPair *)(void *)keys;
    JytValue *values = jyt_json_shaped_values(object);
    jyt_json_shaped_store_zrc(&values[0], v0, (take_mask & 1) != 0, slab, slab_size);
    jyt_json_shaped_store_zrc(&values[1], v1, (take_mask & 2) != 0, slab, slab_size);
    jyt_json_shaped_store_zrc(&values[2], v2, (take_mask & 4) != 0, slab, slab_size);
    jyt_json_shaped_store_zrc(&values[3], v3, (take_mask & 8) != 0, slab, slab_size);
    box->kind = JYT_JSON;
    box->box_refs = 0;
    box->as.json_value = object;
    return box;
  }
  return jyt_llvm_json_record_new_4_slow(keys, v0, v1, v2, v3, take_mask);
}

static inline uint32_t jyt_shaped_keys_shape_id_ic(const char *const *keys, uint32_t count, _Atomic uint32_t *shape_ic) {
  uint32_t sid = atomic_load_explicit(shape_ic, memory_order_relaxed);
  if (__builtin_expect(sid != 0u, 1)) return sid;
  sid = jyt_shaped_keys_shape_id(keys, count);
  atomic_store_explicit(shape_ic, sid, memory_order_relaxed);
  return sid;
}

JYT_ALWAYS_INLINE JytValue *jyt_llvm_json_record_new_2_ic(
    const char *const *keys, _Atomic uint32_t *shape_ic, JytValue *v0, JytValue *v1, int64_t take_mask) {
  const size_t obj_aligned = (JYT_JSON_SHAPED_VALUES_OFFSET + 2u * sizeof(JytValue) + 15u) & ~(size_t)15u;
  const size_t box_aligned = (sizeof(JytValue) + 15u) & ~(size_t)15u;
  void *slab = NULL;
  size_t slab_size = 0;
  unsigned char *raw = (unsigned char *)jyt_region_carve_zero_rc_bytes(obj_aligned + box_aligned, &slab, &slab_size);
  if (__builtin_expect(raw != NULL, 1)) {
    JytJsonObject *object = (JytJsonObject *)raw;
    JytValue *box = (JytValue *)(raw + obj_aligned);
    object->refs = 1;
    object->count = 2u;
    object->capacity = 2u | JYT_JSON_SHAPED_FLAG | JYT_JSON_SHAPED_REGION_FLAG;
    object->shape_id = jyt_shaped_keys_shape_id_ic(keys, 2u, shape_ic);
    object->entries = (JytJsonPair *)(void *)keys;
    JytValue *values = jyt_json_shaped_values(object);
    jyt_json_shaped_store_zrc(&values[0], v0, (take_mask & 1) != 0, slab, slab_size);
    jyt_json_shaped_store_zrc(&values[1], v1, (take_mask & 2) != 0, slab, slab_size);
    box->kind = JYT_JSON;
    box->box_refs = 0;
    box->as.json_value = object;
    return box;
  }
  return jyt_llvm_json_record_new_2_slow(keys, v0, v1, take_mask);
}

JytValue *jyt_llvm_json_record_new_2_small_ic(
    void *raw, const char *const *keys, _Atomic uint32_t *shape_ic, JytValue *v0, JytValue *v1, int64_t take_mask) {
  jyt_rt_containers_ensure_ops();
  JytJsonObject *object = (JytJsonObject *)raw;
  size_t bytes = JYT_JSON_SHAPED_VALUES_OFFSET + 2u * sizeof(JytValue);
  jyt_alloc_note_xmalloc(bytes);
  object->refs = 1;
  object->count = 2u;
  object->capacity = 2u | JYT_JSON_SHAPED_FLAG;
  object->shape_id = jyt_shaped_keys_shape_id_ic(keys, 2u, shape_ic);
  object->entries = (JytJsonPair *)(void *)keys;
  JytValue *values = jyt_json_shaped_values(object);
  values[0] = jyt_json_shaped_take_or_clone(v0, (take_mask & 1) != 0);
  values[1] = jyt_json_shaped_take_or_clone(v1, (take_mask & 2) != 0);
  return jyt_llvm_box_value(jyt_json_value_take(object));
}

JYT_ALWAYS_INLINE JytValue *jyt_llvm_json_record_new_2_reg(
    void *arena, const char *const *keys, _Atomic uint32_t *shape_ic, JytValue *v0, JytValue *v1, int64_t take_mask) {
  const size_t obj_aligned = (JYT_JSON_SHAPED_VALUES_OFFSET + 2u * sizeof(JytValue) + 15u) & ~(size_t)15u;
  const size_t box_aligned = (sizeof(JytValue) + 15u) & ~(size_t)15u;
  void *slab = NULL;
  size_t slab_size = 0;
  unsigned char *raw = (unsigned char *)jyt_region_carve_arena_zrc(arena, obj_aligned + box_aligned, &slab, &slab_size);
  if (__builtin_expect(raw != NULL, 1)) {
    JytJsonObject *object = (JytJsonObject *)raw;
    JytValue *box = (JytValue *)(raw + obj_aligned);
    object->refs = 1;
    object->count = 2u;
    object->capacity = 2u | JYT_JSON_SHAPED_FLAG | JYT_JSON_SHAPED_REGION_FLAG;
    object->shape_id = jyt_shaped_keys_shape_id_ic(keys, 2u, shape_ic);
    object->entries = (JytJsonPair *)(void *)keys;
    JytValue *values = jyt_json_shaped_values(object);
    jyt_json_shaped_store_zrc(&values[0], v0, (take_mask & 1) != 0, slab, slab_size);
    jyt_json_shaped_store_zrc(&values[1], v1, (take_mask & 2) != 0, slab, slab_size);
    box->kind = JYT_JSON;
    box->box_refs = 0;
    box->as.json_value = object;
    return box;
  }
  return jyt_llvm_json_record_new_2_slow(keys, v0, v1, take_mask);
}

JYT_ALWAYS_INLINE JytValue *jyt_llvm_json_record_new_3_reg(
    void *arena, const char *const *keys, _Atomic uint32_t *shape_ic, JytValue *v0, JytValue *v1, JytValue *v2, int64_t take_mask) {
  const size_t obj_aligned = (JYT_JSON_SHAPED_VALUES_OFFSET + 3u * sizeof(JytValue) + 15u) & ~(size_t)15u;
  const size_t box_aligned = (sizeof(JytValue) + 15u) & ~(size_t)15u;
  void *slab = NULL;
  size_t slab_size = 0;
  unsigned char *raw = (unsigned char *)jyt_region_carve_arena_zrc(arena, obj_aligned + box_aligned, &slab, &slab_size);
  if (__builtin_expect(raw != NULL, 1)) {
    JytJsonObject *object = (JytJsonObject *)raw;
    JytValue *box = (JytValue *)(raw + obj_aligned);
    object->refs = 1;
    object->count = 3u;
    object->capacity = 3u | JYT_JSON_SHAPED_FLAG | JYT_JSON_SHAPED_REGION_FLAG;
    object->shape_id = jyt_shaped_keys_shape_id_ic(keys, 3u, shape_ic);
    object->entries = (JytJsonPair *)(void *)keys;
    JytValue *values = jyt_json_shaped_values(object);
    jyt_json_shaped_store_zrc(&values[0], v0, (take_mask & 1) != 0, slab, slab_size);
    jyt_json_shaped_store_zrc(&values[1], v1, (take_mask & 2) != 0, slab, slab_size);
    jyt_json_shaped_store_zrc(&values[2], v2, (take_mask & 4) != 0, slab, slab_size);
    box->kind = JYT_JSON;
    box->box_refs = 0;
    box->as.json_value = object;
    return box;
  }
  return jyt_llvm_json_record_new_3_slow(keys, v0, v1, v2, take_mask);
}

JYT_ALWAYS_INLINE JytValue *jyt_llvm_json_record_new_4_reg(
    void *arena, const char *const *keys, _Atomic uint32_t *shape_ic, JytValue *v0, JytValue *v1, JytValue *v2, JytValue *v3, int64_t take_mask) {
  const size_t obj_aligned = (JYT_JSON_SHAPED_VALUES_OFFSET + 4u * sizeof(JytValue) + 15u) & ~(size_t)15u;
  const size_t box_aligned = (sizeof(JytValue) + 15u) & ~(size_t)15u;
  void *slab = NULL;
  size_t slab_size = 0;
  unsigned char *raw = (unsigned char *)jyt_region_carve_arena_zrc(arena, obj_aligned + box_aligned, &slab, &slab_size);
  if (__builtin_expect(raw != NULL, 1)) {
    JytJsonObject *object = (JytJsonObject *)raw;
    JytValue *box = (JytValue *)(raw + obj_aligned);
    object->refs = 1;
    object->count = 4u;
    object->capacity = 4u | JYT_JSON_SHAPED_FLAG | JYT_JSON_SHAPED_REGION_FLAG;
    object->shape_id = jyt_shaped_keys_shape_id_ic(keys, 4u, shape_ic);
    object->entries = (JytJsonPair *)(void *)keys;
    JytValue *values = jyt_json_shaped_values(object);
    jyt_json_shaped_store_zrc(&values[0], v0, (take_mask & 1) != 0, slab, slab_size);
    jyt_json_shaped_store_zrc(&values[1], v1, (take_mask & 2) != 0, slab, slab_size);
    jyt_json_shaped_store_zrc(&values[2], v2, (take_mask & 4) != 0, slab, slab_size);
    jyt_json_shaped_store_zrc(&values[3], v3, (take_mask & 8) != 0, slab, slab_size);
    box->kind = JYT_JSON;
    box->box_refs = 0;
    box->as.json_value = object;
    return box;
  }
  return jyt_llvm_json_record_new_4_slow(keys, v0, v1, v2, v3, take_mask);
}

JYT_ALWAYS_INLINE JytValue *jyt_llvm_json_record_new_3_ic(
    const char *const *keys, _Atomic uint32_t *shape_ic, JytValue *v0, JytValue *v1, JytValue *v2, int64_t take_mask) {
  const size_t obj_aligned = (JYT_JSON_SHAPED_VALUES_OFFSET + 3u * sizeof(JytValue) + 15u) & ~(size_t)15u;
  const size_t box_aligned = (sizeof(JytValue) + 15u) & ~(size_t)15u;
  void *slab = NULL;
  size_t slab_size = 0;
  unsigned char *raw = (unsigned char *)jyt_region_carve_zero_rc_bytes(obj_aligned + box_aligned, &slab, &slab_size);
  if (__builtin_expect(raw != NULL, 1)) {
    JytJsonObject *object = (JytJsonObject *)raw;
    JytValue *box = (JytValue *)(raw + obj_aligned);
    object->refs = 1;
    object->count = 3u;
    object->capacity = 3u | JYT_JSON_SHAPED_FLAG | JYT_JSON_SHAPED_REGION_FLAG;
    object->shape_id = jyt_shaped_keys_shape_id_ic(keys, 3u, shape_ic);
    object->entries = (JytJsonPair *)(void *)keys;
    JytValue *values = jyt_json_shaped_values(object);
    jyt_json_shaped_store_zrc(&values[0], v0, (take_mask & 1) != 0, slab, slab_size);
    jyt_json_shaped_store_zrc(&values[1], v1, (take_mask & 2) != 0, slab, slab_size);
    jyt_json_shaped_store_zrc(&values[2], v2, (take_mask & 4) != 0, slab, slab_size);
    box->kind = JYT_JSON;
    box->box_refs = 0;
    box->as.json_value = object;
    return box;
  }
  return jyt_llvm_json_record_new_3_slow(keys, v0, v1, v2, take_mask);
}

JYT_ALWAYS_INLINE JytValue *jyt_llvm_json_record_new_4_ic(
    const char *const *keys, _Atomic uint32_t *shape_ic, JytValue *v0, JytValue *v1, JytValue *v2, JytValue *v3, int64_t take_mask) {
  const size_t obj_aligned = (JYT_JSON_SHAPED_VALUES_OFFSET + 4u * sizeof(JytValue) + 15u) & ~(size_t)15u;
  const size_t box_aligned = (sizeof(JytValue) + 15u) & ~(size_t)15u;
  void *slab = NULL;
  size_t slab_size = 0;
  unsigned char *raw = (unsigned char *)jyt_region_carve_zero_rc_bytes(obj_aligned + box_aligned, &slab, &slab_size);
  if (__builtin_expect(raw != NULL, 1)) {
    JytJsonObject *object = (JytJsonObject *)raw;
    JytValue *box = (JytValue *)(raw + obj_aligned);
    object->refs = 1;
    object->count = 4u;
    object->capacity = 4u | JYT_JSON_SHAPED_FLAG | JYT_JSON_SHAPED_REGION_FLAG;
    object->shape_id = jyt_shaped_keys_shape_id_ic(keys, 4u, shape_ic);
    object->entries = (JytJsonPair *)(void *)keys;
    JytValue *values = jyt_json_shaped_values(object);
    jyt_json_shaped_store_zrc(&values[0], v0, (take_mask & 1) != 0, slab, slab_size);
    jyt_json_shaped_store_zrc(&values[1], v1, (take_mask & 2) != 0, slab, slab_size);
    jyt_json_shaped_store_zrc(&values[2], v2, (take_mask & 4) != 0, slab, slab_size);
    jyt_json_shaped_store_zrc(&values[3], v3, (take_mask & 8) != 0, slab, slab_size);
    box->kind = JYT_JSON;
    box->box_refs = 0;
    box->as.json_value = object;
    return box;
  }
  return jyt_llvm_json_record_new_4_slow(keys, v0, v1, v2, v3, take_mask);
}

/* =========================================================================
 * L-PRF-15 Option A: Escaping Unboxed Flat Fixed-Slot Record constructors
 * ========================================================================= */
static inline void jyt_flat_zero_value_slots(JytJsonObject *object, const JytFlatRecordDesc *desc) {
  if ((desc->flags & 1u) == 0u) return;
  for (uint32_t i = 0; i < desc->count; i++) {
    if (desc->slot_kinds[i] == JYT_FLAT_SLOT_VALUE) {
      JytValue *sv = (JytValue *)(void *)((unsigned char *)object + desc->offsets[i]);
      *sv = jyt_nil();
    }
  }
}

JytValue *jyt_llvm_flat_record_new_box(JytFlatRecordDesc *desc, JytJsonObject **out_obj) {
  jyt_rt_containers_ensure_ops();
  jyt_flat_desc_ensure_ids(desc);
  size_t bytes = (size_t)desc->total_bytes;
  const size_t obj_aligned = (bytes + 15u) & ~(size_t)15u;
  const size_t box_aligned = (sizeof(JytValue) + 15u) & ~(size_t)15u;
  void *slab = NULL;
  size_t slab_size = 0;
  unsigned char *raw = (unsigned char *)jyt_region_carve_zero_rc_bytes(obj_aligned + box_aligned, &slab, &slab_size);
  if (__builtin_expect(raw != NULL, 1)) {
    JytJsonObject *object = (JytJsonObject *)raw;
    JytValue *box = (JytValue *)(raw + obj_aligned);
    object->refs = 1u;
    object->count = desc->count;
    object->capacity = desc->count | JYT_JSON_FLAT_FLAG | JYT_JSON_SHAPED_REGION_FLAG;
    object->shape_id = __atomic_load_n(&desc->shape_id, __ATOMIC_RELAXED);
    object->entries = (JytJsonPair *)(void *)desc;
    jyt_flat_zero_value_slots(object, desc);
    box->kind = JYT_JSON;
    box->box_refs = 0u;
    box->as.json_value = object;
    if (out_obj) *out_obj = object;
    return box;
  }
  JytJsonObject *object = (JytJsonObject *)jyt_region_carve_object(bytes);
  uint32_t region_flag = object ? JYT_JSON_SHAPED_REGION_FLAG : 0u;
  if (!object) {
    object = (JytJsonObject *)jyt_small_take(bytes);
    jyt_alloc_note_xmalloc(bytes);
  }
  object->refs = 1u;
  object->count = desc->count;
  object->capacity = desc->count | JYT_JSON_FLAT_FLAG | region_flag;
  object->shape_id = __atomic_load_n(&desc->shape_id, __ATOMIC_RELAXED);
  object->entries = (JytJsonPair *)(void *)desc;
  jyt_flat_zero_value_slots(object, desc);
  if (out_obj) *out_obj = object;
  return jyt_llvm_box_value(jyt_json_value_take(object));
}

JytValue *jyt_llvm_flat_record_new_box_reg(void *arena_ptr, JytFlatRecordDesc *desc, JytJsonObject **out_obj) {
  jyt_rt_containers_ensure_ops();
  jyt_flat_desc_ensure_ids(desc);
  size_t bytes = (size_t)desc->total_bytes;
  const size_t obj_aligned = (bytes + 15u) & ~(size_t)15u;
  const size_t box_aligned = (sizeof(JytValue) + 15u) & ~(size_t)15u;
  void *slab = NULL;
  size_t slab_size = 0;
  unsigned char *raw = (unsigned char *)jyt_region_carve_arena_zrc(arena_ptr, obj_aligned + box_aligned, &slab, &slab_size);
  if (__builtin_expect(raw != NULL, 1)) {
    JytJsonObject *object = (JytJsonObject *)raw;
    JytValue *box = (JytValue *)(raw + obj_aligned);
    object->refs = 1u;
    object->count = desc->count;
    object->capacity = desc->count | JYT_JSON_FLAT_FLAG | JYT_JSON_SHAPED_REGION_FLAG;
    object->shape_id = __atomic_load_n(&desc->shape_id, __ATOMIC_RELAXED);
    object->entries = (JytJsonPair *)(void *)desc;
    jyt_flat_zero_value_slots(object, desc);
    box->kind = JYT_JSON;
    box->box_refs = 0u;
    box->as.json_value = object;
    if (out_obj) *out_obj = object;
    return box;
  }
  return jyt_llvm_flat_record_new_box(desc, out_obj);
}

void jyt_llvm_flat_slot_store_value(JytValue *dst_slot, JytValue *val_box, int64_t take) {
  if (!dst_slot) return;
  *dst_slot = jyt_value_for_storage(jyt_json_shaped_take_or_clone(val_box, take != 0));
}

void jyt_llvm_flat_slot_store_str16(JytValue *dst_slot, const JytStr *str_val, int64_t take) {
  if (!dst_slot) return;
  if (!str_val) { *dst_slot = jyt_nil(); return; }
  JytStr s = take ? *str_val : jyt_str_to_owned(str_val);
  if (take && jyt_str_class(&s) == JYT_STR_BORROWED) s = jyt_str_to_owned(&s);
  *dst_slot = jyt_string_from_str_owned(s);
}

/* A `nil` field: the same store as put_key_value_owned_take with a nil box, without allocating the box. */

/* An Int field: the same in-place overwrite as put_key_value_owned_take when the record is uniquely owned and
 * already holds this key, so an i64 store is never slower than storing a boxed Int. */
JytValue *jyt_llvm_json_put_key_i64_owned(JytValue *object, const char *key, long value) {
  if (!object) return jyt_llvm_box_value(jyt_nil());
  object = jyt_box_cow_unshare(object);
  JytValue *slot = jyt_json_owned_overwrite_slot(object, key);
  if (slot) {
    if (!jyt_json_object_is_shaped(object->as.json_value)) jyt_json_owned_overwrite_count();
    jyt_json_owned_overwrite(slot, jyt_int(value));
    return object;
  }
  jyt_box_assert_sole(object, __func__);
  jyt_box_store(object, jyt_json_put_key_owned_static(*object, key ? key : "", jyt_int(value)));
  return object;
}

JytValue *jyt_llvm_json_put_key_f64_owned(JytValue *object, const char *key, double value) {
  if (!object) return jyt_llvm_box_value(jyt_nil());
  JytValue fv = jyt_float(value);
  object = jyt_box_cow_unshare(object);
  JytValue *slot = jyt_json_owned_overwrite_slot(object, key);
  if (slot) {
    if (!jyt_json_object_is_shaped(object->as.json_value)) jyt_json_owned_overwrite_count();
    jyt_json_owned_overwrite(slot, fv);
    return object;
  }
  jyt_box_assert_sole(object, __func__);
  jyt_box_store(object, jyt_json_put_key_owned_static(*object, key ? key : "", fv));
  return object;
}

JytValue *jyt_llvm_json_put_key_bool_owned(JytValue *object, const char *key, int64_t value) {
  if (!object) return jyt_llvm_box_value(jyt_nil());
  JytValue bv = jyt_bool(value != 0);
  object = jyt_box_cow_unshare(object);
  JytValue *slot = jyt_json_owned_overwrite_slot(object, key);
  if (slot) {
    if (!jyt_json_object_is_shaped(object->as.json_value)) jyt_json_owned_overwrite_count();
    jyt_json_owned_overwrite(slot, bv);
    return object;
  }
  jyt_box_assert_sole(object, __func__);
  jyt_box_store(object, jyt_json_put_key_owned_static(*object, key ? key : "", bv));
  return object;
}

JytValue *jyt_llvm_json_put_key_str_owned(JytValue *object, const char *key, const JytStr *value) {
  if (!object || !value) return jyt_llvm_box_value(jyt_nil());
  object = jyt_box_cow_unshare(object);
  JytValue sv = {0};
  jyt_value_set_str_consume(&sv, jyt_str_to_owned(value));
  JytValue *slot = jyt_json_owned_overwrite_slot(object, key);
  if (slot) {
    if (!jyt_json_object_is_shaped(object->as.json_value)) jyt_json_owned_overwrite_count();
    jyt_json_owned_overwrite(slot, sv);
    return object;
  }
  jyt_box_assert_sole(object, __func__);
  jyt_box_store(object, jyt_json_put_key_owned_static(*object, key ? key : "", sv));
  return object;
}

__attribute__((noinline)) static JytValue *jyt_llvm_json_put_key_value_owned_take_slow(JytValue *object, const char *key, JytValue *value) {
  if (!object || !value) return jyt_llvm_box_value(jyt_nil());
  if (value == object) {
    JytValue cloned = jyt_value_clone(*value);
    cloned.box_refs = 0;
    object = jyt_box_cow_unshare(object);
    jyt_box_assert_sole(object, __func__);
    if (object != value) jyt_llvm_release_value_ptr(value);
    jyt_box_store(object, jyt_json_put_key_owned_static(*object, key ? key : "", cloned));
    return object;
  }
  object = jyt_box_cow_unshare(object);
  JytValue *slot = jyt_json_owned_overwrite_slot(object, key);
  if (!jyt_box_is_sole(value)) {
    JytValue cloned = jyt_value_clone(*value);
    cloned.box_refs = 0;
    jyt_llvm_release_value_ptr(value);
    if (slot) {
      if (!jyt_json_object_is_shaped(object->as.json_value)) jyt_json_owned_overwrite_count();
      jyt_json_owned_overwrite(slot, cloned);
      return object;
    }
    jyt_box_assert_sole(object, __func__);
    jyt_box_store(object, jyt_json_put_key_owned_static(*object, key ? key : "", cloned));
    return object;
  }
  JytValue taken = *value;
  if (slot) {
    if (!jyt_json_object_is_shaped(object->as.json_value)) jyt_json_owned_overwrite_count();
    jyt_box_cell_retire(value);
    jyt_json_owned_overwrite(slot, taken);
    return object;
  }
  jyt_box_store(value, jyt_nil());
  jyt_box_assert_sole(object, __func__);
  JytValue updated = jyt_json_put_key_owned_static(*object, key ? key : "", taken);
  jyt_box_cell_retire(value);
  jyt_box_store(object, updated);
  return object;
}

JYT_ALWAYS_INLINE JytValue *jyt_llvm_json_put_key_value_owned_take(JytValue *object, const char *key, JytValue *value) {
  if (__builtin_expect(object && value && value != object && jyt_box_is_sole(object), 1)) {
    JYT_VALUE_SEMANTICS_VIOLATION_SITE(value);
    unsigned int vrefs = value->box_refs;
    if (__builtin_expect(vrefs == 0u || (vrefs >= JYT_IMMORTAL_REFS32 && value->kind == JYT_INT), 1)) {
      JytValue *slot = jyt_json_owned_overwrite_slot(object, key);
      if (__builtin_expect(slot != NULL, 1)) {
        JytValue taken = *value;
        taken.box_refs = 0u;
        if (!jyt_json_object_is_shaped(object->as.json_value)) jyt_json_owned_overwrite_count();
        if (vrefs == 0u) jyt_box_cell_retire(value);
        jyt_json_owned_overwrite(slot, taken);
        return object;
      }
    }
  }
  return jyt_llvm_json_put_key_value_owned_take_slow(object, key, value);
}

/* The key operand a boxed put hands jyt_json_put_owned. A String key is passed as a borrowed view: the put
 * reads its bytes for the lookup and copies them only when it adds an entry,
 * and releasing a view does nothing, so the copy a clone would make is never needed. Any
 * other kind is cloned, because an array store reads the key as a value. */
static inline JytValue jyt_json_put_key_operand(const JytValue *key) {
  if (key->kind != JYT_STRING) return jyt_value_clone(*key);
#ifdef JYT_VALUE_LAYOUT_COMPACT16
  return jyt_value_clone(*key);
#else
  JytValue view = *key;
  view.as.str = jyt_str_borrow_bytes(jyt_string_value_data(key), jyt_string_value_length(key));
  return view;
#endif
}

/* Only the collection is moved; key and value keep the sibling's clones and the value's violation site. */

/* A map keyed by a raw String (the caller's borrowed char *): the generic put's object arm with the key
 * viewed instead of boxed. The text is copied only when the key is new (jyt_json_object_set_take copies on
 * insert and overwrites an existing key in place), and the same counter is bumped, so a program observes
 * nothing but the missing box. Every other receiver kind takes the generic put, which raises its error. */
/* The in-place twin of jyt_llvm_json_put_cstr_i64_take_collection, licensed by MIR's `; reuse` fact (the slot's box
 * is sole-owned): the map is updated through the caller's box and that same box is returned, so a release-then-
 * store around this call is a use-after-free. The payload keeps its copy-on-write check in the put. */

/* Spec 1292 runtime-typed put: jyt_json_put dispatches on receiver kind and key runtime type, FAIL-CLOSED with no default arm; the collection and value are cloned for put_owned, the key passed as jyt_json_put_key_operand says. */
JytValue *jyt_llvm_json_put_value(JytValue *collection, JytValue *key, JytValue *value) {
  if (!collection || !key || !value) return jyt_llvm_box_value(jyt_nil());
  JYT_VALUE_SEMANTICS_VIOLATION_SITE(collection);  /* falsification-site put_value */
  JYT_VALUE_SEMANTICS_VIOLATION_SITE(value);  /* falsification-site reverse-reachability -- the clone that copies a value INTO a structure */
  JytValue receiver = *collection;
  JytValue position = *key;
  JytValue incoming = jyt_nil(), field_key = jyt_nil(), field = jyt_nil();
  void *slots[] = {&incoming, &field_key, &field};
  JytFrameCleanup frame;
  jyt_frame_cleanup_push(&frame, slots, "VVV", 3);
  incoming = jyt_value_clone(receiver);
  field_key = jyt_json_put_key_operand(&position);
  /* Storage requires an explicit owned promotion for compiler-node fields;
   * borrowing the call operand must not erase that separate restriction. */
  field = jyt_value_clone(*value);
  /* Transfer all three credits to the existing guarded consuming owner.
   * The original boxed arguments remain borrowed and may alias each other. */
  jyt_frame_cleanup_pop(&frame);
  return jyt_llvm_box_value(jyt_json_put_owned(incoming, field_key, field));
}

/* In-place boxed-key twin of jyt_llvm_json_put_value (in-place map-merge path): mutates the collection
   THROUGH the caller's box and returns that pointer -- NO collection clone -- so a `put(consumed_param, k, v)`
   rebuild in a `; consume` callee reuses the map in place. Licensed by the caller's move/ownarg authorization
   (the release obligation entered here); key and value are borrowed args, so both are cloned (never a _take).
   jyt_json_put_owned COW-handles a shared backing; a release-then-store around this call is a use-after-free. */
static inline int jyt_value_kind_is_immediate(JytKind k) {
  return k == JYT_NIL || k == JYT_INT || k == JYT_BOOL || k == JYT_FLOAT;
}

JytValue *jyt_llvm_json_put_value_owned(JytValue *collection, JytValue *key, JytValue *value) {
  if (!collection || !key || !value) {
    jyt_llvm_release_value_ptr(collection);
    return jyt_llvm_box_value(jyt_nil());
  }
  if (collection->box_refs || collection == key || collection == value) {
    JytValue *result = jyt_llvm_json_put_value(collection, key, value);
    jyt_llvm_release_value_ptr(collection);
    return result;
  }
  JYT_VALUE_SEMANTICS_VIOLATION_SITE(value);  /* falsification-site reverse-reachability -- value stored into the accumulator */
  jyt_box_assert_sole(collection, __func__);
  if (!jyt_rc_assert_enabled && collection->kind == JYT_JSON && collection->as.json_value &&
      key->kind == JYT_STRING) {
    JytJsonObject *obj = collection->as.json_value;
    const char *kdata = jyt_string_value_data(key);
    size_t klen = jyt_string_value_length(key);
    if ((klen == 0 || kdata[0] != JYT_MAP_INT_KEY_MARK) && !jyt_json_object_is_flat(obj) && jyt_rc_object_is_unique(obj)) {
      JytValue *existing = jyt_json_find_value_range(obj, kdata ? kdata : "", klen);
      if (existing) {
        JytValue cloned = jyt_value_for_storage(jyt_value_clone(*value));
        jyt_alloc_count(JYT_SHARD_JSON_PUTS);
        (void)jyt_rc_write_decision(1);
        jyt_value_release(*existing);
        *existing = cloned;
        return collection;
      }
    }
  } else if (collection->kind == JYT_ARRAY && collection->as.array_value && key->kind == JYT_INT) {
    JytJsonArray *arr = collection->as.array_value;
    long idx_raw = key->as.int_value;
    if ((uint64_t)idx_raw < (uint64_t)arr->count && jyt_rc_array_is_unique(arr)) {
      size_t idx = (size_t)idx_raw;
      JytArrayRepr repr = jyt_json_array_repr(arr);
      if (repr == JYT_ARRAY_REPR_BOXED && arr->storage.items) {
        JYT_RC_ASSERT_LIVE("json_array", "jyt_json_array_set_take", arr);
        jyt_rc_assert_acyclic(arr, *value, "jyt_json_array_set_take");
        JytValue nv = jyt_value_kind_is_immediate(value->kind)
                          ? *value
                          : jyt_value_for_storage(jyt_value_clone(*value));
        nv.box_refs = 0;
        jyt_alloc_count(JYT_SHARD_JSON_PUTS);
        (void)jyt_rc_write_decision(1);
        JytValue old = arr->storage.items[idx];
        arr->storage.items[idx] = nv;
        if (!jyt_value_kind_is_immediate(old.kind)) jyt_value_release(old);
        return collection;
      }
      if (repr == JYT_ARRAY_REPR_I64 && value->kind == JYT_INT) {
        JYT_RC_ASSERT_LIVE("json_array", "jyt_json_array_set_i64", arr);
        jyt_alloc_count(JYT_SHARD_JSON_PUTS);
        (void)jyt_rc_write_decision(1);
        arr->storage.i64_items[idx] = (int64_t)value->as.int_value;
        return collection;
      }
      if (repr == JYT_ARRAY_REPR_F64 && value->kind == JYT_FLOAT) {
        JYT_RC_ASSERT_LIVE("json_array", "jyt_json_array_set_f64", arr);
        jyt_alloc_count(JYT_SHARD_JSON_PUTS);
        (void)jyt_rc_write_decision(1);
        arr->storage.f64_items[idx] = value->as.float_value;
        return collection;
      }
      if (repr == JYT_ARRAY_REPR_BOOL && value->kind == JYT_BOOL) {
        JYT_RC_ASSERT_LIVE("json_array", "jyt_json_array_set_bool", arr);
        jyt_alloc_count(JYT_SHARD_JSON_PUTS);
        (void)jyt_rc_write_decision(1);
        arr->storage.bool_items[idx] = value->as.bool_value ? 1u : 0u;
        return collection;
      }
    }
  }
  /* Snapshot aliases before transferring the prefix payload to its guarded callee. */
  JytValue field = jyt_value_clone(*value);
  JytValue field_key = jyt_json_put_key_operand(key);
  JytValue incoming = *collection;
  jyt_box_store(collection, jyt_nil());
  jyt_box_store(collection, jyt_json_put_owned(incoming, field_key, field));
  return collection;
}

/* Raw-String-key twin of jyt_llvm_json_put_value_owned, with the same licence and the same in-place store
   through the caller's box. The key is a raw String the caller still owns: it is VIEWED for the lookup and
   copied only when the put inserts a new entry (jyt_json_object_set_take_keyed copies a key it adds), so
   updating an existing entry copies no key text. Boxing the key first copied it on every put. */

/* Mutates through the caller's box (licensed by heyc_llvm_inplace_acc_licensed) and returns that pointer -- a release-then-store around this call is a use-after-free. */

/* The five push helpers stay on jyt_json_push: it appends in place with no hidden clone; the loop-carried non-literal append's ABI clone is out of scope here. */
JytValue *jyt_llvm_json_push_i64(JytValue *collection, long value) {
  if (!collection) return jyt_llvm_box_value(jyt_nil());
  JYT_VALUE_SEMANTICS_VIOLATION_SITE(collection);  /* falsification-site push */
  return jyt_llvm_box_value(jyt_json_push(jyt_value_clone(*collection), jyt_int(value)));
}

JytValue *jyt_llvm_json_push_value(JytValue *collection, JytValue *value) {
  if (!collection || !value) return jyt_llvm_box_value(jyt_nil());
  JYT_VALUE_SEMANTICS_VIOLATION_SITE(collection);  /* falsification-site push */
  JYT_VALUE_SEMANTICS_VIOLATION_SITE(value);  /* falsification-site reverse-reachability -- the clone that copies a value INTO an array */
  return jyt_llvm_box_value(jyt_json_push(jyt_value_clone(*collection), jyt_value_clone(*value)));
}

/* jyt_json_push already appends in place; dropping the shim's clone de-quadratifies array literals, and its error path releases the collection and returns nil. */

JytValue *jyt_llvm_json_push_i64_owned(JytValue *collection, long value) {
  if (!collection || collection->box_refs) {
    JytValue *result = jyt_llvm_json_push_i64(collection, value);
    jyt_llvm_release_value_ptr(collection);
    return result;
  }
  jyt_box_assert_sole(collection, __func__);
  JytValue incoming = *collection;
  jyt_box_store(collection, jyt_nil());
  jyt_box_store(collection, jyt_json_push(incoming, jyt_int(value)));
  return collection;
}

JytValue *jyt_llvm_json_push_value_owned(JytValue *collection, JytValue *value) {
  if (!collection || !value) {
    jyt_llvm_release_value_ptr(collection);
    return jyt_llvm_box_value(jyt_nil());
  }
  if (collection->box_refs || collection == value) {
    JytValue *result = jyt_llvm_json_push_value(collection, value);
    jyt_llvm_release_value_ptr(collection);
    return result;
  }
  JYT_VALUE_SEMANTICS_VIOLATION_SITE(value);  /* falsification-site reverse-reachability -- array literal element stored into a transient accumulator */
  jyt_box_assert_sole(collection, __func__);
  JytValue field = jyt_value_clone(*value);
  JytValue incoming = *collection;
  jyt_box_store(collection, jyt_nil());
  jyt_box_store(collection, jyt_json_push(incoming, field));
  return collection;
}

/* Persistent source updates transfer one box credit, not a claim that its
 * shell/backing is unique. Keep the caller's shadow live through these calls.
 * On failure the borrowed fallback has not consumed that credit. On success
 * it is retired exactly once; sole shells use the existing guarded COW owner.
 * Aggregate prefix callers retain their narrower, unchanged _owned contract. */
JytValue *jyt_llvm_json_push_value_take_receiver(JytValue *collection, JytValue *value) {
  if (!collection || !value || collection->box_refs || collection == value) {
    JytValue *result = jyt_llvm_json_push_value(collection, value);
    jyt_llvm_release_value_ptr(collection);
    return result;
  }
  return jyt_llvm_json_push_value_owned(collection, value);
}

JytValue *jyt_llvm_json_put_value_take_receiver(JytValue *collection, JytValue *key, JytValue *value) {
  if (__builtin_expect(collection != NULL && key != NULL && value != NULL &&
                       collection->box_refs == 0 && collection != key && collection != value, 1)) {
    if (collection->kind == JYT_JSON && collection->as.json_value != NULL && key->kind == JYT_STRING) {
      const char *kdata = jyt_string_value_data(key);
      size_t klen = jyt_string_value_length(key);
      JytJsonObject *obj = collection->as.json_value;
      int unique = __builtin_expect(atomic_load_explicit(&jyt_concurrent_user_threads, memory_order_relaxed) == 0, 1)
                       ? jyt_rc_count_is_unique((size_t)obj->refs)
                       : jyt_rc_object_is_unique(obj);
      if (__builtin_expect((klen == 0 || kdata[0] != JYT_MAP_INT_KEY_MARK) && !jyt_json_object_is_flat(obj) && unique, 1)) {
        JytValue *existing = jyt_json_find_value_range(obj, kdata ? kdata : "", klen);
        if (__builtin_expect(existing != NULL, 1)) {
          JYT_RC_ASSERT_LIVE("json_object", "jyt_json_object_set_take", obj);
          jyt_rc_assert_acyclic(obj, *value, "jyt_json_object_set_take");
          jyt_alloc_count(JYT_SHARD_JSON_PUT_KEY_FAST);
          JytValue nv = jyt_value_kind_is_immediate(value->kind)
                            ? *value
                            : jyt_value_for_storage(jyt_value_clone(*value));
          nv.box_refs = 0;
          JytValue old = *existing;
          *existing = nv;
          if (!jyt_value_kind_is_immediate(old.kind)) jyt_value_release(old);
          return collection;
        }
      }
    } else if (collection->kind == JYT_ARRAY && collection->as.array_value != NULL && key->kind == JYT_INT) {
      JytJsonArray *arr = collection->as.array_value;
      long idx_raw = key->as.int_value;
      if (__builtin_expect((uint64_t)idx_raw < (uint64_t)arr->count, 1)) {
        int unique = __builtin_expect(atomic_load_explicit(&jyt_concurrent_user_threads, memory_order_relaxed) == 0, 1)
                         ? jyt_rc_count_is_unique((size_t)arr->refs)
                         : jyt_rc_array_is_unique(arr);
        if (__builtin_expect(unique, 1)) {
          size_t idx = (size_t)idx_raw;
          JytArrayRepr repr = jyt_json_array_repr(arr);
          if (repr == JYT_ARRAY_REPR_BOXED && arr->storage.items != NULL) {
            JYT_RC_ASSERT_LIVE("json_array", "jyt_json_array_set_take", arr);
            jyt_rc_assert_acyclic(arr, *value, "jyt_json_array_set_take");
            jyt_alloc_count(JYT_SHARD_JSON_PUTS);
            (void)jyt_rc_write_decision(1);
            JytValue nv = jyt_value_kind_is_immediate(value->kind)
                              ? *value
                              : jyt_value_for_storage(jyt_value_clone(*value));
            nv.box_refs = 0;
            JytValue old = arr->storage.items[idx];
            arr->storage.items[idx] = nv;
            if (!jyt_value_kind_is_immediate(old.kind)) jyt_value_release(old);
            return collection;
          }
          if (repr == JYT_ARRAY_REPR_I64 && value->kind == JYT_INT) {
            JYT_RC_ASSERT_LIVE("json_array", "jyt_json_array_set_i64", arr);
            jyt_alloc_count(JYT_SHARD_JSON_PUTS);
            (void)jyt_rc_write_decision(1);
            arr->storage.i64_items[idx] = (int64_t)value->as.int_value;
            return collection;
          }
          if (repr == JYT_ARRAY_REPR_F64 && value->kind == JYT_FLOAT) {
            JYT_RC_ASSERT_LIVE("json_array", "jyt_json_array_set_f64", arr);
            jyt_alloc_count(JYT_SHARD_JSON_PUTS);
            (void)jyt_rc_write_decision(1);
            arr->storage.f64_items[idx] = value->as.float_value;
            return collection;
          }
          if (repr == JYT_ARRAY_REPR_BOOL && value->kind == JYT_BOOL) {
            JYT_RC_ASSERT_LIVE("json_array", "jyt_json_array_set_bool", arr);
            jyt_alloc_count(JYT_SHARD_JSON_PUTS);
            (void)jyt_rc_write_decision(1);
            arr->storage.bool_items[idx] = value->as.bool_value ? 1u : 0u;
            return collection;
          }
        }
      }
    }
  }
  if (!collection || !key || !value || collection->box_refs || collection == key || collection == value) {
    JytValue *result = jyt_llvm_json_put_value(collection, key, value);
    jyt_llvm_release_value_ptr(collection);
    return result;
  }
  return jyt_llvm_json_put_value_owned(collection, key, value);
}

__attribute__((noinline)) static JytValue *jyt_llvm_json_put_value_take_both_slow(
    JytValue *collection, JytValue *key, JytValue *value) {
  JytValue *result = jyt_llvm_json_put_value_take_receiver(collection, key, value);
  jyt_llvm_release_value_ptr(value);
  return result;
}

JytValue *jyt_llvm_json_put_value_take_both(JytValue *collection, JytValue *key, JytValue *value) {
  if (__builtin_expect(collection != NULL && key != NULL && value != NULL &&
                       collection->box_refs == 0 && collection != key && collection != value, 1)) {
    if (collection->kind == JYT_JSON && collection->as.json_value != NULL && key->kind == JYT_STRING) {
      const char *kdata = jyt_string_value_data(key);
      size_t klen = jyt_string_value_length(key);
      JytJsonObject *obj = collection->as.json_value;
      int unique = __builtin_expect(atomic_load_explicit(&jyt_concurrent_user_threads, memory_order_relaxed) == 0, 1)
                       ? jyt_rc_count_is_unique((size_t)obj->refs)
                       : jyt_rc_object_is_unique(obj);
      if (__builtin_expect((klen == 0 || kdata[0] != JYT_MAP_INT_KEY_MARK) && !jyt_json_object_is_flat(obj) && unique, 1)) {
        JytValue *existing = jyt_json_find_value_range(obj, kdata ? kdata : "", klen);
        if (__builtin_expect(existing != NULL, 1)) {
          JYT_RC_ASSERT_LIVE("json_object", "jyt_json_object_set_take", obj);
          jyt_rc_assert_acyclic(obj, *value, "jyt_json_object_set_take");
          jyt_alloc_count(JYT_SHARD_JSON_PUT_KEY_FAST);
          JytValue nv;
          if (__builtin_expect(value->box_refs == 0u, 1)) {
            nv = jyt_value_kind_is_immediate(value->kind) ? *value : jyt_value_for_storage(*value);
            nv.box_refs = 0;
            jyt_box_cell_retire(value);
          } else {
            nv = jyt_value_kind_is_immediate(value->kind) ? *value : jyt_value_for_storage(jyt_value_clone(*value));
            nv.box_refs = 0;
            if (value->box_refs < JYT_IMMORTAL_REFS32) jyt_llvm_release_value_ptr(value);
          }
          JytValue old = *existing;
          *existing = nv;
          if (!jyt_value_kind_is_immediate(old.kind)) jyt_value_release(old);
          return collection;
        }
      }
    } else if (collection->kind == JYT_ARRAY && collection->as.array_value != NULL && key->kind == JYT_INT) {
      JytJsonArray *arr = collection->as.array_value;
      long idx_raw = key->as.int_value;
      if (__builtin_expect((uint64_t)idx_raw < (uint64_t)arr->count, 1)) {
        int unique = __builtin_expect(atomic_load_explicit(&jyt_concurrent_user_threads, memory_order_relaxed) == 0, 1)
                         ? jyt_rc_count_is_unique((size_t)arr->refs)
                         : jyt_rc_array_is_unique(arr);
        if (__builtin_expect(unique, 1)) {
          size_t idx = (size_t)idx_raw;
          JytArrayRepr repr = jyt_json_array_repr(arr);
          if (repr == JYT_ARRAY_REPR_BOXED && arr->storage.items != NULL) {
            JYT_RC_ASSERT_LIVE("json_array", "jyt_json_array_set_take", arr);
            jyt_rc_assert_acyclic(arr, *value, "jyt_json_array_set_take");
            jyt_alloc_count(JYT_SHARD_JSON_PUTS);
            (void)jyt_rc_write_decision(1);
            JytValue nv;
            if (__builtin_expect(value->box_refs == 0u, 1)) {
              nv = jyt_value_kind_is_immediate(value->kind) ? *value : jyt_value_for_storage(*value);
              nv.box_refs = 0;
              jyt_box_cell_retire(value);
            } else {
              nv = jyt_value_kind_is_immediate(value->kind) ? *value : jyt_value_for_storage(jyt_value_clone(*value));
              nv.box_refs = 0;
              if (value->box_refs < JYT_IMMORTAL_REFS32) jyt_llvm_release_value_ptr(value);
            }
            JytValue old = arr->storage.items[idx];
            arr->storage.items[idx] = nv;
            if (!jyt_value_kind_is_immediate(old.kind)) jyt_value_release(old);
            return collection;
          }
          if (repr == JYT_ARRAY_REPR_I64 && value->kind == JYT_INT) {
            JYT_RC_ASSERT_LIVE("json_array", "jyt_json_array_set_i64", arr);
            jyt_alloc_count(JYT_SHARD_JSON_PUTS);
            (void)jyt_rc_write_decision(1);
            arr->storage.i64_items[idx] = (int64_t)value->as.int_value;
            if (__builtin_expect(value->box_refs == 0u, 1)) jyt_box_cell_retire(value);
            else if (value->box_refs < JYT_IMMORTAL_REFS32) jyt_llvm_release_value_ptr(value);
            return collection;
          }
          if (repr == JYT_ARRAY_REPR_F64 && value->kind == JYT_FLOAT) {
            JYT_RC_ASSERT_LIVE("json_array", "jyt_json_array_set_f64", arr);
            jyt_alloc_count(JYT_SHARD_JSON_PUTS);
            (void)jyt_rc_write_decision(1);
            arr->storage.f64_items[idx] = value->as.float_value;
            if (__builtin_expect(value->box_refs == 0u, 1)) jyt_box_cell_retire(value);
            else if (value->box_refs < JYT_IMMORTAL_REFS32) jyt_llvm_release_value_ptr(value);
            return collection;
          }
          if (repr == JYT_ARRAY_REPR_BOOL && value->kind == JYT_BOOL) {
            JYT_RC_ASSERT_LIVE("json_array", "jyt_json_array_set_bool", arr);
            jyt_alloc_count(JYT_SHARD_JSON_PUTS);
            (void)jyt_rc_write_decision(1);
            arr->storage.bool_items[idx] = value->as.bool_value ? 1u : 0u;
            if (__builtin_expect(value->box_refs == 0u, 1)) jyt_box_cell_retire(value);
            else if (value->box_refs < JYT_IMMORTAL_REFS32) jyt_llvm_release_value_ptr(value);
            return collection;
          }
        }
      }
    }
  }
  return jyt_llvm_json_put_value_take_both_slow(collection, key, value);
}

static inline JytValue jyt_str_borrowed_key_value(const JytStr *key) {
#ifdef JYT_VALUE_LAYOUT_COMPACT16
  return key ? jyt_string_from_str_owned(jyt_str_to_owned(key)) : jyt_string("");
#else
  JytValue view = {.kind = JYT_STRING, .box_refs = 0};
  view.as.str = key ? jyt_str_borrow_bytes(jyt_str_data(key), jyt_str_length(key)) : jyt_str_empty();
  return view;
#endif
}

static inline void jyt_str_borrowed_key_release(JytValue *view) {
#ifdef JYT_VALUE_LAYOUT_COMPACT16
  jyt_value_release(*view);
#else
  (void)view;
#endif
}

__attribute__((noinline)) static int64_t jyt_llvm_json_has_str_i64_slow(JytValue *collection, const JytStr *key) {
  if (!collection || !key) return 0;
  JytValue key_view = jyt_str_borrowed_key_value(key);
  int64_t out = jyt_json_has_borrowed(collection, &key_view) ? 1 : 0;
  jyt_str_borrowed_key_release(&key_view);
  return out;
}

int64_t jyt_llvm_json_has_str_i64(JytValue *collection, const JytStr *key) {
  if (__builtin_expect(collection != NULL && key != NULL && collection->kind == JYT_JSON, 1)) {
    const char *kdata = jyt_str_data(key);
    size_t klen = jyt_str_length(key);
    if (__builtin_expect(klen == 0 || kdata[0] != JYT_MAP_INT_KEY_MARK, 1)) {
      jyt_alloc_count(JYT_SHARD_JSON_HAS_KEY_FAST);
      return jyt_json_find_value_range(collection->as.json_value, kdata ? kdata : "", klen) != NULL ? 1 : 0;
    }
  }
  return jyt_llvm_json_has_str_i64_slow(collection, key);
}

__attribute__((noinline)) static JytValue *jyt_llvm_json_get_str_value_slow(JytValue *collection, const JytStr *key) {
  if (!collection || !key) return jyt_llvm_box_value(jyt_nil());
  JytValue key_view = jyt_str_borrowed_key_value(key);
  JytValue *out = jyt_llvm_box_value(jyt_json_get_borrowed(collection, &key_view));
  jyt_str_borrowed_key_release(&key_view);
  return out;
}

JytValue *jyt_llvm_json_get_str_value(JytValue *collection, const JytStr *key) {
  if (__builtin_expect(collection != NULL && key != NULL && collection->kind == JYT_JSON, 1)) {
    const char *kdata = jyt_str_data(key);
    size_t klen = jyt_str_length(key);
    if (__builtin_expect(klen == 0 || kdata[0] != JYT_MAP_INT_KEY_MARK, 1)) {
      jyt_alloc_count(JYT_SHARD_JSON_GET_KEY_FAST);
      JytValue *found = jyt_json_find_value_range(collection->as.json_value, kdata ? kdata : "", klen);
      if (__builtin_expect(!jyt_alloc_stats_enabled && found != NULL && found->kind == JYT_INT, 1)) return jyt_llvm_box_int(found->as.int_value);
      return jyt_llvm_box_value(found ? jyt_value_clone(*found) : jyt_nil());
    }
  }
  return jyt_llvm_json_get_str_value_slow(collection, key);
}

__attribute__((noinline)) static JytValue *jyt_llvm_json_get_str_borrowed_value_slow(JytValue *collection, const JytStr *key) {
  if (!collection || !key) return (JytValue *)&jyt_borrowed_index_nil;
  const JytValue *target = collection;
  if (target->kind == JYT_JSON) {
    JytValue key_view = jyt_str_borrowed_key_value(key);
    char *owned_key = NULL;
    const char *key_bytes = NULL;
    size_t key_length = 0;
    JytValue *found = NULL;
    if (jyt_map_key_bytes(&key_view, "get", &owned_key, &key_bytes, &key_length)) {
      found = jyt_json_find_value_range(target->as.json_value, key_bytes, key_length);
    }
    free(owned_key);
    jyt_str_borrowed_key_release(&key_view);
    return found ? found : (JytValue *)&jyt_borrowed_index_nil;
  }
  const char *kdata = jyt_str_data(key);
  size_t klen = jyt_str_length(key);
  char kbuf[128];
  size_t copy_len = klen < sizeof(kbuf) - 1 ? klen : sizeof(kbuf) - 1;
  if (copy_len > 0 && kdata) memcpy(kbuf, kdata, copy_len);
  kbuf[copy_len] = '\0';
  JytValue fallback = jyt_json_get_key_borrowed_range(collection, kbuf, klen);
  jyt_value_release(fallback);
  return (JytValue *)&jyt_borrowed_index_nil;
}

JytValue *jyt_llvm_json_get_str_borrowed_into(JytValue *collection, const JytStr *key, JytValue *tmp) {
  if (__builtin_expect(collection != NULL && key != NULL && collection->kind == JYT_JSON, 1)) {
    const char *kdata = jyt_str_data(key);
    size_t klen = jyt_str_length(key);
    if (__builtin_expect(klen == 0 || kdata[0] != JYT_MAP_INT_KEY_MARK, 1)) {
      jyt_alloc_count(JYT_SHARD_JSON_GET_KEY_FAST);
      JytValue *found = tmp ? jyt_json_find_value_range_into(collection->as.json_value, kdata ? kdata : "", klen, tmp)
                            : jyt_json_find_value_range(collection->as.json_value, kdata ? kdata : "", klen);
      return found ? found : (JytValue *)&jyt_borrowed_index_nil;
    }
  }
  return jyt_llvm_json_get_str_borrowed_value_slow(collection, key);
}

JytValue *jyt_llvm_json_get_str_borrowed_value(JytValue *collection, const JytStr *key) {
  return jyt_llvm_json_get_str_borrowed_into(collection, key, NULL);
}

__attribute__((noinline)) static JytValue *jyt_llvm_index_read_str_value_slow(JytValue *collection, const JytStr *key) {
  if (!collection || !key) return jyt_llvm_box_value(jyt_nil());
  JytValue key_view = jyt_str_borrowed_key_value(key);
  JytValue *out = jyt_llvm_index_read_value(collection, &key_view);
  jyt_str_borrowed_key_release(&key_view);
  return out;
}

JytValue *jyt_llvm_index_read_str_value(JytValue *collection, const JytStr *key) {
  if (__builtin_expect(collection != NULL && key != NULL && collection->kind == JYT_JSON, 1)) {
    const char *kdata = jyt_str_data(key);
    size_t klen = jyt_str_length(key);
    if (__builtin_expect(klen == 0 || kdata[0] != JYT_MAP_INT_KEY_MARK, 1)) {
      jyt_alloc_count(JYT_SHARD_JSON_GET_KEY_FAST);
      JytValue *found = jyt_json_find_value_range(collection->as.json_value, kdata ? kdata : "", klen);
      if (__builtin_expect(!jyt_alloc_stats_enabled && found != NULL && found->kind == JYT_INT, 1)) return jyt_llvm_box_int(found->as.int_value);
      return jyt_llvm_box_value(found ? jyt_value_clone(*found) : jyt_nil());
    }
  }
  return jyt_llvm_index_read_str_value_slow(collection, key);
}

static JytValue jyt_json_put_str_range_owned(JytValue collection, const char *kdata, size_t klen, JytValue value) {
  jyt_alloc_count(JYT_SHARD_JSON_PUT_KEY_FAST);
  if (collection.kind == JYT_JSON && collection.as.json_value) {
    collection = jyt_rc_cow_unshare_object(collection);
    jyt_json_object_set_take_range(collection.as.json_value, kdata ? kdata : "", klen, value);
    return collection;
  }
  int inplace = 0;
  JytJsonObject *copy = jyt_json_object_for_write(collection, &inplace);
  jyt_json_object_set_take_range(copy, kdata ? kdata : "", klen, value);
  if (!inplace) jyt_value_release(collection);
  return jyt_json_value_take(copy);
}

JytValue *jyt_llvm_index_read_str_borrowed_into(JytValue *collection, const JytStr *key, JytValue *tmp) {
  if (!collection || !key) return (JytValue *)&jyt_borrowed_index_nil;
  const JytValue *target = collection;
  if (__builtin_expect(target != NULL && target->kind == JYT_JSON, 1)) {
    return jyt_llvm_json_get_str_borrowed_into(collection, key, tmp);
  }
  if (target != NULL && target->kind != JYT_ARRAY && target->kind != JYT_BYTES) {
    const JytValue *rs, *re;
    if (!jyt_range_values(target, &rs, &re)) {
      return jyt_llvm_json_get_str_borrowed_into(collection, key, tmp);
    }
  }
  JytValue key_view = jyt_str_borrowed_key_value(key);
  JytValue receiver = *collection;
  if (jyt_index_value_in_range(&receiver, &key_view)) {
    JytValue fallback = jyt_json_get_borrowed(&receiver, &key_view);
    jyt_value_release(fallback);
  }
  jyt_str_borrowed_key_release(&key_view);
  return (JytValue *)&jyt_borrowed_index_nil;
}

JytValue *jyt_llvm_index_read_str_borrowed_value(JytValue *collection, const JytStr *key) {
  return jyt_llvm_index_read_str_borrowed_into(collection, key, NULL);
}

JytValue *jyt_llvm_json_put_str_value(JytValue *collection, const JytStr *key, JytValue *value) {
  if (!collection || !key || !value) return jyt_llvm_box_value(jyt_nil());
  const char *kdata = jyt_str_data(key);
  size_t klen = jyt_str_length(key);
  if ((collection->kind == JYT_JSON || collection->kind == JYT_NIL) &&
      (klen == 0 || kdata[0] != JYT_MAP_INT_KEY_MARK)) {
    JYT_VALUE_SEMANTICS_VIOLATION_SITE(collection);  /* falsification-site put_key */
    JYT_VALUE_SEMANTICS_VIOLATION_SITE(value);
    return jyt_llvm_box_value(jyt_json_put_str_range_owned(jyt_value_clone(*collection), kdata, klen, jyt_value_clone(*value)));
  }
  JytValue key_view = jyt_str_borrowed_key_value(key);
  JytValue *out = jyt_llvm_json_put_value(collection, &key_view, value);
  jyt_str_borrowed_key_release(&key_view);
  return out;
}

__attribute__((noinline)) static JytValue *jyt_llvm_json_put_str_value_take_receiver_slow(
    JytValue *collection, const JytStr *key, JytValue *value) {
  if (!collection || !key || !value || collection->box_refs || collection == value) {
    JytValue *result = jyt_llvm_json_put_str_value(collection, key, value);
    jyt_llvm_release_value_ptr(collection);
    return result;
  }
  const char *kdata = jyt_str_data(key);
  size_t klen = jyt_str_length(key);
  if ((collection->kind == JYT_JSON || collection->kind == JYT_NIL) &&
      (klen == 0 || kdata[0] != JYT_MAP_INT_KEY_MARK)) {
    JYT_VALUE_SEMANTICS_VIOLATION_SITE(value);
    jyt_box_assert_sole(collection, __func__);
    JytValue field = jyt_value_clone(*value);
    JytValue incoming = *collection;
    jyt_box_store(collection, jyt_nil());
    jyt_box_store(collection, jyt_json_put_str_range_owned(incoming, kdata, klen, field));
    return collection;
  }
  JytValue key_view = jyt_str_borrowed_key_value(key);
  JytValue *out = jyt_llvm_json_put_value_owned(collection, &key_view, value);
  jyt_str_borrowed_key_release(&key_view);
  return out;
}

JytValue *jyt_llvm_json_put_str_value_take_receiver(JytValue *collection, const JytStr *key, JytValue *value) {
  if (__builtin_expect(collection != NULL && key != NULL && value != NULL &&
                       collection->box_refs == 0 && collection != value &&
                       collection->kind == JYT_JSON && collection->as.json_value != NULL, 1)) {
    const char *kdata = jyt_str_data(key);
    size_t klen = jyt_str_length(key);
    JytJsonObject *obj = collection->as.json_value;
    int unique = __builtin_expect(atomic_load_explicit(&jyt_concurrent_user_threads, memory_order_relaxed) == 0, 1)
                     ? jyt_rc_count_is_unique((size_t)obj->refs)
                     : jyt_rc_object_is_unique(obj);
    if (__builtin_expect((klen == 0 || kdata[0] != JYT_MAP_INT_KEY_MARK) && !jyt_json_object_is_flat(obj) && unique, 1)) {
      JytValue *existing = jyt_json_find_value_range(obj, kdata ? kdata : "", klen);
      if (__builtin_expect(existing != NULL &&
                           jyt_value_kind_is_immediate(existing->kind) &&
                           jyt_value_kind_is_immediate(value->kind), 1)) {
        jyt_alloc_count(JYT_SHARD_JSON_PUT_KEY_FAST);
        JytValue v = *value;
        v.box_refs = 0;
        *existing = v;
        return collection;
      }
    }
  }
  return jyt_llvm_json_put_str_value_take_receiver_slow(collection, key, value);
}

__attribute__((noinline)) static JytValue *jyt_llvm_json_put_str_value_take_both_slow(
    JytValue *collection, const JytStr *key, JytValue *value) {
  JytValue *result = jyt_llvm_json_put_str_value_take_receiver(collection, key, value);
  jyt_llvm_release_value_ptr(value);
  return result;
}

JytValue *jyt_llvm_json_put_str_value_take_both(JytValue *collection, const JytStr *key, JytValue *value) {
  if (__builtin_expect(collection != NULL && key != NULL && value != NULL &&
                       collection->box_refs == 0 && collection != value &&
                       collection->kind == JYT_JSON && collection->as.json_value != NULL, 1)) {
    const char *kdata = jyt_str_data(key);
    size_t klen = jyt_str_length(key);
    JytJsonObject *obj = collection->as.json_value;
    int unique = __builtin_expect(atomic_load_explicit(&jyt_concurrent_user_threads, memory_order_relaxed) == 0, 1)
                     ? jyt_rc_count_is_unique((size_t)obj->refs)
                     : jyt_rc_object_is_unique(obj);
    if (__builtin_expect((klen == 0 || kdata[0] != JYT_MAP_INT_KEY_MARK) && !jyt_json_object_is_flat(obj) && unique, 1)) {
      JytValue *existing = jyt_json_find_value_range(obj, kdata ? kdata : "", klen);
      if (__builtin_expect(existing != NULL, 1)) {
        JYT_RC_ASSERT_LIVE("json_object", "jyt_json_object_set_take", obj);
        jyt_rc_assert_acyclic(obj, *value, "jyt_json_object_set_take");
        jyt_alloc_count(JYT_SHARD_JSON_PUT_KEY_FAST);
        JytValue nv;
        if (__builtin_expect(value->box_refs == 0u, 1)) {
          nv = jyt_value_kind_is_immediate(value->kind) ? *value : jyt_value_for_storage(*value);
          nv.box_refs = 0;
          jyt_box_cell_retire(value);
        } else {
          nv = jyt_value_kind_is_immediate(value->kind) ? *value : jyt_value_for_storage(jyt_value_clone(*value));
          nv.box_refs = 0;
          if (value->box_refs < JYT_IMMORTAL_REFS32) jyt_llvm_release_value_ptr(value);
        }
        JytValue old = *existing;
        *existing = nv;
        if (!jyt_value_kind_is_immediate(old.kind)) jyt_value_release(old);
        return collection;
      }
    }
  }
  return jyt_llvm_json_put_str_value_take_both_slow(collection, key, value);
}

static inline void jyt_split_array_push_str(JytJsonArray *array, JytStr owned_piece) {
  if (array->count == jyt_json_array_capacity(array)) {
    size_t capacity = jyt_json_array_capacity(array);
    jyt_json_array_resize_storage(array, capacity ? capacity * 2 : 4, JYT_ARRAY_REPR_BOXED);
  }
  array->storage.items[array->count++] = jyt_string_from_str_owned(owned_piece);
  jyt_alloc_count(JYT_SHARD_ARRAY_APPENDS);
}

JytValue *jyt_llvm_split_str_value(const JytStr *text, const JytStr *separator) {
  if (!text || !separator) {
    jyt_runtime_error("split expects string, string");
    return jyt_llvm_box_value(jyt_json_empty_array());
  }
  const char *haystack = jyt_str_data(text);
  const char *sep = jyt_str_data(separator);
  size_t hay_len = jyt_str_length(text), sep_len = jyt_str_length(separator);
  size_t init_cap = sep_len == 0 ? hay_len : 4;
  JytJsonArray *array;
  if (init_cap > 0 && init_cap <= (JYT_SMALL_MAX_BYTES - sizeof(JytJsonArray)) / sizeof(JytValue)) {
    size_t bytes = sizeof(JytJsonArray) + init_cap * sizeof(JytValue);
    array = (JytJsonArray *)jyt_region_carve_object(bytes);
    size_t region_flag = array ? JYT_JSON_ARRAY_REGION_FLAG : 0;
    if (!array) {
      array = (JytJsonArray *)jyt_small_take(bytes);
      jyt_alloc_note_xmalloc(bytes);
    }
    array->refs = 1;
    array->count = 0;
    array->capacity = init_cap | region_flag | JYT_JSON_ARRAY_INLINE_FLAG | jyt_json_array_repr_bits(JYT_ARRAY_REPR_BOXED);
    array->storage.items = (JytValue *)(void *)(array + 1);
  } else {
    array = jyt_json_array_new();
  }
  if (sep_len == 0) {
    for (size_t i = 0; i < hay_len; i++) jyt_split_array_push_str(array, jyt_str_from_bytes(haystack + i, 1));
  } else if (sep_len == 1) {
    unsigned char delim = (unsigned char)sep[0];
    size_t offset = 0;
    while (offset <= hay_len) {
      const char *hit = (const char *)memchr(haystack + offset, delim, hay_len - offset);
      if (!hit) break;
      size_t piece_len = (size_t)(hit - (haystack + offset));
      JytStr owned_piece;
      if (piece_len <= JYT_STR_INLINE_MAX) {
        owned_piece = jyt_str_empty();
        owned_piece.length = (uint32_t)piece_len;
        if (piece_len) memcpy(owned_piece.bytes, haystack + offset, piece_len);
      } else {
        owned_piece = jyt_str_from_bytes(haystack + offset, piece_len);
      }
      jyt_split_array_push_str(array, owned_piece);
      offset += piece_len + 1;
    }
    size_t tail_len = hay_len - offset;
    JytStr owned_tail;
    if (tail_len <= JYT_STR_INLINE_MAX) {
      owned_tail = jyt_str_empty();
      owned_tail.length = (uint32_t)tail_len;
      if (tail_len) memcpy(owned_tail.bytes, haystack + offset, tail_len);
    } else {
      owned_tail = jyt_str_from_bytes(haystack + offset, tail_len);
    }
    jyt_split_array_push_str(array, owned_tail);
  } else {
    size_t offset = 0;
    long match;
    while ((match = jyt_find_bytes((const unsigned char *)haystack + offset, hay_len - offset,
                                   (const unsigned char *)sep, sep_len)) >= 0) {
      JytStr piece = jyt_str_slice(text, offset, (size_t)match);
      jyt_split_array_push_str(array, jyt_str_to_owned(&piece));
      offset += (size_t)match + sep_len;
    }
    JytStr tail = jyt_str_slice(text, offset, hay_len - offset);
    jyt_split_array_push_str(array, jyt_str_to_owned(&tail));
  }
  return jyt_llvm_box_value(jyt_json_array_value_take(array));
}

__attribute__((noinline)) static int64_t jyt_llvm_parse_fixed_str_i64_slow(const char *p, const char *end, int64_t scale) {
  static const unsigned long pow10_tbl[10] = {
    1UL, 10UL, 100UL, 1000UL, 10000UL, 100000UL, 1000000UL, 10000000UL, 100000000UL, 1000000000UL
  };
  while (p < end && isspace((unsigned char)*p)) p++;
  int negative = 0;
  if (p < end && *p == '-') { negative = 1; p++; }
  else if (p < end && *p == '+') p++;
  unsigned long whole = 0;
  int saw_digit = 0, whole_fits = 1;
  while (p < end && *p >= '0' && *p <= '9') {
    saw_digit = 1;
    if (whole_fits) whole_fits = jyt_fixed_digit_push(&whole, (unsigned long)(*p - '0'));
    p++;
  }
  unsigned long factor = pow10_tbl[scale];
  unsigned long frac = 0;
  int64_t digits = 0;
  int excess = 0;
  if (p < end && *p == '.') {
    p++;
    while (p < end && *p >= '0' && *p <= '9') {
      if (digits >= scale) { excess = 1; break; }
      frac = frac * 10 + (unsigned long)(*p - '0');
      digits++;
      p++;
    }
  }
  while (digits < scale) { frac *= 10; digits++; }
  while (p < end && isspace((unsigned char)*p)) p++;
  int invalid = !saw_digit || p != end;
  long out = 0;
  int fits = whole_fits && jyt_fixed_compose(whole, factor, frac, negative, &out);
  if (excess) jyt_runtime_error("parse_fixed has too many fractional digits for scale");
  if (invalid) jyt_runtime_fail(JYT_FAILURE_CONVERSION, "parse_fixed found invalid fixed-point text");
  if (!fits && !excess && !invalid) jyt_runtime_fail(JYT_FAILURE_CONVERSION, "parse_fixed found a value outside the 64-bit range");
  return (int64_t)out;
}

JYT_ALWAYS_INLINE int64_t jyt_llvm_parse_fixed_str_i64(const JytStr *text, int64_t scale) {
  static const unsigned long pow10_tbl[10] = {
    1UL, 10UL, 100UL, 1000UL, 10000UL, 100000UL, 1000000UL, 10000000UL, 100000000UL, 1000000000UL
  };
  if (__builtin_expect(!text || scale < 0 || scale > 9, 0)) {
    jyt_runtime_error("parse_fixed expects string, non-negative integer scale <= 9");
    return 0;
  }
  const char *p = jyt_str_data(text);
  size_t len = jyt_str_length(text);
  const char *end = p + len;
  if (__builtin_expect(len >= 1u && len <= 15u, 1)) {
    const char *q = p;
    int neg = 0;
    if (*q == '-') { neg = 1; q++; }
    if (__builtin_expect(q < end && (unsigned)(*q - '0') <= 9u, 1)) {
      int64_t val = (int64_t)(*q++ - '0');
      while (q < end && (unsigned)(*q - '0') <= 9u) {
        val = val * 10 + (int64_t)(*q++ - '0');
      }
      int64_t fdigits = 0;
      if (q < end && *q == '.') {
        q++;
        while (q < end && (unsigned)(*q - '0') <= 9u) {
          if (__builtin_expect(fdigits >= scale, 0)) return jyt_llvm_parse_fixed_str_i64_slow(p, end, scale);
          val = val * 10 + (int64_t)(*q++ - '0');
          fdigits++;
        }
      }
      if (__builtin_expect(q == end, 1)) {
        if (fdigits < scale) val *= (int64_t)pow10_tbl[scale - fdigits];
        return neg ? -val : val;
      }
    }
  }
  return jyt_llvm_parse_fixed_str_i64_slow(p, end, scale);
}

JytStr jyt_llvm_format_fixed_str(int64_t value, int64_t scale) {
  if (scale < 0 || scale > 9) {
    jyt_runtime_error("format_fixed expects integer value and scale 0..9");
    return jyt_str_empty();
  }
  char buf[48];
  char *end = buf + sizeof(buf);
  char *cursor = end;
  uint64_t abs_raw = value < 0 ? 0ULL - (uint64_t)value : (uint64_t)value;
  for (int64_t i = 0; i < scale; i++) {
    *--cursor = (char)('0' + (abs_raw % 10ULL));
    abs_raw /= 10ULL;
  }
  if (scale > 0) *--cursor = '.';
  do {
    *--cursor = (char)('0' + (abs_raw % 10ULL));
    abs_raw /= 10ULL;
  } while (abs_raw);
  if (value < 0) *--cursor = '-';
  return jyt_str_from_bytes(cursor, (size_t)(end - cursor));
}

/* Opens a record taken from its last holder for in-place reuse by the
 * put chain that rebuilds it (MIR record reuse of `{...r, k: v}`). It
 * accepts exactly what the map spread accepts, a JSON object, and raises the
 * spread's own error otherwise, so reuse never changes behaviour. The box
 * passes through; uniqueness is still decided by each insert's refs == 1 test.
 * `count` is the rebuilt construction's entry count, like a literal seed. */
__attribute__((noinline)) static JytValue *jyt_llvm_json_reuse_open_take_slow(JytValue *record) {
  if (!record || record->kind != JYT_JSON) {
    jyt_runtime_error("merge expects two JSON objects or two JSON arrays");
    jyt_llvm_release_value_ptr(record);
    return jyt_llvm_box_value(jyt_nil());
  }
  JytValue shallow = jyt_value_clone(*record);
  shallow.box_refs = 0;
  jyt_llvm_release_value_ptr(record);
  return jyt_llvm_box_value(shallow);
}

JYT_ALWAYS_INLINE JytValue *jyt_llvm_json_reuse_open_take(JytValue *record, long count) {
  (void)count;
  if (__builtin_expect(record && record->kind == JYT_JSON && record->box_refs == 0u, 1)) {
    return record;
  }
  return jyt_llvm_json_reuse_open_take_slow(record);
}

/* Opens an array taken from its last holder for in-place append/spread reuse
 * (`[...xs, ...]`). Preserves spread's exact runtime error on non-arrays. When
 * the incoming box cell is shared (`box_refs > 0`), detaches a fresh sole box
 * cell with a COW-shared backing reference so every trailing `_owned` append or
 * spread satisfies `jyt_box_assert_sole` and unshares through
 * `jyt_rc_cow_unshare_array` (`jyt_rc_count_is_unique`). */
JytValue *jyt_llvm_json_array_reuse_open_take(JytValue *array_box) {
  if (!array_box || array_box->kind != JYT_ARRAY) {
    jyt_runtime_error("merge expects two JSON objects or two JSON arrays");
    jyt_llvm_release_value_ptr(array_box);
    return jyt_llvm_box_value(jyt_nil());
  }
  if (array_box->box_refs) {
    JytValue shallow = jyt_value_clone(*array_box);
    jyt_llvm_release_value_ptr(array_box);
    return jyt_llvm_box_value(shallow);
  }
  return array_box;
}

/* ARRAY arm of _owned_take; jyt_json_push consumes the value on both paths (error path releases the collection and returns nil), so nothing is left to free. */

/* Structured range construction (MIR4206 operators 22 and 23) over borrowed
 * bounds. A closed range is the half-open range ending one past its stop, the
 * same construction the source C backend uses, including its bound errors. */
JytValue *jyt_llvm_range_closed_value(JytValue *start, JytValue *stop) {
  return jyt_llvm_box_value(jyt_range_closed(start ? jyt_value_clone(*start) : jyt_nil(), stop ? jyt_value_clone(*stop) : jyt_nil()));
}

JytValue *jyt_llvm_range_closed_i64_value(long start, long stop) {
  return jyt_llvm_box_value(jyt_range_closed(jyt_int(start), jyt_int(stop)));
}

JytValue *jyt_llvm_range_half_open_value(JytValue *start, JytValue *stop) {
  return jyt_llvm_box_value(jyt_range_until(start ? jyt_value_clone(*start) : jyt_nil(), stop ? jyt_value_clone(*stop) : jyt_nil()));
}

/* The private iterator owns [iterable, cursor, length]. Cursor and length are
 * exact language Ints; the immutable iterable snapshot is evaluated once.
 * Begin borrows its input and retains one snapshot; advance borrows state; current returns one owned
 * element credit. The caller's ordinary owner frame retires the state. */
JytValue *jyt_llvm_for_begin_value(JytValue *iterable) {
  JytValue taken = jyt_nil();
  JytValue length = jyt_nil();
  JytValue result = jyt_nil();
  void *slots[] = {&taken, &length, &result};
  JytFrameCleanup frame;
  jyt_frame_cleanup_push(&frame, slots, "VVV", 3);
  if (iterable) taken = jyt_value_clone(*iterable);
  if (taken.kind == JYT_STRING) {
    JytValue characters = jyt_text_code_points(jyt_string_value_data(&taken), jyt_string_length(&taken));
    jyt_value_release(taken);
    taken = characters;
  }
  length = jyt_json_len_value_borrowed(&taken);
  result = jyt_json_empty_array();
  JytValue incoming = result; result = jyt_nil();
  JytValue field = taken; taken = jyt_nil();
  result = jyt_json_push(incoming, field);
  incoming = result; result = jyt_nil();
  result = jyt_json_push(incoming, jyt_int(-1));
  incoming = result; result = jyt_nil();
  field = length; length = jyt_nil();
  result = jyt_json_push(incoming, field);
  jyt_json_array_ensure_boxed(result.as.array_value);
  JytValue *boxed = jyt_llvm_box_value(result); result = jyt_nil();
  jyt_frame_cleanup_pop(&frame);
  return boxed;
}

int64_t jyt_llvm_for_advance_i64(JytValue *state) {
  if (!state || state->kind != JYT_ARRAY || !state->as.array_value || state->as.array_value->count != 3) return 0;
  JytJsonArray *arr = state->as.array_value;
  if (jyt_json_array_repr(arr) != JYT_ARRAY_REPR_BOXED || !arr->storage.items) jyt_json_array_ensure_boxed(arr);
  JytValue *values = arr->storage.items;
  if (values[1].kind == JYT_INT && values[2].kind == JYT_INT) {
    long cur = values[1].as.int_value;
    long lim = values[2].as.int_value;
    if (cur >= lim) return 0;
    long next_i = 0;
    if (!__builtin_add_overflow(cur, 1L, &next_i)) {
      values[1].as.int_value = next_i;
      return next_i < lim;
    }
  }
  if (!jyt_value_is_int(values[1]) || !jyt_value_is_int(values[2])) return 0;
  if (jyt_int_compare_any(values[1], values[2]) >= 0) return 0;
  JytValue next = jyt_int_add_any(jyt_value_clone(values[1]), jyt_int(1));
  jyt_value_release(values[1]);
  values[1] = next;
  return jyt_int_compare_any(values[1], values[2]) < 0;
}

JytValue *jyt_llvm_for_current_value(JytValue *state) {
  if (!state || state->kind != JYT_ARRAY || !state->as.array_value || state->as.array_value->count != 3) return jyt_llvm_box_value(jyt_nil());
  JytJsonArray *arr = state->as.array_value;
  if (jyt_json_array_repr(arr) != JYT_ARRAY_REPR_BOXED || !arr->storage.items) jyt_json_array_ensure_boxed(arr);
  JytValue *values = arr->storage.items;
  if (values[0].kind == JYT_ARRAY && values[1].kind == JYT_INT && values[0].as.array_value != NULL) {
    JytJsonArray *src = values[0].as.array_value;
    long idx = values[1].as.int_value;
    if (idx >= 0 && (size_t)idx < src->count) {
      return jyt_llvm_box_value(jyt_json_array_clone_elem(src, (size_t)idx));
    }
  }
  return jyt_llvm_box_value(jyt_json_get_borrowed(&values[0], &values[1]));
}

/* ---- Direct unboxed homogeneous JytJsonArray MIR/LLVM entrypoints ([000.92]) --------------------------------- */
/* jyt_array_fast_bypass, jyt_concurrent_user_threads, and jyt_alloc_stats are defined in jyt_rt_alloc.c (rt_core). */

__attribute__((noinline)) static int64_t jyt_llvm_array_get_i64_slow(JytValue *collection, int64_t index) {
  if (collection != NULL && collection->kind == JYT_ARRAY && collection->as.array_value != NULL) {
    JytJsonArray *array = collection->as.array_value;
    if (index >= 0 && (uint64_t)index < (uint64_t)array->count) {
      JytArrayRepr repr = jyt_json_array_repr(array);
      if (repr == JYT_ARRAY_REPR_BOXED) return (int64_t)jyt_llvm_value_to_i64(&array->storage.items[(size_t)index]);
      if (repr == JYT_ARRAY_REPR_F64) return (int64_t)array->storage.f64_items[(size_t)index];
    }
  }
#if LONG_MAX < INT64_MAX
  if (index < (int64_t)LONG_MIN || index > (int64_t)LONG_MAX) {
    JytValue key = jyt_i64_to_value(index);
    JytValue *boxed = jyt_llvm_index_read_value(collection, &key);
    jyt_value_release(key);
    int64_t out = (int64_t)jyt_llvm_value_to_i64(boxed);
    jyt_llvm_release_value_ptr(boxed);
    return out;
  }
#endif
  return (int64_t)jyt_rt_index_read_index_i64(collection, (long)index);
}

int64_t jyt_llvm_array_get_i64(JytValue *collection, int64_t index) {
  if (__builtin_expect(collection != NULL && ((uintptr_t)collection & 1u) == 0u &&
                       collection->kind == JYT_ARRAY && collection->as.array_value != NULL, 1)) {
    JytJsonArray *array = collection->as.array_value;
    if (__builtin_expect((uint64_t)index < (uint64_t)array->count &&
                         jyt_json_array_repr(array) == JYT_ARRAY_REPR_I64, 1)) {
      return array->storage.i64_items[(size_t)index];
    }
  }
  return jyt_llvm_array_get_i64_slow(collection, index);
}

__attribute__((noinline)) static double jyt_llvm_array_get_f64_slow(JytValue *collection, int64_t index) {
  if (collection != NULL && collection->kind == JYT_ARRAY && collection->as.array_value != NULL) {
    JytJsonArray *array = collection->as.array_value;
    if (index >= 0 && (uint64_t)index < (uint64_t)array->count) {
      JytArrayRepr repr = jyt_json_array_repr(array);
      if (repr == JYT_ARRAY_REPR_I64) return (double)array->storage.i64_items[(size_t)index];
      if (repr == JYT_ARRAY_REPR_BOXED) return jyt_rt_value_to_f64(&array->storage.items[(size_t)index]);
    }
  }
#if LONG_MAX < INT64_MAX
  if (index < (int64_t)LONG_MIN || index > (int64_t)LONG_MAX) {
    JytValue key = jyt_i64_to_value(index);
    JytValue *boxed = jyt_llvm_index_read_value(collection, &key);
    jyt_value_release(key);
    double out = jyt_rt_value_to_f64(boxed);
    jyt_llvm_release_value_ptr(boxed);
    return out;
  }
#endif
  return jyt_rt_index_read_index_f64(collection, (long)index);
}

double jyt_llvm_array_get_f64(JytValue *collection, int64_t index) {
  if (__builtin_expect(collection != NULL && ((uintptr_t)collection & 1u) == 0u &&
                       collection->kind == JYT_ARRAY && collection->as.array_value != NULL, 1)) {
    JytJsonArray *array = collection->as.array_value;
    if (__builtin_expect((uint64_t)index < (uint64_t)array->count &&
                         jyt_json_array_repr(array) == JYT_ARRAY_REPR_F64, 1)) {
      return array->storage.f64_items[(size_t)index];
    }
  }
  return jyt_llvm_array_get_f64_slow(collection, index);
}

__attribute__((noinline)) static int64_t jyt_llvm_array_get_bool_slow(JytValue *collection, int64_t index) {
  JytValue key = jyt_i64_to_value(index);
  JytValue *boxed = jyt_llvm_index_read_value(collection, &key);
  jyt_value_release(key);
  int64_t out = jyt_llvm_checked_bool_i64(boxed);
  jyt_llvm_release_value_ptr(boxed);
  return out;
}

int64_t jyt_llvm_array_get_bool(JytValue *collection, int64_t index) {
  if (__builtin_expect(collection != NULL && ((uintptr_t)collection & 1u) == 0u &&
                       collection->kind == JYT_ARRAY && collection->as.array_value != NULL, 1)) {
    JytJsonArray *array = collection->as.array_value;
    if (__builtin_expect((uint64_t)index < (uint64_t)array->count, 1)) {
      JytArrayRepr repr = jyt_json_array_repr(array);
      if (__builtin_expect(repr == JYT_ARRAY_REPR_BOOL, 1)) {
        return array->storage.bool_items[(size_t)index] ? 1 : 0;
      }
      if (repr == JYT_ARRAY_REPR_BOXED) {
        JytValue *elem = &array->storage.items[(size_t)index];
        if (elem->kind == JYT_BOOL) return elem->as.bool_value ? 1 : 0;
      }
    }
  }
  return jyt_llvm_array_get_bool_slow(collection, index);
}

JytValue *jyt_llvm_array_set_i64(JytValue *collection, int64_t index, int64_t value) {
  if (!collection) return jyt_llvm_box_value(jyt_nil());
  JYT_VALUE_SEMANTICS_VIOLATION_SITE(collection);  /* falsification-site array_set */
  JytValue receiver = *collection;
  if (__builtin_expect(receiver.kind == JYT_ARRAY, 1)) {
    jyt_alloc_count(JYT_SHARD_JSON_PUTS);
    JytJsonArray *source = receiver.as.array_value;
    if (__builtin_expect(!source || index < 0 || (uint64_t)index >= (uint64_t)source->count, 0)) {
      jyt_llvm_list_put_outside();
      return jyt_llvm_box_value(jyt_nil());
    }
    jyt_rc_write_decision(0);
    JytJsonArray *copy = jyt_json_array_clone(source);
    jyt_json_array_set_i64(copy, (size_t)index, value);
    return jyt_llvm_box_value(jyt_json_array_value_take(copy));
  }
  JytValue key = jyt_i64_to_value(index);
  JytValue val = jyt_i64_to_value(value);
  JytValue *out = jyt_llvm_json_put_value(collection, &key, &val);
  jyt_value_release(key);
  jyt_value_release(val);
  return out;
}

__attribute__((noinline)) static JytValue *jyt_llvm_array_set_i64_take_receiver_slow(JytValue *collection, int64_t index, int64_t value) {
  if (collection && collection->box_refs > 0u && collection->kind == JYT_ARRAY && collection->as.array_value != NULL) {
    JytJsonArray *source = collection->as.array_value;
    if (__builtin_expect(!jyt_array_fast_bypass &&
                         atomic_load_explicit(&jyt_concurrent_user_threads, memory_order_relaxed) == 0 &&
                         jyt_json_array_repr(source) == JYT_ARRAY_REPR_I64 &&
                         (uint64_t)index < (uint64_t)source->count, 1)) {
      jyt_fast_json_puts++;
      JytJsonArray *copy = jyt_json_array_clone(source);
      copy->storage.i64_items[(size_t)index] = value;
      jyt_llvm_release_value_ptr(collection);
      return jyt_llvm_box_value(jyt_json_array_value_take(copy));
    }
  }
  if (!collection || collection->box_refs || collection->kind != JYT_ARRAY) {
    JytValue *result = jyt_llvm_array_set_i64(collection, index, value);
    jyt_llvm_release_value_ptr(collection);
    return result;
  }
  jyt_box_assert_sole(collection, __func__);
  jyt_alloc_count(JYT_SHARD_JSON_PUTS);
  JytJsonArray *source = collection->as.array_value;
  if (__builtin_expect(!source || index < 0 || (uint64_t)index >= (uint64_t)source->count, 0)) {
    jyt_llvm_list_put_outside();
    jyt_llvm_release_value_ptr(collection);
    return jyt_llvm_box_value(jyt_nil());
  }
  if (__builtin_expect(jyt_rc_write_decision(jyt_rc_array_is_unique(source)), 1)) {
    jyt_json_array_set_i64(source, (size_t)index, value);
    return collection;
  }
  JytJsonArray *copy = jyt_json_array_clone(source);
  jyt_json_array_release(source);
  collection->as.array_value = copy;
  jyt_json_array_set_i64(copy, (size_t)index, value);
  return collection;
}

JytValue *jyt_llvm_array_set_i64_take_receiver(JytValue *collection, int64_t index, int64_t value) {
  if (__builtin_expect(!jyt_array_fast_bypass &&
                       atomic_load_explicit(&jyt_concurrent_user_threads, memory_order_relaxed) == 0 &&
                       collection != NULL && ((uintptr_t)collection & 1u) == 0u &&
                       collection->box_refs == 0 && collection->kind == JYT_ARRAY &&
                       collection->as.array_value != NULL, 1)) {
    JytJsonArray *arr = collection->as.array_value;
    if (__builtin_expect(jyt_rc_count_is_unique((size_t)arr->refs) && (uint64_t)index < (uint64_t)arr->count &&
                         jyt_json_array_repr(arr) == JYT_ARRAY_REPR_I64, 1)) {
      jyt_fast_json_puts++;
      arr->storage.i64_items[(size_t)index] = value;
      return collection;
    }
  }
  return jyt_llvm_array_set_i64_take_receiver_slow(collection, index, value);
}

JytValue *jyt_llvm_array_set_f64(JytValue *collection, int64_t index, double value) {
  if (!collection) return jyt_llvm_box_value(jyt_nil());
  JYT_VALUE_SEMANTICS_VIOLATION_SITE(collection);  /* falsification-site array_set */
  JytValue receiver = *collection;
  if (__builtin_expect(receiver.kind == JYT_ARRAY, 1)) {
    jyt_alloc_count(JYT_SHARD_JSON_PUTS);
    JytJsonArray *source = receiver.as.array_value;
    if (__builtin_expect(!source || index < 0 || (uint64_t)index >= (uint64_t)source->count, 0)) {
      jyt_llvm_list_put_outside();
      return jyt_llvm_box_value(jyt_nil());
    }
    if (__builtin_expect(!isfinite(value), 0)) {
      jyt_llvm_fail_float_not_finite();
      return jyt_llvm_box_value(jyt_nil());
    }
    JytValue cloned = jyt_value_clone(receiver);
    int inplace = 0;
    JytJsonArray *copy = jyt_json_array_for_write(cloned, &inplace);
    if (!inplace) jyt_value_release(cloned);
    jyt_json_array_set_f64_finite(copy, (size_t)index, value);
    return jyt_llvm_box_value(jyt_json_array_value_take(copy));
  }
  JytValue val = jyt_float(value);
  JytValue key = jyt_i64_to_value(index);
  JytValue *out = jyt_llvm_json_put_value(collection, &key, &val);
  jyt_value_release(key);
  jyt_value_release(val);
  return out;
}

__attribute__((noinline)) static JytValue *jyt_llvm_array_set_f64_take_receiver_slow(JytValue *collection, int64_t index, double value) {
  if (!collection || collection->box_refs || collection->kind != JYT_ARRAY) {
    JytValue *result = jyt_llvm_array_set_f64(collection, index, value);
    jyt_llvm_release_value_ptr(collection);
    return result;
  }
  jyt_box_assert_sole(collection, __func__);
  jyt_alloc_count(JYT_SHARD_JSON_PUTS);
  JytJsonArray *source = collection->as.array_value;
  if (__builtin_expect(!source || index < 0 || (uint64_t)index >= (uint64_t)source->count, 0)) {
    jyt_llvm_list_put_outside();
    jyt_llvm_release_value_ptr(collection);
    return jyt_llvm_box_value(jyt_nil());
  }
  if (__builtin_expect(!isfinite(value), 0)) {
    jyt_llvm_fail_float_not_finite();
    jyt_llvm_release_value_ptr(collection);
    return jyt_llvm_box_value(jyt_nil());
  }
  if (__builtin_expect(jyt_rc_write_decision(jyt_rc_array_is_unique(source)), 1)) {
    jyt_json_array_set_f64_finite(source, (size_t)index, value);
    return collection;
  }
  JytJsonArray *copy = jyt_json_array_clone(source);
  jyt_json_array_release(source);
  collection->as.array_value = copy;
  jyt_json_array_set_f64_finite(copy, (size_t)index, value);
  return collection;
}

JytValue *jyt_llvm_array_set_f64_take_receiver(JytValue *collection, int64_t index, double value) {
  if (__builtin_expect(!jyt_array_fast_bypass &&
                       atomic_load_explicit(&jyt_concurrent_user_threads, memory_order_relaxed) == 0 &&
                       isfinite(value) &&
                       collection != NULL && ((uintptr_t)collection & 1u) == 0u &&
                       collection->box_refs == 0 && collection->kind == JYT_ARRAY &&
                       collection->as.array_value != NULL, 1)) {
    JytJsonArray *arr = collection->as.array_value;
    if (__builtin_expect(jyt_rc_count_is_unique((size_t)arr->refs) && (uint64_t)index < (uint64_t)arr->count &&
                         jyt_json_array_repr(arr) == JYT_ARRAY_REPR_F64, 1)) {
      jyt_fast_json_puts++;
      arr->storage.f64_items[(size_t)index] = value;
      return collection;
    }
  }
  return jyt_llvm_array_set_f64_take_receiver_slow(collection, index, value);
}

JytValue *jyt_llvm_array_set_bool(JytValue *collection, int64_t index, int64_t value) {
  if (!collection) return jyt_llvm_box_value(jyt_nil());
  JYT_VALUE_SEMANTICS_VIOLATION_SITE(collection);  /* falsification-site array_set */
  JytValue receiver = *collection;
  if (__builtin_expect(receiver.kind == JYT_ARRAY, 1)) {
    jyt_alloc_count(JYT_SHARD_JSON_PUTS);
    JytJsonArray *source = receiver.as.array_value;
    if (__builtin_expect(!source || index < 0 || (uint64_t)index >= (uint64_t)source->count, 0)) {
      jyt_llvm_list_put_outside();
      return jyt_llvm_box_value(jyt_nil());
    }
    JytValue cloned = jyt_value_clone(receiver);
    int inplace = 0;
    JytJsonArray *copy = jyt_json_array_for_write(cloned, &inplace);
    if (!inplace) jyt_value_release(cloned);
    jyt_json_array_set_take(copy, (size_t)index, jyt_bool(value != 0));
    return jyt_llvm_box_value(jyt_json_array_value_take(copy));
  }
  JytValue key = jyt_i64_to_value(index);
  JytValue val = jyt_bool(value != 0);
  JytValue *out = jyt_llvm_json_put_value(collection, &key, &val);
  jyt_value_release(key);
  return out;
}

__attribute__((noinline)) static JytValue *jyt_llvm_array_set_bool_take_receiver_slow(JytValue *collection, int64_t index, int64_t value) {
  if (!collection || collection->box_refs || collection->kind != JYT_ARRAY) {
    JytValue *result = jyt_llvm_array_set_bool(collection, index, value);
    jyt_llvm_release_value_ptr(collection);
    return result;
  }
  jyt_box_assert_sole(collection, __func__);
  jyt_alloc_count(JYT_SHARD_JSON_PUTS);
  JytJsonArray *source = collection->as.array_value;
  if (__builtin_expect(!source || index < 0 || (uint64_t)index >= (uint64_t)source->count, 0)) {
    jyt_llvm_list_put_outside();
    jyt_llvm_release_value_ptr(collection);
    return jyt_llvm_box_value(jyt_nil());
  }
  if (__builtin_expect(jyt_rc_write_decision(jyt_rc_array_is_unique(source)), 1)) {
    jyt_json_array_set_take(source, (size_t)index, jyt_bool(value != 0));
    return collection;
  }
  JytJsonArray *copy = jyt_json_array_clone(source);
  jyt_json_array_release(source);
  collection->as.array_value = copy;
  jyt_json_array_set_take(copy, (size_t)index, jyt_bool(value != 0));
  return collection;
}

JytValue *jyt_llvm_array_set_bool_take_receiver(JytValue *collection, int64_t index, int64_t value) {
  if (__builtin_expect(!jyt_array_fast_bypass &&
                       atomic_load_explicit(&jyt_concurrent_user_threads, memory_order_relaxed) == 0 &&
                       collection != NULL && ((uintptr_t)collection & 1u) == 0u &&
                       collection->box_refs == 0 && collection->kind == JYT_ARRAY &&
                       collection->as.array_value != NULL, 1)) {
    JytJsonArray *arr = collection->as.array_value;
    if (__builtin_expect(jyt_rc_count_is_unique((size_t)arr->refs) && (uint64_t)index < (uint64_t)arr->count, 1)) {
      JytArrayRepr repr = jyt_json_array_repr(arr);
      if (__builtin_expect(repr == JYT_ARRAY_REPR_BOOL, 1)) {
        jyt_fast_json_puts++;
        arr->storage.bool_items[(size_t)index] = value ? 1u : 0u;
        return collection;
      }
      if (repr == JYT_ARRAY_REPR_BOXED) {
        JytValue *elem = &arr->storage.items[(size_t)index];
        if (elem->kind == JYT_BOOL || elem->kind == JYT_NIL ||
            elem->kind == JYT_INT || elem->kind == JYT_FLOAT) {
          jyt_fast_json_puts++;
          elem->kind = JYT_BOOL;
          elem->as.bool_value = (value != 0);
          return collection;
        }
      }
    }
  }
  return jyt_llvm_array_set_bool_take_receiver_slow(collection, index, value);
}

JytValue *jyt_llvm_array_push_i64(JytValue *collection, int64_t value) {
  if (!collection) return jyt_llvm_box_value(jyt_nil());
  JYT_VALUE_SEMANTICS_VIOLATION_SITE(collection);  /* falsification-site array_push */
  if (__builtin_expect(collection->kind == JYT_ARRAY, 1)) {
    JytValue cloned = jyt_value_clone(*collection);
    if (!cloned.as.array_value) cloned.as.array_value = jyt_json_array_new();
    cloned = jyt_rc_cow_unshare_array(cloned);
    jyt_json_array_append_i64(cloned.as.array_value, value);
    return jyt_llvm_box_value(cloned);
  }
  return jyt_llvm_box_value(jyt_json_push(jyt_value_clone(*collection), jyt_i64_to_value(value)));
}

__attribute__((noinline)) static JytValue *jyt_llvm_array_push_i64_owned_slow(JytValue *collection, int64_t value) {
  if (!collection || collection->box_refs) {
    JytValue *result = jyt_llvm_array_push_i64(collection, value);
    jyt_llvm_release_value_ptr(collection);
    return result;
  }
  jyt_box_assert_sole(collection, __func__);
  if (__builtin_expect(collection->kind == JYT_ARRAY, 1)) {
    if (!collection->as.array_value) collection->as.array_value = jyt_json_array_new();
    JytJsonArray *arr = collection->as.array_value;
    if (__builtin_expect(jyt_rc_write_decision(jyt_rc_array_is_unique(arr)), 1)) {
      jyt_json_array_append_i64(arr, value);
      return collection;
    }
    JytJsonArray *copy = jyt_json_array_clone(arr);
    jyt_json_array_release(arr);
    collection->as.array_value = copy;
    jyt_json_array_append_i64(copy, value);
    return collection;
  }
  JytValue incoming = *collection;
  jyt_box_store(collection, jyt_nil());
  jyt_box_store(collection, jyt_json_push(incoming, jyt_i64_to_value(value)));
  return collection;
}

JytValue *jyt_llvm_array_push_i64_owned(JytValue *collection, int64_t value) {
  if (__builtin_expect(!jyt_array_fast_bypass &&
                       atomic_load_explicit(&jyt_concurrent_user_threads, memory_order_relaxed) == 0 &&
                       collection != NULL && ((uintptr_t)collection & 1u) == 0u &&
                       collection->box_refs == 0 && collection->kind == JYT_ARRAY &&
                       collection->as.array_value != NULL, 1)) {
    JytJsonArray *arr = collection->as.array_value;
    if (__builtin_expect(jyt_rc_count_is_unique((size_t)arr->refs) && jyt_json_array_repr(arr) == JYT_ARRAY_REPR_I64 &&
                         arr->storage.i64_items != NULL && arr->count < jyt_json_array_capacity(arr), 1)) {
      jyt_fast_array_appends++;
      arr->storage.i64_items[arr->count++] = value;
      return collection;
    }
  }
  return jyt_llvm_array_push_i64_owned_slow(collection, value);
}

JytValue *jyt_llvm_array_push_i64_take_receiver(JytValue *collection, int64_t value) {
  if (!collection || collection->box_refs) {
    JytValue *result = jyt_llvm_array_push_i64(collection, value);
    jyt_llvm_release_value_ptr(collection);
    return result;
  }
  return jyt_llvm_array_push_i64_owned(collection, value);
}

JytValue *jyt_llvm_array_push_str(JytValue *collection, const JytStr *value) {
  if (!collection || !value) return jyt_llvm_box_value(jyt_nil());
  JYT_VALUE_SEMANTICS_VIOLATION_SITE(collection);
  JytValue sv = {0};
  jyt_value_set_str_consume(&sv, jyt_str_to_owned(value));
  if (__builtin_expect(collection->kind == JYT_ARRAY, 1)) {
    JytValue cloned = jyt_value_clone(*collection);
    if (!cloned.as.array_value) cloned.as.array_value = jyt_json_array_new();
    cloned = jyt_rc_cow_unshare_array(cloned);
    jyt_json_array_append_take(cloned.as.array_value, sv);
    return jyt_llvm_box_value(cloned);
  }
  return jyt_llvm_box_value(jyt_json_push(jyt_value_clone(*collection), sv));
}

__attribute__((noinline)) static JytValue *jyt_llvm_array_push_str_owned_slow(JytValue *collection, const JytStr *value) {
  if (!collection || !value || collection->box_refs) {
    JytValue *result = jyt_llvm_array_push_str(collection, value);
    jyt_llvm_release_value_ptr(collection);
    return result;
  }
  jyt_box_assert_sole(collection, __func__);
  JytValue sv = {0};
  jyt_value_set_str_consume(&sv, jyt_str_to_owned(value));
  if (__builtin_expect(collection->kind == JYT_ARRAY, 1)) {
    if (!collection->as.array_value) collection->as.array_value = jyt_json_array_new();
    JytJsonArray *arr = collection->as.array_value;
    if (__builtin_expect(jyt_rc_write_decision(jyt_rc_array_is_unique(arr)), 1)) {
      jyt_json_array_append_take(arr, sv);
      return collection;
    }
    JytJsonArray *copy = jyt_json_array_clone(arr);
    jyt_json_array_release(arr);
    collection->as.array_value = copy;
    jyt_json_array_append_take(copy, sv);
    return collection;
  }
  JytValue incoming = *collection;
  jyt_box_store(collection, jyt_nil());
  jyt_box_store(collection, jyt_json_push(incoming, sv));
  return collection;
}

JytValue *jyt_llvm_array_push_str_owned(JytValue *collection, const JytStr *value) {
  if (__builtin_expect(!jyt_array_fast_bypass &&
                       atomic_load_explicit(&jyt_concurrent_user_threads, memory_order_relaxed) == 0 &&
                       collection != NULL && value != NULL && ((uintptr_t)collection & 1u) == 0u &&
                       collection->box_refs == 0 && collection->kind == JYT_ARRAY &&
                       collection->as.array_value != NULL, 1)) {
    JytJsonArray *arr = collection->as.array_value;
    if (__builtin_expect(jyt_rc_count_is_unique((size_t)arr->refs) && jyt_json_array_repr(arr) == JYT_ARRAY_REPR_BOXED &&
                         arr->storage.items != NULL && arr->count < jyt_json_array_capacity(arr), 1)) {
      JytValue sv = {0};
      jyt_value_set_str_consume(&sv, jyt_str_to_owned(value));
      jyt_fast_array_appends++;
      arr->storage.items[arr->count++] = sv;
      return collection;
    }
  }
  return jyt_llvm_array_push_str_owned_slow(collection, value);
}

JytValue *jyt_llvm_array_push_str_take_receiver(JytValue *collection, const JytStr *value) {
  if (!collection || !value || collection->box_refs) {
    JytValue *result = jyt_llvm_array_push_str(collection, value);
    jyt_llvm_release_value_ptr(collection);
    return result;
  }
  return jyt_llvm_array_push_str_owned(collection, value);
}

int64_t jyt_llvm_value_equal_str_i64(JytValue *left, const JytStr *right) {
  if (__builtin_expect(!left || !right || left->kind != JYT_STRING, 0)) return 0;
  JytStr ls = jyt_value_to_heystr_borrowed(left);
  return jyt_str_eq(&ls, right) ? 1 : 0;
}

int64_t jyt_llvm_value_not_equal_str_i64(JytValue *left, const JytStr *right) {
  return jyt_llvm_value_equal_str_i64(left, right) ? 0 : 1;
}

JytValue *jyt_llvm_array_push_f64(JytValue *collection, double value) {
  if (!collection) return jyt_llvm_box_value(jyt_nil());
  JYT_VALUE_SEMANTICS_VIOLATION_SITE(collection);  /* falsification-site array_push */
  if (__builtin_expect(!isfinite(value), 0)) {
    jyt_llvm_fail_float_not_finite();
    return jyt_llvm_box_value(jyt_nil());
  }
  if (__builtin_expect(collection->kind == JYT_ARRAY, 1)) {
    JytValue cloned = jyt_value_clone(*collection);
    if (!cloned.as.array_value) cloned.as.array_value = jyt_json_array_new();
    cloned = jyt_rc_cow_unshare_array(cloned);
    jyt_json_array_append_f64_finite(cloned.as.array_value, value);
    return jyt_llvm_box_value(cloned);
  }
  return jyt_llvm_box_value(jyt_json_push(jyt_value_clone(*collection), jyt_f64_to_value_unchecked(value)));
}

__attribute__((noinline)) static JytValue *jyt_llvm_array_push_f64_owned_slow(JytValue *collection, double value) {
  if (!collection || collection->box_refs) {
    JytValue *result = jyt_llvm_array_push_f64(collection, value);
    jyt_llvm_release_value_ptr(collection);
    return result;
  }
  jyt_box_assert_sole(collection, __func__);
  if (__builtin_expect(!isfinite(value), 0)) {
    jyt_llvm_fail_float_not_finite();
    jyt_value_release(*collection);
    jyt_box_store(collection, jyt_nil());
    return collection;
  }
  if (__builtin_expect(collection->kind == JYT_ARRAY, 1)) {
    if (!collection->as.array_value) collection->as.array_value = jyt_json_array_new();
    JytJsonArray *arr = collection->as.array_value;
    if (__builtin_expect(jyt_rc_write_decision(jyt_rc_array_is_unique(arr)), 1)) {
      jyt_json_array_append_f64_finite(arr, value);
      return collection;
    }
    JytJsonArray *copy = jyt_json_array_clone(arr);
    jyt_json_array_release(arr);
    collection->as.array_value = copy;
    jyt_json_array_append_f64_finite(copy, value);
    return collection;
  }
  JytValue incoming = *collection;
  jyt_box_store(collection, jyt_nil());
  jyt_box_store(collection, jyt_json_push(incoming, jyt_f64_to_value_unchecked(value)));
  return collection;
}

JytValue *jyt_llvm_array_push_f64_owned(JytValue *collection, double value) {
  if (__builtin_expect(!jyt_array_fast_bypass &&
                       atomic_load_explicit(&jyt_concurrent_user_threads, memory_order_relaxed) == 0 &&
                       isfinite(value) &&
                       collection != NULL && ((uintptr_t)collection & 1u) == 0u &&
                       collection->box_refs == 0 && collection->kind == JYT_ARRAY &&
                       collection->as.array_value != NULL, 1)) {
    JytJsonArray *arr = collection->as.array_value;
    if (__builtin_expect(jyt_rc_count_is_unique((size_t)arr->refs) && jyt_json_array_repr(arr) == JYT_ARRAY_REPR_F64 &&
                         arr->storage.f64_items != NULL && arr->count < jyt_json_array_capacity(arr), 1)) {
      jyt_fast_array_appends++;
      arr->storage.f64_items[arr->count++] = value;
      return collection;
    }
  }
  return jyt_llvm_array_push_f64_owned_slow(collection, value);
}

JytValue *jyt_llvm_array_push_f64_take_receiver(JytValue *collection, double value) {
  if (!collection || collection->box_refs) {
    JytValue *result = jyt_llvm_array_push_f64(collection, value);
    jyt_llvm_release_value_ptr(collection);
    return result;
  }
  if (__builtin_expect(!isfinite(value), 0)) {
    jyt_llvm_fail_float_not_finite();
    jyt_llvm_release_value_ptr(collection);
    return jyt_llvm_box_value(jyt_nil());
  }
  return jyt_llvm_array_push_f64_owned(collection, value);
}

JytValue *jyt_llvm_array_push_bool(JytValue *collection, int64_t value) {
  if (!collection) return jyt_llvm_box_value(jyt_nil());
  JYT_VALUE_SEMANTICS_VIOLATION_SITE(collection);  /* falsification-site array_push */
  JytValue bv = jyt_bool(value != 0);
  if (__builtin_expect(collection->kind == JYT_ARRAY, 1)) {
    JytValue cloned = jyt_value_clone(*collection);
    if (!cloned.as.array_value) cloned.as.array_value = jyt_json_array_new();
    cloned = jyt_rc_cow_unshare_array(cloned);
    jyt_json_array_append_take(cloned.as.array_value, bv);
    return jyt_llvm_box_value(cloned);
  }
  return jyt_llvm_box_value(jyt_json_push(jyt_value_clone(*collection), bv));
}

__attribute__((noinline)) static JytValue *jyt_llvm_array_push_bool_owned_slow(JytValue *collection, int64_t value) {
  if (!collection || collection->box_refs) {
    JytValue *result = jyt_llvm_array_push_bool(collection, value);
    jyt_llvm_release_value_ptr(collection);
    return result;
  }
  jyt_box_assert_sole(collection, __func__);
  JytValue bv = jyt_bool(value != 0);
  if (__builtin_expect(collection->kind == JYT_ARRAY, 1)) {
    if (!collection->as.array_value) collection->as.array_value = jyt_json_array_new();
    JytJsonArray *arr = collection->as.array_value;
    if (__builtin_expect(jyt_rc_write_decision(jyt_rc_array_is_unique(arr)), 1)) {
      jyt_json_array_append_take(arr, bv);
      return collection;
    }
    JytJsonArray *copy = jyt_json_array_clone(arr);
    jyt_json_array_release(arr);
    collection->as.array_value = copy;
    jyt_json_array_append_take(copy, bv);
    return collection;
  }
  JytValue incoming = *collection;
  jyt_box_store(collection, jyt_nil());
  jyt_box_store(collection, jyt_json_push(incoming, bv));
  return collection;
}

JytValue *jyt_llvm_array_push_bool_owned(JytValue *collection, int64_t value) {
  if (__builtin_expect(!jyt_array_fast_bypass &&
                       atomic_load_explicit(&jyt_concurrent_user_threads, memory_order_relaxed) == 0 &&
                       collection != NULL && ((uintptr_t)collection & 1u) == 0u &&
                       collection->box_refs == 0 && collection->kind == JYT_ARRAY &&
                       collection->as.array_value != NULL, 1)) {
    JytJsonArray *arr = collection->as.array_value;
    if (__builtin_expect(jyt_rc_count_is_unique((size_t)arr->refs) && jyt_json_array_repr(arr) == JYT_ARRAY_REPR_BOOL &&
                         arr->storage.bool_items != NULL && arr->count < jyt_json_array_capacity(arr), 1)) {
      jyt_fast_array_appends++;
      arr->storage.bool_items[arr->count++] = value ? 1u : 0u;
      return collection;
    }
  }
  return jyt_llvm_array_push_bool_owned_slow(collection, value);
}

JytValue *jyt_llvm_array_push_bool_take_receiver(JytValue *collection, int64_t value) {
  if (!collection || collection->box_refs) {
    JytValue *result = jyt_llvm_array_push_bool(collection, value);
    jyt_llvm_release_value_ptr(collection);
    return result;
  }
  return jyt_llvm_array_push_bool_owned(collection, value);
}

/* Track C2: persistent owned-JytString self-append accumulator (Phase 2).
   For a compiler-LICENSED unique self-append accumulator (`let s=''`, every
   reassignment `set s = s + piece`, name-safe), the emitter holds a persistent
   owned JytString box in the slot and lowers `set s = s + piece` here instead of
   through jyt_llvm_concat_string. Mirrors the json_push_*_owned discipline EXACTLY:
   jyt_add CONSUMES its left operand `*s` and -- for a sole-owned full-window
   JYT_STRING -- repurposes that backing IN PLACE via the geometric fast path
   (`if (left.kind == JYT_STRING && right.kind == JYT_STRING) {`, in jyt_add in jyt_rt_bigint.c). jyt_box_store overwrites *s WITHOUT releasing the old value
   (already consumed by jyt_add) and PRESERVES box_refs, so there is no double-free
   and no UAF. The box is freed exactly once at scope end (epilogue), never here. */

/* JytValue-piece overload: the piece is a boxed str value the caller still owns,
   so clone it (borrow) before feeding jyt_add, which consumes what we hand it. */

JytValue *jyt_llvm_json_delete_value(JytValue *collection, JytValue *key) {
  if (!collection || !key) return jyt_llvm_box_value(jyt_nil());
  JYT_VALUE_SEMANTICS_VIOLATION_SITE(collection);  /* falsification-site delete */
  return jyt_llvm_box_value(jyt_json_delete(jyt_value_clone(*collection), jyt_value_clone(*key)));
}

/* jyt_llvm_says/print/warn_value live in jyt_rt_errors.c (rt_core);
 * jyt_llvm_crypto_* lives in pal_crypto.c; jyt_llvm_net_* live in pal_net_tls.c. */

JYT_RT_INTERNAL JytValue jyt_io_target_value(const char *kind, JytValue a, JytValue b) {
  JytJsonObject *object = jyt_json_object_new();
  jyt_json_object_set_take(object, "io", jyt_string(kind));
  if (strcmp(kind, "file") == 0) {
    jyt_json_object_set_take(object, "path", jyt_value_clone(a));
    jyt_json_object_set_take(object, "mode", b.kind == JYT_NIL ? jyt_string("r") : jyt_value_clone(b));
  } else if (strcmp(kind, "pipe") == 0) {
    jyt_json_object_set_take(object, "command", jyt_value_clone(a));
    jyt_json_object_set_take(object, "mode", b.kind == JYT_NIL ? jyt_string("r") : jyt_value_clone(b));
  } else if (strcmp(kind, "socket") == 0) {
    jyt_json_object_set_take(object, "host", jyt_value_clone(a));
    jyt_json_object_set_take(object, "port", jyt_value_clone(b));
  } else if (strcmp(kind, "buffer") == 0) {
    jyt_json_object_set_take(object, "contents", jyt_string(""));
  }
  return jyt_json_value_take(object);
}

JytValue *jyt_llvm_to_s_borrowed_value(JytValue *value) {
  /* The semantic builtin consumes its payload. Clone the borrowed caller's
   * payload first, then put its owned result in an independent owning box. */
  return jyt_llvm_box_value(jyt_to_s_builtin(value ? jyt_value_clone(*value) : jyt_nil()));
}

JytStr jyt_llvm_to_s_value_string(JytValue *value) {
  /* The semantic conversion consumes its input and returns an owning String.
   * Clone the borrowed payload, then move that result credit into the value ABI.
   * In particular, a String keeps its counted bytes and an independent retain. */
  JytValue converted = jyt_to_s_builtin(value ? jyt_value_clone(*value) : jyt_nil());
  JytStr out = jyt_value_to_heystr_owned(&converted);
  jyt_value_release(converted);
  return out;
}

/* The semantic two-argument conversion consumes both inputs. This physical
 * entry borrows both caller carriers, so the shared validator receives clones
 * and observes the base's original tag before any numeric conversion. */
long jyt_llvm_value_to_i_boxed_base64(JytValue *value, JytValue *base) {
  JytValue converted = jyt_to_i_base_builtin(value ? jyt_value_clone(*value) : jyt_nil(),
                                            base ? jyt_value_clone(*base) : jyt_nil());
  long result = converted.kind == JYT_INT ? converted.as.int_value : 0;
  jyt_value_release(converted);
  return result;
}

long jyt_llvm_value_to_i_base64(JytValue *value, long base) {
  if (base != 0 && (base < 2 || base > 36)) {
    jyt_runtime_error("to_i base must be 0 or an integer between 2 and 36");
    return 0;
  }
  if (!value) return 0;
  JytValue viewed = *value;
  if (viewed.kind != JYT_STRING) {
    jyt_runtime_error("to_i with a base expects a string");
    return 0;
  }
  return jyt_text_to_i64_strict(jyt_string_value_data(&viewed), jyt_string_value_length(&viewed), (int)base);
}

JytValue *jyt_llvm_int_cast_borrowed_value(JytValue *value) {
  return jyt_llvm_box_value(jyt_to_i_builtin(value ? jyt_value_clone(*value) : jyt_nil()));
}

JytValue *jyt_llvm_int_cast_base_borrowed_value(JytValue *value, JytValue *base) {
  return jyt_llvm_box_value(jyt_to_i_base_builtin(value ? jyt_value_clone(*value) : jyt_nil(),
                                                  base ? jyt_value_clone(*base) : jyt_nil()));
}

int64_t jyt_llvm_str_to_i64(const JytStr *text) {
  if (!text) return 0;
  return (int64_t)jyt_text_to_i64_strict(jyt_str_data(text), jyt_str_length(text), 10);
}

int64_t jyt_llvm_str_to_i_base_i64(const JytStr *text, int64_t base) {
  if (base != 0 && (base < 2 || base > 36)) {
    jyt_runtime_error("to_i base must be 0 or an integer between 2 and 36");
    return 0;
  }
  if (!text) return 0;
  return (int64_t)jyt_text_to_i64_strict(jyt_str_data(text), jyt_str_length(text), (int)base);
}

JytValue *jyt_llvm_str_to_mi(const JytStr *text) {
  if (!text) return jyt_mi_encode_inline(0);
  return jyt_value_to_mi_consume(jyt_text_to_int_strict(jyt_str_data(text), jyt_str_length(text), 10));
}

JytValue *jyt_llvm_str_to_i_base_mi(const JytStr *text, int64_t base) {
  if (base != 0 && (base < 2 || base > 36)) {
    jyt_runtime_error("to_i base must be 0 or an integer between 2 and 36");
    return jyt_mi_encode_inline(0);
  }
  if (!text) return jyt_mi_encode_inline(0);
  return jyt_value_to_mi_consume(jyt_text_to_int_strict(jyt_str_data(text), jyt_str_length(text), (int)base));
}

JytValue *jyt_llvm_int_cast_mi(JytValue *value) {
  if (!value) return jyt_mi_encode_inline(0);
  if (value->kind == JYT_INT) {
    int64_t v = (int64_t)value->as.int_value;
    if (__builtin_expect(jyt_i64_fits_mi(v), 1)) return jyt_mi_encode_inline(v);
    return jyt_value_to_mi_consume(jyt_int(value->as.int_value));
  }
  if (value->kind == JYT_BOOL) return jyt_mi_encode_inline(value->as.bool_value ? 1 : 0);
  if (value->kind == JYT_STRING) {
    return jyt_value_to_mi_consume(jyt_text_to_int_strict(jyt_string_value_data(value), jyt_string_value_length(value), 10));
  }
  if (value->kind == JYT_FLOAT) {
    return jyt_value_to_mi_consume(jyt_int_from_double_trunc(value->as.float_value));
  }
  return jyt_value_to_mi_consume(jyt_to_i_builtin(jyt_value_clone(*value)));
}

JytValue *jyt_llvm_int_cast_base_i64_mi(JytValue *value, int64_t base) {
  if (base != 0 && (base < 2 || base > 36)) {
    jyt_runtime_error("to_i base must be 0 or an integer between 2 and 36");
    return jyt_mi_encode_inline(0);
  }
  if (!value) return jyt_mi_encode_inline(0);
  if (value->kind != JYT_STRING) {
    jyt_runtime_error("to_i with a base expects a string");
    return jyt_mi_encode_inline(0);
  }
  return jyt_value_to_mi_consume(jyt_text_to_int_strict(jyt_string_value_data(value), jyt_string_value_length(value), (int)base));
}

JytValue *jyt_llvm_int_cast_base_mi(JytValue *value, JytValue *base) {
  return jyt_value_to_mi_consume(jyt_to_i_base_builtin(value ? jyt_value_clone(*value) : jyt_nil(),
                                                       base ? jyt_value_clone(*base) : jyt_nil()));
}

JYT_RT_INTERNAL void jyt_value_prepare_global_share(JytValue *value) {
  if (!value || ((uintptr_t)value & 1u) != 0u) return;
  if (value->kind == JYT_STRING) {
    if (jyt_value_str_is_owned_sds(value)) {
      jyt_string_backing_mark_shared(jyt_sds_header(jyt_string_value_data(value)));
    }
    return;
  }
  if (value->kind == JYT_JSON && value->as.json_value) {
    JytJsonObject *obj = value->as.json_value;
    uint32_t refs = __atomic_load_n(&obj->refs, __ATOMIC_ACQUIRE);
    if (refs >= JYT_IMMORTAL_REFS32 || (refs & JYT_RC_SHARED_ATOMIC_BIT32) != 0u) return;
    if (jyt_json_object_is_flat(obj)) {
      const JytFlatRecordDesc *desc = jyt_json_flat_desc(obj);
      if (!obj->shape_id) {
        obj->shape_id = jyt_shaped_keys_shape_id(desc->keys, obj->count);
      }
      if ((desc->flags & 1u) != 0u) {
        for (uint32_t i = 0; i < obj->count; i++) {
          if (desc->slot_kinds[i] == JYT_FLAT_SLOT_VALUE) {
            JytValue *child = (JytValue *)(void *)((unsigned char *)obj + desc->offsets[i]);
            if (child->kind == JYT_JSON || child->kind == JYT_ARRAY || child->kind == JYT_STRING ||
                child->kind == JYT_CALLABLE || child->kind == JYT_ACTOR_DEFINITION) {
              jyt_value_prepare_global_share(child);
            }
          }
        }
      }
    } else if (!jyt_json_object_is_shaped(obj)) {
      if (!obj->index && obj->count >= JYT_JSON_INDEX_THRESHOLD) jyt_json_index_build(obj);
      if (!obj->shape_id) jyt_json_object_refresh_shape(obj);
      for (uint32_t i = 0; i < obj->count; i++) {
        if (!obj->keys_borrowed && obj->entries[i].key) {
          jyt_string_backing_mark_shared(jyt_sds_header(obj->entries[i].key));
        }
        JytValue *child = &obj->entries[i].value;
        if (child->kind == JYT_JSON || child->kind == JYT_ARRAY || child->kind == JYT_STRING ||
            child->kind == JYT_CALLABLE || child->kind == JYT_ACTOR_DEFINITION) {
          jyt_value_prepare_global_share(child);
        }
      }
    } else {
      if (!obj->shape_id) {
        obj->shape_id = jyt_shaped_keys_shape_id(jyt_json_shaped_keys(obj), obj->count);
      }
      JytValue *vals = jyt_json_shaped_values(obj);
      for (uint32_t i = 0; i < obj->count; i++) {
        if (vals[i].kind == JYT_JSON || vals[i].kind == JYT_ARRAY || vals[i].kind == JYT_STRING ||
            vals[i].kind == JYT_CALLABLE || vals[i].kind == JYT_ACTOR_DEFINITION) {
          jyt_value_prepare_global_share(&vals[i]);
        }
      }
    }
    __atomic_fetch_or(&obj->refs, JYT_RC_SHARED_ATOMIC_BIT32, __ATOMIC_RELEASE);
  } else if (value->kind == JYT_ARRAY && value->as.array_value) {
    JytJsonArray *arr = value->as.array_value;
    size_t refs = __atomic_load_n(&arr->refs, __ATOMIC_ACQUIRE);
    if (refs >= JYT_IMMORTAL_REFS_SZ || (refs & JYT_RC_SHARED_ATOMIC_BIT_SZ) != 0u) return;
    JytArrayRepr arr_repr = jyt_json_array_repr(arr);
    if (arr_repr == JYT_ARRAY_REPR_BOXED && arr->storage.items) {
      for (size_t i = 0; i < arr->count; i++) {
        JytValue *elem = &arr->storage.items[i];
        if (elem->kind == JYT_JSON || elem->kind == JYT_ARRAY || elem->kind == JYT_STRING ||
            elem->kind == JYT_CALLABLE || elem->kind == JYT_ACTOR_DEFINITION) {
          jyt_value_prepare_global_share(elem);
        }
      }
    } else if (arr_repr == JYT_ARRAY_REPR_RECORD && arr->storage.rec_buf && arr->storage.rec_buf->has_managed) {
      const JytRecordArrayBuf *buf = arr->storage.rec_buf;
      unsigned char *base = jyt_record_array_data(buf);
      if (buf->desc) {
        const JytFlatRecordDesc *desc = buf->desc;
        for (size_t i = 0; i < arr->count; i++) {
          unsigned char *row = base + i * (size_t)buf->elem_bytes;
          for (uint32_t k = 0; k < buf->field_count; k++) {
            if (desc->slot_kinds[k] == JYT_FLAT_SLOT_VALUE) {
              JytValue *sv = (JytValue *)(void *)(row + desc->offsets[k] - JYT_JSON_SHAPED_VALUES_OFFSET);
              if (sv->kind == JYT_JSON || sv->kind == JYT_ARRAY || sv->kind == JYT_STRING ||
                  sv->kind == JYT_CALLABLE || sv->kind == JYT_ACTOR_DEFINITION) {
                jyt_value_prepare_global_share(sv);
              }
            }
          }
        }
      } else {
        JytValue *vals = (JytValue *)(void *)base;
        size_t total = arr->count * (size_t)buf->field_count;
        for (size_t i = 0; i < total; i++) {
          if (vals[i].kind == JYT_JSON || vals[i].kind == JYT_ARRAY || vals[i].kind == JYT_STRING ||
              vals[i].kind == JYT_CALLABLE || vals[i].kind == JYT_ACTOR_DEFINITION) {
            jyt_value_prepare_global_share(&vals[i]);
          }
        }
      }
    }
    __atomic_fetch_or(&arr->refs, JYT_RC_SHARED_ATOMIC_BIT_SZ, __ATOMIC_RELEASE);
  } else if ((value->kind == JYT_CALLABLE || value->kind == JYT_ACTOR_DEFINITION) && value->as.callable_value) {
    jyt_value_prepare_global_share(&value->as.callable_value->environment);
  }
}

JytValue *jyt_llvm_bool_borrowed_value(JytValue *value) {
  return jyt_llvm_box_value(jyt_bool(value ? jyt_truthy(*value) : 0));
}

long jyt_llvm_bool_cast_i64(JytValue *value) {
  return value ? (long)jyt_truthy(*value) : 0L;
}

/* NUMERIC conversion only -- `if <cond>` must lower through jyt_llvm_truthy_i64: strings/arrays/objects/bytes/callables convert to 0 here but are TRUTHY in Hey. */
long jyt_llvm_value_to_i64(JytValue *value) {
  JytValue viewed;
  if (!value) return 0;
  if (value->kind == JYT_INT) return value->as.int_value;  /* an Int is never a borrow; skip the peek */
  /* R5b: a live borrow reads through to the field it borrows; operands are BORROWED, and releasing the view would free the exact node's own field storage. */
  viewed = *value;
  value = &viewed;
  if (value->kind == JYT_INT) return value->as.int_value;
  if (value->kind == JYT_BOOL) return value->as.bool_value ? 1 : 0;
  if (value->kind == JYT_FLOAT) return (long)value->as.float_value;
  if (value->kind == JYT_STRING) return jyt_text_to_i64_strict(jyt_string_value_data(value), jyt_string_value_length(value), 10);
  /* A big Int has no i64 value: a site that needs one fails fast instead of reading a made-up number. */
  if (value->kind == JYT_BIGINT) jyt_runtime_error("integer does not fit in 64 bits where a 64-bit integer is required");
  return 0;
}

/* jyt_llvm_value_to_i64(jyt_llvm_json_dot_property_value(object, name)) without minting the box: an own
 * JSON field converts in place; anything else takes the same dot_property path and releases its box. */
long jyt_llvm_dot_property_i64(JytValue *object, const char *name) {
  if (!object || !name) return 0;
  if (object->kind == JYT_JSON) {
    JytValue *own = jyt_json_find_value(object->as.json_value, name);
    if (own) return jyt_llvm_value_to_i64(own);
  }
  JytValue *boxed = jyt_llvm_json_dot_property_value(object, name);
  long out = jyt_llvm_value_to_i64(boxed);
  jyt_llvm_release_value_ptr(boxed);
  return out;
}

/* =========================================================================
 * Per-call-site shape_id inline-cache (IC) field reads & writes
 *
 * Read / overwrite IC encoding (bit 63 == 0):
 *   bits 63..32: ic_tag = (shape_id << 1) | is_shaped   (>= 2u when shape_id != 0)
 *   bits 31..0 : slot_index (0..count-1) or JYT_IC_ABSENT_SLOT (0xffffffffu)
 *
 * Append-transition IC encoding (bit 63 == 1, general unshaped records only):
 *   bit  63    : 1
 *   bits 62..32: parent_shape_id (1..0x3fffffff)
 *   bits 31..0 : child_shape_id  (1..0x3fffffff)
 * ========================================================================= */
#define JYT_IC_ABSENT_SLOT 0xffffffffu
#define JYT_IC_APPEND_BIT  ((uint64_t)1u << 63)
#define JYT_IC_FLAT_BIT    ((uint64_t)1u << 62)

static const JytValue jyt_immortal_nil_box = { .kind = JYT_NIL, .box_refs = JYT_IMMORTAL_REFS32 };

static inline uint32_t jyt_json_object_ic_tag(const JytJsonObject *obj) {
  if (jyt_json_object_is_flat(obj)) return 0u;
  return (obj->shape_id << 1) | ((obj->capacity & JYT_JSON_SHAPED_FLAG) != 0);
}

static JytValue *jyt_json_find_value_slot_range(JytJsonObject *object, const char *key, size_t length, uint32_t *slot_out) {
  if (!object || !key) return NULL;
  if (jyt_json_object_is_shaped(object)) {
    const char *const *keys = jyt_json_shaped_keys(object);
    for (uint32_t i = 0; i < object->count; i++) {
      if (jyt_json_shaped_key_equal(keys[i], key, length)) {
        if (slot_out) *slot_out = i;
        return &jyt_json_shaped_values(object)[i];
      }
    }
    return NULL;
  }
  if (jyt_json_object_is_flat(object)) {
    int slot = jyt_json_flat_find_slot_range(object, key, length);
    if (slot < 0) return NULL;
    if (slot_out) *slot_out = (uint32_t)slot;
    return jyt_json_flat_slot_value_into(object, (uint32_t)slot, jyt_flat_tls_scratch_next());
  }
  if (object->keys_borrowed && !object->index && (length == 0 || memchr(key, '\0', length) == NULL)) {
    for (uint32_t i = 0; i < object->count; i++) {
      const char *stored = object->entries[i].key;
      if (stored && jyt_json_shaped_key_equal(stored, key, length)) {
        if (slot_out) *slot_out = i;
        return &object->entries[i].value;
      }
    }
    return NULL;
  }
  JytJsonPair *pair = jyt_json_find_pair_range(object, key, length);
  if (!pair) return NULL;
  if (slot_out) *slot_out = (uint32_t)(pair - object->entries);
  return &pair->value;
}

/* Exact match against the 15 bare-dot receiver accessors handled by
 * jyt_json_dot_property_fallback_counted. When an absent key on a JYT_JSON
 * receiver is NOT one of these 15 names, dot_property returns nil (0 for i64)
 * unconditionally, so caching JYT_IC_ABSENT_SLOT is 100% semantics-preserving. */
static inline int jyt_json_is_builtin_dot_property(const char *key, size_t key_len) {
  switch (key_len) {
  case 3:
    return memcmp(key, "len", 3) == 0;
  case 4:
    return memcmp(key, "size", 4) == 0 ||
           memcmp(key, "keys", 4) == 0 ||
           memcmp(key, "type", 4) == 0 ||
           memcmp(key, "to_i", 4) == 0 ||
           memcmp(key, "to_f", 4) == 0 ||
           memcmp(key, "to_s", 4) == 0;
  case 5:
    return memcmp(key, "count", 5) == 0 ||
           memcmp(key, "items", 5) == 0 ||
           memcmp(key, "pairs", 5) == 0;
  case 6:
    return memcmp(key, "length", 6) == 0 ||
           memcmp(key, "values", 6) == 0;
  case 7:
    return memcmp(key, "entries", 7) == 0 ||
           memcmp(key, "to_json", 7) == 0;
  case 19:
    return memcmp(key, "json_canonical_text", 19) == 0;
  default:
    return 0;
  }
}

static inline int jyt_ic_borrowed_accessor_len(const char *key, size_t key_len) {
  return (key_len == 6 && memcmp(key, "length", 6) == 0) ||
         (key_len == 3 && memcmp(key, "len", 3) == 0) ||
         (key_len == 5 && memcmp(key, "count", 5) == 0) ||
         (key_len == 4 && memcmp(key, "size", 4) == 0);
}

__attribute__((noinline)) static JytValue *jyt_llvm_field_borrow_ic_slow(
    const JytValue *collection, const char *key, size_t key_len,
    _Atomic uint64_t *ic) {
  uintptr_t caller_pc = (uintptr_t)__builtin_return_address(0);
  if (!collection || !key) return (JytValue *)&jyt_immortal_nil_box;
  if (collection->kind == JYT_JSON) {
    JytJsonObject *obj = collection->as.json_value;
    if (!obj) return (JytValue *)&jyt_immortal_nil_box;
    if (__builtin_expect(jyt_opt_profile_enabled, 0) && ic) {
      jyt_opt_note_ic_miss((uintptr_t)ic, caller_pc, obj->shape_id, key, key_len);
    }
    uint32_t slot = 0;
    JytValue *own = jyt_json_find_value_slot_range(obj, key, key_len, &slot);
    if (ic && obj->shape_id > 0 && obj->shape_id <= JYT_SHAPE_MAX_CACHED_ID && !jyt_json_object_is_flat(obj)) {
      uint32_t tag = jyt_json_object_ic_tag(obj);
      uint32_t cached_slot = own ? slot : JYT_IC_ABSENT_SLOT;
      atomic_store_explicit(ic, ((uint64_t)tag << 32) | (uint64_t)cached_slot, memory_order_relaxed);
    }
    return own ? own : (JytValue *)&jyt_immortal_nil_box;
  }
  if (__builtin_expect(jyt_opt_profile_enabled, 0) && ic) {
    jyt_opt_note_ic_miss((uintptr_t)ic, caller_pc, 0, key, key_len);
  }
  return jyt_llvm_json_plain_property_borrowed_value((JytValue *)collection, key);
}

JytValue *jyt_llvm_field_borrow_ic_into(const JytValue *collection, const char *key, size_t key_len, _Atomic uint64_t *ic, JytValue *tmp) {
  if (__builtin_expect(collection && collection->kind == JYT_JSON, 1)) {
    JytJsonObject *obj = collection->as.json_value;
    if (__builtin_expect(obj && jyt_json_object_is_flat(obj), 0)) {
      if (!key) return (JytValue *)&jyt_immortal_nil_box;
      int slot = jyt_json_flat_find_slot_range(obj, key, key_len);
      if (slot >= 0) {
        return jyt_json_flat_slot_value_into(obj, (uint32_t)slot, tmp ? tmp : jyt_flat_tls_scratch_next());
      }
      return (JytValue *)&jyt_immortal_nil_box;
    }
    if (__builtin_expect(ic != NULL, 1)) {
      uint64_t cached = atomic_load_explicit(ic, memory_order_relaxed);
      uint32_t want_tag = (uint32_t)(cached >> 32);
      if (__builtin_expect(obj && (want_tag & 1u) != 0u && jyt_json_object_ic_tag(obj) == want_tag, 1)) {
        uint32_t slot = (uint32_t)cached;
        if (__builtin_expect(slot != JYT_IC_ABSENT_SLOT, 1)) {
          return &jyt_json_shaped_values(obj)[slot];
        }
        return (JytValue *)&jyt_immortal_nil_box;
      }
      if (__builtin_expect(obj && want_tag != 0u && jyt_json_object_ic_tag(obj) == want_tag, 0)) {
        uint32_t slot = (uint32_t)cached;
        if (slot < obj->count) return &obj->entries[slot].value;
        if (slot == JYT_IC_ABSENT_SLOT) return (JytValue *)&jyt_immortal_nil_box;
      }
    }
  }
  return jyt_llvm_field_borrow_ic_slow(collection, key, key_len, ic);
}

JytValue *jyt_llvm_field_borrow_ic(const JytValue *collection, const char *key, size_t key_len, _Atomic uint64_t *ic) {
  return jyt_llvm_field_borrow_ic_into(collection, key, key_len, ic, NULL);
}

__attribute__((noinline)) static JytValue *jyt_llvm_field_borrow_flat_ic_slow(
    const JytValue *collection, const char *key, size_t key_len,
    _Atomic uint64_t *ic, _Atomic uint64_t *fic, JytValue *tmp) {
  if (collection && collection->kind == JYT_JSON && collection->as.json_value && key && jyt_json_object_is_flat(collection->as.json_value)) {
    JytJsonObject *obj = collection->as.json_value;
    int slot = jyt_json_flat_find_slot_range(obj, key, key_len);
    if (slot >= 0) {
      const JytFlatRecordDesc *desc = jyt_json_flat_desc(obj);
      uint8_t sk = desc->slot_kinds[slot];
      uint32_t lid = __atomic_load_n(&desc->layout_id, __ATOMIC_RELAXED);
      if (fic && lid != 0u && sk != JYT_FLAT_SLOT_NIL) {
        uint64_t packed = ((uint64_t)lid << 32) | ((uint64_t)sk << 16) | (uint64_t)desc->offsets[slot];
        atomic_store_explicit(fic, packed, memory_order_relaxed);
      }
      return jyt_json_flat_slot_value_into(obj, (uint32_t)slot, tmp ? tmp : jyt_flat_tls_scratch_next());
    }
    return (JytValue *)&jyt_immortal_nil_box;
  }
  return jyt_llvm_field_borrow_ic_into(collection, key, key_len, ic, tmp);
}

JytValue *jyt_llvm_field_borrow_flat_ic_into(const JytValue *collection, const char *key, size_t key_len, _Atomic uint64_t *ic, _Atomic uint64_t *fic, JytValue *tmp) {
  if (__builtin_expect(collection && collection->kind == JYT_JSON, 1)) {
    JytJsonObject *obj = collection->as.json_value;
    if (__builtin_expect(obj && ic && jyt_json_object_is_shaped(obj), 1)) {
      uint64_t cached = atomic_load_explicit(ic, memory_order_relaxed);
      uint32_t want_tag = (uint32_t)(cached >> 32);
      if (__builtin_expect(want_tag == ((obj->shape_id << 1) | 1u), 1)) {
        uint32_t slot = (uint32_t)cached;
        if (__builtin_expect(slot != JYT_IC_ABSENT_SLOT, 1)) {
          return &jyt_json_shaped_values(obj)[slot];
        }
      }
    }
  }
  return jyt_llvm_field_borrow_flat_ic_slow(collection, key, key_len, ic, fic, tmp);
}

__attribute__((noinline)) static JytValue *jyt_llvm_field_get_ic_slow(
    const JytValue *collection, const char *key, size_t key_len,
    _Atomic uint64_t *ic) {
  uintptr_t caller_pc = (uintptr_t)__builtin_return_address(0);
  if (!collection || !key) return jyt_llvm_box_value(jyt_nil());
  if (collection->kind == JYT_JSON && collection->as.json_value) {
    JytJsonObject *obj = collection->as.json_value;
    if (__builtin_expect(jyt_opt_profile_enabled, 0) && ic) {
      jyt_opt_note_ic_miss((uintptr_t)ic, caller_pc, obj->shape_id, key, key_len);
    }
    uint32_t slot = 0;
    JytValue *own = jyt_json_find_value_slot_range(obj, key, key_len, &slot);
    if (own) {
      if (ic && obj->shape_id > 0 && obj->shape_id <= JYT_SHAPE_MAX_CACHED_ID && !jyt_json_object_is_flat(obj)) {
        uint32_t tag = jyt_json_object_ic_tag(obj);
        atomic_store_explicit(ic, ((uint64_t)tag << 32) | (uint64_t)slot, memory_order_relaxed);
      }
      if (own->kind == JYT_INT) return jyt_llvm_box_int(own->as.int_value);
      return jyt_llvm_box_value(jyt_value_clone(*own));
    }
    if (!jyt_json_is_builtin_dot_property(key, key_len) &&
        key[key_len] == '\0' && (key_len == 0 || memchr(key, '\0', key_len) == NULL)) {
      if (ic && obj->shape_id > 0 && obj->shape_id <= JYT_SHAPE_MAX_CACHED_ID && !jyt_json_object_is_flat(obj)) {
        uint32_t tag = jyt_json_object_ic_tag(obj);
        atomic_store_explicit(ic, ((uint64_t)tag << 32) | (uint64_t)JYT_IC_ABSENT_SLOT, memory_order_relaxed);
      }
      return jyt_llvm_box_value(jyt_nil());
    }
  } else {
    if (collection->kind != JYT_JSON) {
      if (jyt_ic_borrowed_accessor_len(key, key_len)) {
        return jyt_llvm_box_value(jyt_json_len_value_borrowed(collection));
      }
      if (key_len == 4 && memcmp(key, "type", 4) == 0) {
        return jyt_llvm_box_value(jyt_string(jyt_type_name_borrowed(collection)));
      }
    }
    if (__builtin_expect(jyt_opt_profile_enabled, 0) && ic) {
      jyt_opt_note_ic_miss((uintptr_t)ic, caller_pc, 0, key, key_len);
    }
  }
  return jyt_llvm_box_value(jyt_json_dot_property_fallback(jyt_value_clone(*collection), key));
}

JYT_ALWAYS_INLINE JytValue *jyt_llvm_field_get_ic(const JytValue *collection, const char *key, size_t key_len, _Atomic uint64_t *ic) {
  if (__builtin_expect(collection && collection->kind == JYT_JSON && ic != NULL, 1)) {
    JytJsonObject *obj = collection->as.json_value;
    uint64_t cached = atomic_load_explicit(ic, memory_order_relaxed);
    uint32_t want_tag = (uint32_t)(cached >> 32);
    if (__builtin_expect(obj && want_tag != 0u && jyt_json_object_ic_tag(obj) == want_tag, 1)) {
      uint32_t slot = (uint32_t)cached;
      if (__builtin_expect(slot < obj->count, 1)) {
        JytValue *own = __builtin_expect((want_tag & 1u) != 0u, 1)
                            ? &jyt_json_shaped_values(obj)[slot]
                            : &obj->entries[slot].value;
        if (__builtin_expect(!jyt_alloc_stats_enabled && own->kind == JYT_INT, 1)) return jyt_llvm_box_int(own->as.int_value);
        return jyt_llvm_box_value(jyt_value_clone(*own));
      }
      if (slot == JYT_IC_ABSENT_SLOT) return jyt_llvm_box_value(jyt_nil());
    }
  }
  return jyt_llvm_field_get_ic_slow(collection, key, key_len, ic);
}

__attribute__((noinline)) static long jyt_llvm_field_dot_i64_ic_slow(
    const JytValue *object, const char *key, size_t key_len,
    _Atomic uint64_t *ic, uintptr_t caller_pc) {
  if (!object || !key) return 0;
  if (object->kind == JYT_JSON && object->as.json_value) {
    JytJsonObject *obj = object->as.json_value;
    if (__builtin_expect(jyt_opt_profile_enabled, 0) && ic) {
      jyt_opt_note_ic_miss((uintptr_t)ic, caller_pc, obj->shape_id, key, key_len);
    }
    uint32_t slot = 0;
    JytValue *own = jyt_json_find_value_slot_range(obj, key, key_len, &slot);
    if (own) {
      if (ic && obj->shape_id > 0 && obj->shape_id <= JYT_SHAPE_MAX_CACHED_ID && !jyt_json_object_is_flat(obj)) {
        uint32_t tag = jyt_json_object_ic_tag(obj);
        atomic_store_explicit(ic, ((uint64_t)tag << 32) | (uint64_t)slot, memory_order_relaxed);
      }
      return jyt_llvm_value_to_i64(own);
    }
    if (!jyt_json_is_builtin_dot_property(key, key_len) &&
        key[key_len] == '\0' && (key_len == 0 || memchr(key, '\0', key_len) == NULL)) {
      if (ic && obj->shape_id > 0 && obj->shape_id <= JYT_SHAPE_MAX_CACHED_ID && !jyt_json_object_is_flat(obj)) {
        uint32_t tag = jyt_json_object_ic_tag(obj);
        atomic_store_explicit(ic, ((uint64_t)tag << 32) | (uint64_t)JYT_IC_ABSENT_SLOT, memory_order_relaxed);
      }
      return 0;
    }
  } else if (__builtin_expect(jyt_opt_profile_enabled, 0) && ic) {
    jyt_opt_note_ic_miss((uintptr_t)ic, caller_pc, 0, key, key_len);
  }
  return jyt_llvm_dot_property_i64((JytValue *)object, key);
}

long jyt_llvm_field_dot_i64_ic(const JytValue *object, const char *key, size_t key_len, _Atomic uint64_t *ic) {
  if (__builtin_expect(object && object->kind == JYT_JSON && ic != NULL, 1)) {
    JytJsonObject *obj = object->as.json_value;
    uint64_t cached = atomic_load_explicit(ic, memory_order_relaxed);
    uint32_t want_tag = (uint32_t)(cached >> 32);
    if (__builtin_expect(obj && want_tag >= 2u && jyt_json_object_ic_tag(obj) == want_tag, 1)) {
      uint32_t slot = (uint32_t)cached;
      if (__builtin_expect(slot < obj->count, 1)) {
        JytValue *own = (want_tag & 1u) ? &jyt_json_shaped_values(obj)[slot] : &obj->entries[slot].value;
        return own->kind == JYT_INT ? own->as.int_value : jyt_llvm_value_to_i64(own);
      }
      if (slot == JYT_IC_ABSENT_SLOT) return 0;
    }
  } else if (object && key && object->kind != JYT_JSON && jyt_ic_borrowed_accessor_len(key, key_len)) {
    JytValue lv = jyt_json_len_value_borrowed(object);
    long out = jyt_llvm_value_to_i64(&lv);
    jyt_value_release(lv);
    return out;
  }
  return jyt_llvm_field_dot_i64_ic_slow(object, key, key_len, ic, (uintptr_t)__builtin_return_address(0));
}

int64_t jyt_llvm_field_dot_i64_flat_ic(const JytValue *object, const char *key, size_t key_len, _Atomic uint64_t *ic, _Atomic uint64_t *fic) {
  if (object && object->kind == JYT_JSON && object->as.json_value && key && jyt_json_object_is_flat(object->as.json_value)) {
    JytJsonObject *obj = object->as.json_value;
    int slot = jyt_json_flat_find_slot_range(obj, key, key_len);
    if (slot >= 0) {
      const JytFlatRecordDesc *desc = jyt_json_flat_desc(obj);
      uint8_t sk = desc->slot_kinds[slot];
      if (sk == JYT_FLAT_SLOT_I64) {
        uint32_t lid = __atomic_load_n(&desc->layout_id, __ATOMIC_RELAXED);
        if (fic && lid != 0u) {
          uint64_t packed = ((uint64_t)lid << 32) | ((uint64_t)sk << 16) | (uint64_t)desc->offsets[slot];
          atomic_store_explicit(fic, packed, memory_order_relaxed);
        }
        int64_t iv;
        memcpy(&iv, (const unsigned char *)obj + desc->offsets[slot], sizeof(iv));
        return iv;
      }
      JytValue tmp;
      JytValue *own = jyt_json_flat_slot_value_into(obj, (uint32_t)slot, &tmp);
      return (int64_t)jyt_llvm_value_to_i64(own);
    }
    if (!jyt_json_is_builtin_dot_property(key, key_len) &&
        key[key_len] == '\0' && (key_len == 0 || memchr(key, '\0', key_len) == NULL)) {
      return 0;
    }
  }
  return (int64_t)jyt_llvm_field_dot_i64_ic(object, key, key_len, ic);
}

double jyt_llvm_field_dot_f64_flat_ic(const JytValue *object, const char *key, size_t key_len, _Atomic uint64_t *ic, _Atomic uint64_t *fic) {
  if (object && object->kind == JYT_JSON && object->as.json_value && key && jyt_json_object_is_flat(object->as.json_value)) {
    JytJsonObject *obj = object->as.json_value;
    int slot = jyt_json_flat_find_slot_range(obj, key, key_len);
    if (slot >= 0) {
      const JytFlatRecordDesc *desc = jyt_json_flat_desc(obj);
      uint8_t sk = desc->slot_kinds[slot];
      if (sk == JYT_FLAT_SLOT_F64) {
        uint32_t lid = __atomic_load_n(&desc->layout_id, __ATOMIC_RELAXED);
        if (fic && lid != 0u) {
          uint64_t packed = ((uint64_t)lid << 32) | ((uint64_t)sk << 16) | (uint64_t)desc->offsets[slot];
          atomic_store_explicit(fic, packed, memory_order_relaxed);
        }
        double fv;
        memcpy(&fv, (const unsigned char *)obj + desc->offsets[slot], sizeof(fv));
        return fv;
      }
      JytValue tmp;
      JytValue *own = jyt_json_flat_slot_value_into(obj, (uint32_t)slot, &tmp);
      return jyt_llvm_to_f_f64(own);
    }
    if (!jyt_json_is_builtin_dot_property(key, key_len) &&
        key[key_len] == '\0' && (key_len == 0 || memchr(key, '\0', key_len) == NULL)) {
      return 0.0;
    }
  }
  JytValue *boxed = jyt_llvm_field_get_ic(object, key, key_len, ic);
  double out = jyt_llvm_to_f_f64(boxed);
  jyt_llvm_release_value_ptr(boxed);
  return out;
}

int64_t jyt_llvm_field_dot_bool_flat_ic(const JytValue *object, const char *key, size_t key_len, _Atomic uint64_t *ic, _Atomic uint64_t *fic) {
  if (object && object->kind == JYT_JSON && object->as.json_value && key && jyt_json_object_is_flat(object->as.json_value)) {
    JytJsonObject *obj = object->as.json_value;
    int slot = jyt_json_flat_find_slot_range(obj, key, key_len);
    if (slot >= 0) {
      const JytFlatRecordDesc *desc = jyt_json_flat_desc(obj);
      uint8_t sk = desc->slot_kinds[slot];
      if (sk == JYT_FLAT_SLOT_BOOL) {
        uint32_t lid = __atomic_load_n(&desc->layout_id, __ATOMIC_RELAXED);
        if (fic && lid != 0u) {
          uint64_t packed = ((uint64_t)lid << 32) | ((uint64_t)sk << 16) | (uint64_t)desc->offsets[slot];
          atomic_store_explicit(fic, packed, memory_order_relaxed);
        }
        return *((const unsigned char *)obj + desc->offsets[slot]) != 0 ? 1 : 0;
      }
      JytValue tmp;
      JytValue *own = jyt_json_flat_slot_value_into(obj, (uint32_t)slot, &tmp);
      return jyt_truthy(*own) ? 1 : 0;
    }
    if (!jyt_json_is_builtin_dot_property(key, key_len) &&
        key[key_len] == '\0' && (key_len == 0 || memchr(key, '\0', key_len) == NULL)) {
      return 0;
    }
  }
  JytValue *boxed = jyt_llvm_field_get_ic(object, key, key_len, ic);
  int64_t out = boxed && jyt_truthy(*boxed) ? 1 : 0;
  jyt_llvm_release_value_ptr(boxed);
  return out;
}

JytValue *jyt_llvm_field_get_flat_ic(const JytValue *collection, const char *key, size_t key_len, _Atomic uint64_t *ic, _Atomic uint64_t *fic) {
  if (collection && collection->kind == JYT_JSON && collection->as.json_value && key && jyt_json_object_is_flat(collection->as.json_value)) {
    JytJsonObject *obj = collection->as.json_value;
    int slot = jyt_json_flat_find_slot_range(obj, key, key_len);
    if (slot >= 0) {
      const JytFlatRecordDesc *desc = jyt_json_flat_desc(obj);
      uint8_t sk = desc->slot_kinds[slot];
      uint32_t lid = __atomic_load_n(&desc->layout_id, __ATOMIC_RELAXED);
      if (fic && lid != 0u) {
        uint64_t packed = ((uint64_t)lid << 32) | ((uint64_t)sk << 16) | (uint64_t)desc->offsets[slot];
        atomic_store_explicit(fic, packed, memory_order_relaxed);
      }
      if (sk == JYT_FLAT_SLOT_I64) {
        int64_t iv;
        memcpy(&iv, (const unsigned char *)obj + desc->offsets[slot], sizeof(iv));
        return jyt_llvm_box_int((long)iv);
      }
      if (sk == JYT_FLAT_SLOT_F64) {
        double fv;
        memcpy(&fv, (const unsigned char *)obj + desc->offsets[slot], sizeof(fv));
        return jyt_llvm_box_value(jyt_float(fv));
      }
      if (sk == JYT_FLAT_SLOT_BOOL) {
        return jyt_llvm_box_value(jyt_bool(*((const unsigned char *)obj + desc->offsets[slot]) != 0));
      }
      if (sk == JYT_FLAT_SLOT_NIL) {
        return jyt_llvm_box_value(jyt_nil());
      }
      JytValue *own = (JytValue *)(void *)((unsigned char *)obj + desc->offsets[slot]);
      return jyt_llvm_box_value(jyt_value_clone(*own));
    }
  }
  return jyt_llvm_field_get_ic(collection, key, key_len, ic);
}

/* =========================================================================
 * Track B (Pos 991.3): ThinLTO C fast-path helpers for Flat Record Arrays
 *   1) jyt_llvm_array_push_flat_record_begin -- direct AoS slot push
 *   2) jyt_llvm_array_borrow_record_field_ic_into -- zero-alloc arr[i].field
 *   3) jyt_llvm_array_get_record_field_i64_ic -- direct i64 arr[i].field
 *   4) jyt_llvm_array_get_record_field_val_ic -- direct boxed arr[i].field
 * ========================================================================= */
__attribute__((noinline)) static unsigned char *jyt_llvm_array_push_flat_record_begin_slow(
    JytValue *collection, JytFlatRecordDesc *desc, JytJsonObject **out_fallback_obj, int64_t take_receiver) {
  if (out_fallback_obj) *out_fallback_obj = NULL;
  jyt_rt_containers_ensure_ops();
  jyt_flat_desc_ensure_ids(desc);
  if (take_receiver && collection && desc && out_fallback_obj &&
      collection->box_refs == 0u && collection->kind == JYT_ARRAY &&
      collection->as.array_value != NULL &&
      desc->count > 0u && desc->count <= JYT_RECORD_ARRAY_MAX_FIELDS) {
    JytJsonArray *arr = collection->as.array_value;
    JYT_RC_ASSERT_LIVE("json_array", "jyt_llvm_array_push_flat_record_begin", arr);
    if (jyt_rc_array_is_unique(arr)) {
      JytArrayRepr repr = jyt_json_array_repr(arr);
      if (repr == JYT_ARRAY_REPR_RECORD && arr->storage.rec_buf != NULL &&
          arr->storage.rec_buf->desc == desc) {
        (void)jyt_rc_write_decision(1);
        size_t cap = jyt_json_array_capacity(arr);
        if (arr->count == cap) {
          jyt_record_array_grow(arr, cap ? cap * 2 : 4);
        }
        JytRecordArrayBuf *buf = arr->storage.rec_buf;
        unsigned char *slot = jyt_record_array_data(buf) + arr->count * (size_t)buf->elem_bytes;
        jyt_record_array_zero_managed_slot(buf, slot);
        arr->count++;
        jyt_alloc_count(JYT_SHARD_ARRAY_APPENDS);
        return slot;
      }
      if (repr == JYT_ARRAY_REPR_EMPTY) {
        uint32_t sid = __atomic_load_n(&desc->shape_id, __ATOMIC_RELAXED);
        uint32_t lid = __atomic_load_n(&desc->layout_id, __ATOMIC_RELAXED);
        if (sid != 0u) {
          (void)jyt_rc_write_decision(1);
          size_t cap = jyt_json_array_capacity(arr);
          jyt_record_array_alloc_buf(arr, cap ? cap : 4u, desc, desc->keys, sid, lid, desc->count,
                                     (uint32_t)(desc->total_bytes - JYT_JSON_SHAPED_VALUES_OFFSET),
                                     (desc->flags & 1u) != 0u ? 1u : 0u);
          JytRecordArrayBuf *buf = arr->storage.rec_buf;
          unsigned char *slot = jyt_record_array_data(buf);
          jyt_record_array_zero_managed_slot(buf, slot);
          arr->count = 1;
          jyt_alloc_count(JYT_SHARD_ARRAY_APPENDS);
          return slot;
        }
      }
    }
  }
  size_t bytes = (size_t)desc->total_bytes;
  JytJsonObject *obj = (JytJsonObject *)jyt_region_carve_object(bytes);
  uint32_t region_flag = obj ? JYT_JSON_SHAPED_REGION_FLAG : 0u;
  if (!obj) {
    obj = (JytJsonObject *)jyt_small_take(bytes);
    jyt_alloc_note_xmalloc(bytes);
  }
  obj->refs = 1u;
  obj->count = desc->count;
  obj->capacity = desc->count | JYT_JSON_FLAT_FLAG | region_flag;
  obj->shape_id = __atomic_load_n(&desc->shape_id, __ATOMIC_RELAXED);
  obj->entries = (JytJsonPair *)(void *)desc;
  jyt_flat_zero_value_slots(obj, desc);
  if (out_fallback_obj) *out_fallback_obj = obj;
  return (unsigned char *)obj + JYT_JSON_SHAPED_VALUES_OFFSET;
}

JYT_ALWAYS_INLINE unsigned char *jyt_llvm_array_push_flat_record_begin(
    JytValue *collection, JytFlatRecordDesc *desc, JytJsonObject **out_fallback_obj, int64_t take_receiver) {
  if (__builtin_expect(take_receiver != 0 && collection != NULL && desc != NULL && out_fallback_obj != NULL &&
                       collection->box_refs == 0u && collection->kind == JYT_ARRAY &&
                       collection->as.array_value != NULL &&
                       !jyt_rc_assert_enabled && !jyt_alloc_stats_enabled, 1)) {
    JytJsonArray *arr = collection->as.array_value;
    if (__builtin_expect(jyt_rc_count_is_unique(arr->refs) &&
                         jyt_json_array_repr(arr) == JYT_ARRAY_REPR_RECORD &&
                         arr->storage.rec_buf != NULL &&
                         arr->storage.rec_buf->desc == desc &&
                         arr->count < jyt_json_array_capacity(arr), 1)) {
      JytRecordArrayBuf *buf = arr->storage.rec_buf;
      unsigned char *slot = jyt_record_array_data(buf) + arr->count * (size_t)buf->elem_bytes;
      if (__builtin_expect(buf->has_managed != 0u, 0)) {
        jyt_record_array_zero_managed_slot(buf, slot);
      }
      arr->count++;
      *out_fallback_obj = NULL;
      return slot;
    }
  }
  return jyt_llvm_array_push_flat_record_begin_slow(collection, desc, out_fallback_obj, take_receiver);
}

__attribute__((noinline)) static JytValue *jyt_llvm_array_push_flat_record_finish_slow(
    JytValue *collection, JytJsonObject *fallback_obj, int64_t take_receiver) {
  JytValue field = jyt_json_value_take(fallback_obj);
  if (!collection) {
    jyt_value_release(field);
    return jyt_llvm_box_value(jyt_nil());
  }
  if (!take_receiver || collection->box_refs != 0u) {
    JytValue result = jyt_json_push(jyt_value_clone(*collection), field);
    if (take_receiver) jyt_llvm_release_value_ptr(collection);
    return jyt_llvm_box_value(result);
  }
  jyt_box_assert_sole(collection, __func__);
  JytValue incoming = *collection;
  jyt_box_store(collection, jyt_nil());
  jyt_box_store(collection, jyt_json_push(incoming, field));
  return collection;
}

JYT_ALWAYS_INLINE JytValue *jyt_llvm_array_push_flat_record_finish(
    JytValue *collection, JytJsonObject *fallback_obj, int64_t take_receiver) {
  if (__builtin_expect(fallback_obj == NULL, 1)) return collection;
  return jyt_llvm_array_push_flat_record_finish_slow(collection, fallback_obj, take_receiver);
}

static inline int jyt_record_array_find_slot(const JytRecordArrayBuf *buf, const char *key, size_t key_len,
                                             uint8_t *sk_out, uint16_t *foff_out, _Atomic uint64_t *ric) {
  if (ric) {
    uint64_t cached = atomic_load_explicit(ric, memory_order_relaxed);
    if (cached != 0ULL) {
      uint32_t tag = (uint32_t)(cached >> 32);
      if (buf->desc) {
        if (__builtin_expect(tag == buf->layout_id && buf->layout_id != 0u, 1)) {
          *sk_out = (uint8_t)((cached >> 16) & 0xffu);
          *foff_out = (uint16_t)(cached & 0xffffu);
          return 1;
        }
      } else {
        if (__builtin_expect(tag == (buf->shape_id | 0x80000000u) && buf->shape_id != 0u, 1)) {
          *sk_out = JYT_FLAT_SLOT_VALUE;
          *foff_out = (uint16_t)(cached & 0xffffu);
          return 1;
        }
      }
    }
  }
  const char *const *keys = buf->keys;
  for (uint32_t k = 0; k < buf->field_count; k++) {
    const char *kk = keys[k];
    if (kk == key || (kk && jyt_json_key_equal_range(kk, strlen(kk), key, key_len))) {
      uint8_t sk;
      uint16_t foff;
      if (buf->desc) {
        sk = buf->desc->slot_kinds[k];
        foff = (uint16_t)(buf->desc->offsets[k] - JYT_JSON_SHAPED_VALUES_OFFSET);
        if (ric && buf->layout_id > 0u && buf->layout_id < 0x80000000u) {
          uint64_t packed = ((uint64_t)buf->layout_id << 32) | ((uint64_t)sk << 16) | (uint64_t)foff;
          atomic_store_explicit(ric, packed, memory_order_relaxed);
        }
      } else {
        sk = JYT_FLAT_SLOT_VALUE;
        foff = (uint16_t)(k * sizeof(JytValue));
        if (ric && buf->shape_id > 0u && buf->shape_id < 0x80000000u) {
          uint64_t packed = ((uint64_t)(buf->shape_id | 0x80000000u) << 32) |
                            ((uint64_t)JYT_FLAT_SLOT_VALUE << 16) | (uint64_t)foff;
          atomic_store_explicit(ric, packed, memory_order_relaxed);
        }
      }
      *sk_out = sk;
      *foff_out = foff;
      return 1;
    }
  }
  return 0;
}

__attribute__((noinline)) static JytValue *jyt_llvm_array_borrow_record_field_ic_into_slow(
    JytValue *collection, int64_t index, const char *key, size_t key_len,
    _Atomic uint64_t *ic, _Atomic uint64_t *ric, JytValue *tmp, int64_t check_bounds) {
  if (collection != NULL && collection->kind == JYT_ARRAY &&
      collection->as.array_value != NULL && index >= 0 &&
      (uint64_t)index < (uint64_t)collection->as.array_value->count &&
      jyt_json_array_repr(collection->as.array_value) == JYT_ARRAY_REPR_RECORD &&
      collection->as.array_value->storage.rec_buf != NULL && key != NULL) {
    const JytRecordArrayBuf *buf = collection->as.array_value->storage.rec_buf;
    uint8_t sk = 0u;
    uint16_t foff = 0u;
    if (jyt_record_array_find_slot(buf, key, key_len, &sk, &foff, ric)) {
      unsigned char *fp = jyt_record_array_data(buf) + (size_t)index * (size_t)buf->elem_bytes + (size_t)foff;
      if (sk == JYT_FLAT_SLOT_VALUE) return (JytValue *)(void *)fp;
      memset(tmp, 0, sizeof(*tmp));
      tmp->box_refs = JYT_IMMORTAL_REFS32;
      if (sk == JYT_FLAT_SLOT_I64) {
        int64_t iv;
        memcpy(&iv, fp, sizeof(iv));
        tmp->kind = JYT_INT;
        tmp->as.int_value = (long)iv;
      } else if (sk == JYT_FLAT_SLOT_F64) {
        double fv;
        memcpy(&fv, fp, sizeof(fv));
        tmp->kind = JYT_FLOAT;
        tmp->as.float_value = fv;
      } else if (sk == JYT_FLAT_SLOT_BOOL) {
        tmp->kind = JYT_BOOL;
        tmp->as.bool_value = (*fp != 0u) ? 1 : 0;
      } else {
        tmp->kind = JYT_NIL;
      }
      return tmp;
    }
    if (!jyt_json_is_builtin_dot_property(key, key_len) &&
        key[key_len] == '\0' && (key_len == 0 || memchr(key, '\0', key_len) == NULL)) {
      memset(tmp, 0, sizeof(*tmp));
      tmp->kind = JYT_NIL;
      tmp->box_refs = JYT_IMMORTAL_REFS32;
      return tmp;
    }
  }
  JytValue *elem = check_bounds
                     ? jyt_llvm_index_read_index_borrowed_value(collection, (long)index)
                     : jyt_llvm_json_get_index_borrowed_value(collection, (long)index);
  return jyt_llvm_field_borrow_flat_ic_into(elem, key, key_len, ic, NULL, tmp);
}

JYT_ALWAYS_INLINE JytValue *jyt_llvm_array_borrow_record_field_ic_into(
    JytValue *collection, int64_t index, const char *key, size_t key_len,
    _Atomic uint64_t *ic, _Atomic uint64_t *ric, JytValue *tmp, int64_t check_bounds) {
  if (__builtin_expect(collection != NULL && collection->kind == JYT_ARRAY &&
                       collection->as.array_value != NULL && index >= 0 &&
                       (uint64_t)index < (uint64_t)collection->as.array_value->count &&
                       jyt_json_array_repr(collection->as.array_value) == JYT_ARRAY_REPR_RECORD &&
                       collection->as.array_value->storage.rec_buf != NULL && ric != NULL, 1)) {
    const JytRecordArrayBuf *buf = collection->as.array_value->storage.rec_buf;
    uint64_t cached = atomic_load_explicit(ric, memory_order_relaxed);
    uint32_t want = (uint32_t)(cached >> 32);
    if (__builtin_expect(buf->layout_id != 0u && want == buf->layout_id, 1)) {
      uint8_t sk = (uint8_t)((cached >> 16) & 0xffu);
      size_t foff = (size_t)(cached & 0xffffu);
      unsigned char *fp = jyt_record_array_data(buf) + (size_t)index * (size_t)buf->elem_bytes + foff;
      if (sk == JYT_FLAT_SLOT_VALUE) return (JytValue *)(void *)fp;
      tmp->box_refs = JYT_IMMORTAL_REFS32;
      if (sk == JYT_FLAT_SLOT_I64) {
        int64_t iv;
        memcpy(&iv, fp, sizeof(iv));
        tmp->kind = JYT_INT;
        tmp->as.int_value = (long)iv;
        return tmp;
      }
      if (sk == JYT_FLAT_SLOT_F64) {
        double fv;
        memcpy(&fv, fp, sizeof(fv));
        tmp->kind = JYT_FLOAT;
        tmp->as.float_value = fv;
        return tmp;
      }
      if (sk == JYT_FLAT_SLOT_BOOL) {
        tmp->kind = JYT_BOOL;
        tmp->as.bool_value = (*fp != 0u) ? 1 : 0;
        return tmp;
      }
      if (sk == JYT_FLAT_SLOT_NIL) {
        tmp->kind = JYT_NIL;
        return tmp;
      }
    }
  }
  return jyt_llvm_array_borrow_record_field_ic_into_slow(collection, index, key, key_len, ic, ric, tmp, check_bounds);
}

__attribute__((noinline)) static int64_t jyt_llvm_array_get_record_field_i64_ic_slow(
    JytValue *collection, int64_t index, const char *key, size_t key_len,
    _Atomic uint64_t *ic, _Atomic uint64_t *ric, int64_t check_bounds) {
  if (collection != NULL && collection->kind == JYT_ARRAY &&
      collection->as.array_value != NULL && index >= 0 &&
      (uint64_t)index < (uint64_t)collection->as.array_value->count &&
      jyt_json_array_repr(collection->as.array_value) == JYT_ARRAY_REPR_RECORD &&
      collection->as.array_value->storage.rec_buf != NULL && key != NULL) {
    const JytRecordArrayBuf *buf = collection->as.array_value->storage.rec_buf;
    uint8_t sk = 0u;
    uint16_t foff = 0u;
    if (jyt_record_array_find_slot(buf, key, key_len, &sk, &foff, ric)) {
      unsigned char *fp = jyt_record_array_data(buf) + (size_t)index * (size_t)buf->elem_bytes + (size_t)foff;
      if (sk == JYT_FLAT_SLOT_I64) {
        int64_t iv;
        memcpy(&iv, fp, sizeof(iv));
        return iv;
      }
      if (sk == JYT_FLAT_SLOT_F64) {
        double fv;
        memcpy(&fv, fp, sizeof(fv));
        return (int64_t)fv;
      }
      if (sk == JYT_FLAT_SLOT_BOOL) return (*fp != 0u) ? 1 : 0;
      if (sk == JYT_FLAT_SLOT_NIL) return 0;
      return (int64_t)jyt_llvm_value_to_i64((JytValue *)(void *)fp);
    }
    if (!jyt_json_is_builtin_dot_property(key, key_len) &&
        key[key_len] == '\0' && (key_len == 0 || memchr(key, '\0', key_len) == NULL)) {
      return 0;
    }
    JytValue mat = jyt_json_array_materialize_record_elem(collection->as.array_value, (size_t)index);
    void *mslots[] = {&mat};
    JytFrameCleanup mframe;
    jyt_frame_cleanup_push(&mframe, mslots, "V", 1);
    int64_t out = (int64_t)jyt_llvm_field_dot_i64_ic(&mat, key, key_len, ic);
    jyt_value_release(mat);
    mat = jyt_nil();
    jyt_frame_cleanup_pop(&mframe);
    return out;
  }
  JytValue *elem = check_bounds
                     ? jyt_llvm_index_read_index_borrowed_value(collection, (long)index)
                     : jyt_llvm_json_get_index_borrowed_value(collection, (long)index);
  return jyt_llvm_field_dot_i64_flat_ic(elem, key, key_len, ic, NULL);
}

JYT_ALWAYS_INLINE int64_t jyt_llvm_array_get_record_field_i64_ic(
    JytValue *collection, int64_t index, const char *key, size_t key_len,
    _Atomic uint64_t *ic, _Atomic uint64_t *ric, int64_t check_bounds) {
  if (__builtin_expect(collection != NULL && collection->kind == JYT_ARRAY &&
                       collection->as.array_value != NULL && index >= 0 &&
                       (uint64_t)index < (uint64_t)collection->as.array_value->count &&
                       jyt_json_array_repr(collection->as.array_value) == JYT_ARRAY_REPR_RECORD &&
                       collection->as.array_value->storage.rec_buf != NULL && ric != NULL, 1)) {
    const JytRecordArrayBuf *buf = collection->as.array_value->storage.rec_buf;
    uint64_t cached = atomic_load_explicit(ric, memory_order_relaxed);
    uint32_t want = (uint32_t)(cached >> 32);
    if (__builtin_expect(buf->layout_id != 0u && want == buf->layout_id &&
                         ((cached >> 16) & 0xffu) == JYT_FLAT_SLOT_I64, 1)) {
      unsigned char *fp = jyt_record_array_data(buf) + (size_t)index * (size_t)buf->elem_bytes + (size_t)(cached & 0xffffu);
      int64_t iv;
      memcpy(&iv, fp, sizeof(iv));
      return iv;
    }
  }
  return jyt_llvm_array_get_record_field_i64_ic_slow(collection, index, key, key_len, ic, ric, check_bounds);
}

__attribute__((noinline)) static JytValue *jyt_llvm_array_get_record_field_val_ic_slow(
    JytValue *collection, int64_t index, const char *key, size_t key_len,
    _Atomic uint64_t *ic, _Atomic uint64_t *ric, int64_t check_bounds) {
  if (collection != NULL && collection->kind == JYT_ARRAY &&
      collection->as.array_value != NULL && index >= 0 &&
      (uint64_t)index < (uint64_t)collection->as.array_value->count &&
      jyt_json_array_repr(collection->as.array_value) == JYT_ARRAY_REPR_RECORD &&
      collection->as.array_value->storage.rec_buf != NULL && key != NULL) {
    const JytRecordArrayBuf *buf = collection->as.array_value->storage.rec_buf;
    uint8_t sk = 0u;
    uint16_t foff = 0u;
    if (jyt_record_array_find_slot(buf, key, key_len, &sk, &foff, ric)) {
      unsigned char *fp = jyt_record_array_data(buf) + (size_t)index * (size_t)buf->elem_bytes + (size_t)foff;
      if (sk == JYT_FLAT_SLOT_I64) {
        int64_t iv;
        memcpy(&iv, fp, sizeof(iv));
        return jyt_llvm_box_int((long)iv);
      }
      if (sk == JYT_FLAT_SLOT_F64) {
        double fv;
        memcpy(&fv, fp, sizeof(fv));
        return jyt_llvm_box_value(jyt_float(fv));
      }
      if (sk == JYT_FLAT_SLOT_BOOL) return jyt_llvm_box_value(jyt_bool(*fp != 0u));
      if (sk == JYT_FLAT_SLOT_NIL) return jyt_llvm_box_value(jyt_nil());
      return jyt_llvm_box_value(jyt_value_clone(*(JytValue *)(void *)fp));
    }
    if (!jyt_json_is_builtin_dot_property(key, key_len) &&
        key[key_len] == '\0' && (key_len == 0 || memchr(key, '\0', key_len) == NULL)) {
      return jyt_llvm_box_value(jyt_nil());
    }
    JytValue mat = jyt_json_array_materialize_record_elem(collection->as.array_value, (size_t)index);
    void *mslots[] = {&mat};
    JytFrameCleanup mframe;
    jyt_frame_cleanup_push(&mframe, mslots, "V", 1);
    JytValue *out = jyt_llvm_field_get_ic(&mat, key, key_len, ic);
    jyt_value_release(mat);
    mat = jyt_nil();
    jyt_frame_cleanup_pop(&mframe);
    return out;
  }
  JytValue *elem = check_bounds
                     ? jyt_llvm_index_read_index_borrowed_value(collection, (long)index)
                     : jyt_llvm_json_get_index_borrowed_value(collection, (long)index);
  return jyt_llvm_field_get_flat_ic(elem, key, key_len, ic, NULL);
}

JYT_ALWAYS_INLINE JytValue *jyt_llvm_array_get_record_field_val_ic(
    JytValue *collection, int64_t index, const char *key, size_t key_len,
    _Atomic uint64_t *ic, _Atomic uint64_t *ric, int64_t check_bounds) {
  if (__builtin_expect(collection != NULL && collection->kind == JYT_ARRAY &&
                       collection->as.array_value != NULL && index >= 0 &&
                       (uint64_t)index < (uint64_t)collection->as.array_value->count &&
                       jyt_json_array_repr(collection->as.array_value) == JYT_ARRAY_REPR_RECORD &&
                       collection->as.array_value->storage.rec_buf != NULL && ric != NULL, 1)) {
    const JytRecordArrayBuf *buf = collection->as.array_value->storage.rec_buf;
    uint64_t cached = atomic_load_explicit(ric, memory_order_relaxed);
    uint32_t want = (uint32_t)(cached >> 32);
    if (__builtin_expect(buf->layout_id != 0u && want == buf->layout_id, 1)) {
      uint8_t sk = (uint8_t)((cached >> 16) & 0xffu);
      unsigned char *fp = jyt_record_array_data(buf) + (size_t)index * (size_t)buf->elem_bytes + (size_t)(cached & 0xffffu);
      if (sk == JYT_FLAT_SLOT_I64) {
        int64_t iv;
        memcpy(&iv, fp, sizeof(iv));
        return jyt_llvm_box_int((long)iv);
      }
      if (sk == JYT_FLAT_SLOT_F64) {
        double fv;
        memcpy(&fv, fp, sizeof(fv));
        return jyt_llvm_box_value(jyt_f64_to_value_unchecked(fv));
      }
      if (sk == JYT_FLAT_SLOT_BOOL) return jyt_llvm_box_value(jyt_bool(*fp != 0u));
    }
  }
  return jyt_llvm_array_get_record_field_val_ic_slow(collection, index, key, key_len, ic, ric, check_bounds);
}

static inline unsigned char *jyt_json_flat_owned_slot_ic_fast(
    JytValue *object, _Atomic uint64_t *ic, uint8_t want_sk) {
  if (__builtin_expect(jyt_rc_assert_enabled || jyt_alloc_stats_enabled, 0)) return NULL;
  if (__builtin_expect(!object || object->box_refs != 0u || object->kind != JYT_JSON || !ic, 0)) return NULL;
  JytJsonObject *record = object->as.json_value;
  if (__builtin_expect(!record || !jyt_json_object_is_flat(record) || !jyt_rc_object_is_unique(record), 0)) return NULL;
  uint64_t cached = atomic_load_explicit(ic, memory_order_relaxed);
  if (__builtin_expect((cached & (JYT_IC_APPEND_BIT | JYT_IC_FLAT_BIT)) == JYT_IC_FLAT_BIT, 1)) {
    uint32_t want_lid = (uint32_t)((cached >> 32) & 0x3fffffffu);
    uint8_t sk = (uint8_t)((cached >> 16) & 0xffu);
    const JytFlatRecordDesc *desc = jyt_json_flat_desc(record);
    if (__builtin_expect(desc && __atomic_load_n(&desc->layout_id, __ATOMIC_RELAXED) == want_lid && sk == want_sk, 1)) {
      return (unsigned char *)record + (cached & 0xffffu);
    }
  }
  return NULL;
}

static inline JytValue *jyt_json_owned_slot_ic_fast(
    JytValue *object, const char *key, _Atomic uint64_t *ic, int *was_shaped_out) {
  if (__builtin_expect(jyt_rc_assert_enabled || jyt_alloc_stats_enabled, 0)) return NULL;
  if (__builtin_expect(!object || object->box_refs != 0 || object->kind != JYT_JSON || !key || !ic, 0)) return NULL;
  JytJsonObject *record = object->as.json_value;
  if (__builtin_expect(!record || !jyt_rc_object_is_unique(record), 0)) return NULL;
  uint64_t cached = atomic_load_explicit(ic, memory_order_relaxed);
  if ((cached & (JYT_IC_APPEND_BIT | JYT_IC_FLAT_BIT)) == 0) {
    uint32_t want_tag = (uint32_t)(cached >> 32);
    if (__builtin_expect(want_tag >= 2u && jyt_json_object_ic_tag(record) == want_tag, 1)) {
      uint32_t slot = (uint32_t)cached;
      if (__builtin_expect(slot < record->count, 1)) {
        int shaped = (int)(want_tag & 1u);
        *was_shaped_out = shaped;
        return shaped ? &jyt_json_shaped_values(record)[slot] : &record->entries[slot].value;
      }
    }
    return NULL;
  }
  if ((cached & JYT_IC_APPEND_BIT) == 0) return NULL;
  uint32_t want_parent = (uint32_t)((cached >> 32) & 0x7fffffffu);
  uint32_t child_shape = (uint32_t)cached;
  if (__builtin_expect(want_parent != 0 && !jyt_json_object_is_shaped(record) && !jyt_json_object_is_flat(record) &&
                       record->shape_id == want_parent && !record->index &&
                       record->count < record->capacity &&
                       record->count + 1u < JYT_JSON_INDEX_THRESHOLD &&
                       (record->count == 0 || record->keys_borrowed), 1)) {
    JytJsonPair *pair = &record->entries[record->count++];
    pair->key = (char *)key;
    pair->value = jyt_nil();
    record->keys_borrowed = 1;
    record->shape_id = child_shape;
    *was_shaped_out = 0;
    return &pair->value;
  }
  return NULL;
}

__attribute__((noinline)) static JytValue jyt_json_put_key_static_ic_slow(
    JytValue collection, const char *key, size_t key_len, JytValue value, _Atomic uint64_t *ic) {
  const char *safe_key = key ? key : "";
  if (collection.kind == JYT_JSON && collection.as.json_value) {
    jyt_alloc_count(JYT_SHARD_JSON_PUT_KEY_FAST);
    collection = jyt_rc_cow_unshare_object(collection);
    JytJsonObject *obj = collection.as.json_value;
    uint32_t prev_shape = obj->shape_id;
    uint32_t prev_count = obj->count;
    jyt_json_object_set_take_keyed(obj, safe_key, key_len, value, 1);
    if (ic && jyt_json_object_is_flat(obj)) {
      int fslot = jyt_json_flat_find_slot_range(obj, safe_key, key_len);
      if (fslot >= 0) {
        const JytFlatRecordDesc *fdesc = jyt_json_flat_desc(obj);
        uint32_t lid = __atomic_load_n(&fdesc->layout_id, __ATOMIC_RELAXED);
        uint8_t sk = fdesc->slot_kinds[fslot];
        if (lid > 0u && lid <= 0x3fffffffu &&
            (sk == JYT_FLAT_SLOT_I64 || sk == JYT_FLAT_SLOT_F64 || sk == JYT_FLAT_SLOT_BOOL)) {
          uint64_t packed = JYT_IC_FLAT_BIT | ((uint64_t)lid << 32) | ((uint64_t)sk << 16) | (uint64_t)fdesc->offsets[fslot];
          atomic_store_explicit(ic, packed, memory_order_relaxed);
        }
      }
    } else if (ic && prev_shape > 0 && prev_shape <= JYT_SHAPE_MAX_CACHED_ID &&
        obj->shape_id > 0 && obj->shape_id <= JYT_SHAPE_MAX_CACHED_ID && !jyt_json_object_is_flat(obj)) {
      if (obj->count == prev_count) {
        uint32_t slot = 0;
        if (jyt_json_find_value_slot_range(obj, safe_key, key_len, &slot)) {
          uint32_t tag = jyt_json_object_ic_tag(obj);
          atomic_store_explicit(ic, ((uint64_t)tag << 32) | (uint64_t)slot, memory_order_relaxed);
        }
      } else if (obj->count == prev_count + 1u && !jyt_json_object_is_shaped(obj) &&
                 obj->keys_borrowed && !obj->index && obj->count < JYT_JSON_INDEX_THRESHOLD) {
        atomic_store_explicit(ic, JYT_IC_APPEND_BIT | ((uint64_t)prev_shape << 32) | (uint64_t)obj->shape_id,
                              memory_order_relaxed);
      }
    }
    return collection;
  }
  return jyt_json_put_key(collection, safe_key, value);
}

__attribute__((noinline)) static JytValue *jyt_llvm_json_put_key_i64_owned_ic_slow(
    JytValue *object, const char *key, size_t key_len, long value, _Atomic uint64_t *ic) {
  if (!object) return jyt_llvm_box_value(jyt_nil());
  object = jyt_box_cow_unshare(object);
  jyt_box_assert_sole(object, __func__);
  jyt_box_store(object, jyt_json_put_key_static_ic_slow(*object, key, key_len, jyt_int(value), ic));
  return object;
}

JYT_ALWAYS_INLINE JytValue *jyt_llvm_json_put_key_i64_owned_ic(
    JytValue *object, const char *key, size_t key_len, long value, _Atomic uint64_t *ic) {
  unsigned char *fslot = jyt_json_flat_owned_slot_ic_fast(object, ic, JYT_FLAT_SLOT_I64);
  if (__builtin_expect(fslot != NULL, 1)) {
    int64_t iv = (int64_t)value;
    memcpy(fslot, &iv, sizeof(iv));
    return object;
  }
  int was_shaped = 0;
  JytValue *slot = jyt_json_owned_slot_ic_fast(object, key, ic, &was_shaped);
  if (__builtin_expect(slot != NULL, 1)) {
    if (!was_shaped) jyt_json_owned_overwrite_count();
    jyt_json_owned_overwrite(slot, jyt_int(value));
    return object;
  }
  return jyt_llvm_json_put_key_i64_owned_ic_slow(object, key, key_len, value, ic);
}

__attribute__((noinline)) static JytValue *jyt_llvm_json_put_key_f64_owned_ic_slow(
    JytValue *object, const char *key, size_t key_len, double value, _Atomic uint64_t *ic) {
  if (!object) return jyt_llvm_box_value(jyt_nil());
  JytValue fv = jyt_float(value);
  object = jyt_box_cow_unshare(object);
  jyt_box_assert_sole(object, __func__);
  jyt_box_store(object, jyt_json_put_key_static_ic_slow(*object, key, key_len, fv, ic));
  return object;
}

JYT_ALWAYS_INLINE JytValue *jyt_llvm_json_put_key_f64_owned_ic(
    JytValue *object, const char *key, size_t key_len, double value, _Atomic uint64_t *ic) {
  if (__builtin_expect(isfinite(value), 1)) {
    unsigned char *fslot = jyt_json_flat_owned_slot_ic_fast(object, ic, JYT_FLAT_SLOT_F64);
    if (__builtin_expect(fslot != NULL, 1)) {
      memcpy(fslot, &value, sizeof(value));
      return object;
    }
    int was_shaped = 0;
    JytValue *slot = jyt_json_owned_slot_ic_fast(object, key, ic, &was_shaped);
    if (__builtin_expect(slot != NULL, 1)) {
      if (!was_shaped) jyt_json_owned_overwrite_count();
      jyt_json_owned_overwrite(slot, jyt_f64_to_value_unchecked(value));
      return object;
    }
  }
  return jyt_llvm_json_put_key_f64_owned_ic_slow(object, key, key_len, value, ic);
}

__attribute__((noinline)) static JytValue *jyt_llvm_json_put_key_value_owned_take_ic_slow(
    JytValue *object, const char *key, size_t key_len, JytValue *value, _Atomic uint64_t *ic) {
  if (__builtin_expect(object && value && value != object && jyt_box_is_sole(object), 1)) {
    JYT_VALUE_SEMANTICS_VIOLATION_SITE(value);
    unsigned int vrefs = value->box_refs;
    if (__builtin_expect(vrefs == 0u || (vrefs >= JYT_IMMORTAL_REFS32 && value->kind == JYT_INT), 1)) {
      JytValue taken = *value;
      taken.box_refs = 0u;
      if (vrefs == 0u) jyt_box_cell_retire(value);
      jyt_box_assert_sole(object, __func__);
      jyt_box_store(object, jyt_json_put_key_static_ic_slow(*object, key, key_len, taken, ic));
      return object;
    }
  }
  if (!object || !value) {
    if (value && value != object) jyt_llvm_release_value_ptr(value);
    return object ? object : jyt_llvm_box_value(jyt_nil());
  }
  JYT_VALUE_SEMANTICS_VIOLATION_SITE(value);
  if (value == object) {
    JytValue cloned = jyt_value_clone(*value);
    cloned.box_refs = 0u;
    object = jyt_box_cow_unshare(object);
    jyt_box_assert_sole(object, __func__);
    if (object != value) jyt_llvm_release_value_ptr(value);
    jyt_box_store(object, jyt_json_put_key_static_ic_slow(*object, key, key_len, cloned, ic));
    return object;
  }
  object = jyt_box_cow_unshare(object);
  JytValue taken = {0};
  if (!jyt_box_is_sole(value)) {
    taken = jyt_value_clone(*value);
    taken.box_refs = 0u;
    jyt_llvm_release_value_ptr(value);
  } else {
    taken = *value;
    taken.box_refs = 0u;
    jyt_box_cell_retire(value);
  }
  jyt_box_assert_sole(object, __func__);
  jyt_box_store(object, jyt_json_put_key_static_ic_slow(*object, key, key_len, taken, ic));
  return object;
}

JYT_ALWAYS_INLINE JytValue *jyt_llvm_json_put_key_value_owned_take_ic(
    JytValue *object, const char *key, size_t key_len, JytValue *value, _Atomic uint64_t *ic) {
  if (__builtin_expect(object && value && value != object && object->box_refs == 0u &&
                       !jyt_rc_assert_enabled && !jyt_alloc_stats_enabled, 1)) {
    unsigned int vrefs = value->box_refs;
    if (__builtin_expect(vrefs == 0u || (vrefs >= JYT_IMMORTAL_REFS32 && value->kind == JYT_INT), 1)) {
      if (__builtin_expect(object->kind == JYT_JSON && object->as.json_value != NULL && ic != NULL, 1)) {
        JytJsonObject *record = object->as.json_value;
        if (__builtin_expect(jyt_rc_object_is_unique(record), 1)) {
          uint64_t cached = atomic_load_explicit(ic, memory_order_relaxed);
          if (__builtin_expect((cached & (JYT_IC_APPEND_BIT | JYT_IC_FLAT_BIT)) == JYT_IC_FLAT_BIT, 1)) {
            if (__builtin_expect(jyt_json_object_is_flat(record), 1)) {
              uint32_t want_lid = (uint32_t)((cached >> 32) & 0x3fffffffu);
              uint8_t sk = (uint8_t)((cached >> 16) & 0xffu);
              const JytFlatRecordDesc *desc = jyt_json_flat_desc(record);
              if (__builtin_expect(desc && __atomic_load_n(&desc->layout_id, __ATOMIC_RELAXED) == want_lid, 1)) {
                unsigned char *fslot = (unsigned char *)record + (cached & 0xffffu);
                if (sk == JYT_FLAT_SLOT_I64 && value->kind == JYT_INT) {
                  int64_t iv = (int64_t)value->as.int_value;
                  if (vrefs == 0u) jyt_box_cell_retire(value);
                  memcpy(fslot, &iv, sizeof(iv));
                  return object;
                }
                if (sk == JYT_FLAT_SLOT_F64 && value->kind == JYT_FLOAT) {
                  double fv = value->as.float_value;
                  if (vrefs == 0u) jyt_box_cell_retire(value);
                  memcpy(fslot, &fv, sizeof(fv));
                  return object;
                }
                if (sk == JYT_FLAT_SLOT_BOOL && value->kind == JYT_BOOL) {
                  unsigned char bv = value->as.bool_value ? 1u : 0u;
                  if (vrefs == 0u) jyt_box_cell_retire(value);
                  *fslot = bv;
                  return object;
                }
              }
            }
          } else {
            int was_shaped = 0;
            JytValue *slot = jyt_json_owned_slot_ic_fast(object, key, ic, &was_shaped);
            if (__builtin_expect(slot != NULL, 1)) {
              JytValue taken = *value;
              taken.box_refs = 0u;
              if (!was_shaped) jyt_json_owned_overwrite_count();
              if (vrefs == 0u) jyt_box_cell_retire(value);
              jyt_json_owned_overwrite(slot, taken);
              return object;
            }
          }
        }
      }
    }
  }
  return jyt_llvm_json_put_key_value_owned_take_ic_slow(object, key, key_len, value, ic);
}

__attribute__((noinline)) static JytValue *jyt_llvm_json_put_key_bool_owned_ic_slow(
    JytValue *object, const char *key, size_t key_len, int64_t value, _Atomic uint64_t *ic) {
  if (!object) return jyt_llvm_box_value(jyt_nil());
  JytValue bv = jyt_bool(value != 0);
  object = jyt_box_cow_unshare(object);
  jyt_box_assert_sole(object, __func__);
  jyt_box_store(object, jyt_json_put_key_static_ic_slow(*object, key, key_len, bv, ic));
  return object;
}

JYT_ALWAYS_INLINE JytValue *jyt_llvm_json_put_key_bool_owned_ic(
    JytValue *object, const char *key, size_t key_len, int64_t value, _Atomic uint64_t *ic) {
  unsigned char *fslot = jyt_json_flat_owned_slot_ic_fast(object, ic, JYT_FLAT_SLOT_BOOL);
  if (__builtin_expect(fslot != NULL, 1)) {
    *fslot = value ? 1u : 0u;
    return object;
  }
  int was_shaped = 0;
  JytValue *slot = jyt_json_owned_slot_ic_fast(object, key, ic, &was_shaped);
  if (__builtin_expect(slot != NULL, 1)) {
    if (!was_shaped) jyt_json_owned_overwrite_count();
    jyt_json_owned_overwrite(slot, jyt_bool(value != 0));
    return object;
  }
  return jyt_llvm_json_put_key_bool_owned_ic_slow(object, key, key_len, value, ic);
}

JytValue *jyt_llvm_json_put_key_str_owned_ic(JytValue *object, const char *key, size_t key_len, const JytStr *value, _Atomic uint64_t *ic) {
  if (!object || !value) return jyt_llvm_box_value(jyt_nil());
  object = jyt_box_cow_unshare(object);
  JytValue sv = {0};
  jyt_value_set_str_consume(&sv, jyt_str_to_owned(value));
  int was_shaped = 0;
  JytValue *slot = jyt_json_owned_slot_ic_fast(object, key, ic, &was_shaped);
  if (__builtin_expect(slot != NULL, 1)) {
    if (!was_shaped) jyt_json_owned_overwrite_count();
    jyt_json_owned_overwrite(slot, sv);
    return object;
  }
  jyt_box_assert_sole(object, __func__);
  jyt_box_store(object, jyt_json_put_key_static_ic_slow(*object, key, key_len, sv, ic));
  return object;
}

JytValue *jyt_llvm_json_put_key_value_owned_ic(JytValue *object, const char *key, size_t key_len, JytValue *value, _Atomic uint64_t *ic) {
  if (!object || !value) return jyt_llvm_box_value(jyt_nil());
  JYT_VALUE_SEMANTICS_VIOLATION_SITE(value);
  int same_self = (value == object);
  object = jyt_box_cow_unshare(object);
  int was_shaped = 0;
  JytValue *slot = (!same_self && value != object) ? jyt_json_owned_slot_ic_fast(object, key, ic, &was_shaped) : NULL;
  if (__builtin_expect(slot != NULL, 1)) {
    if (!was_shaped) jyt_json_owned_overwrite_count();
    jyt_json_owned_overwrite(slot, jyt_value_clone(*value));
    return object;
  }
  jyt_box_assert_sole(object, __func__);
  jyt_box_store(object, jyt_json_put_key_static_ic_slow(*object, key, key_len, jyt_value_clone(*value), ic));
  return object;
}

/* f64 twin of jyt_llvm_value_to_i64: the unbox coercion for a boxed value reaching an unboxed
   double context. FLOAT reads through; INT/BOOL widen; a numeric string parses; everything else
   is 0.0. Mirrors value_to_i64's borrow-peek and kind order so the two ABIs stay symmetric. */
JYT_RT_INTERNAL double jyt_rt_value_to_f64(JytValue *value) {
  JytValue viewed;
  if (!value) return 0.0;
  viewed = *value;
  value = &viewed;
  if (value->kind == JYT_FLOAT) return value->as.float_value;
  if (value->kind == JYT_INT) return (double)value->as.int_value;
  if (value->kind == JYT_BOOL) return value->as.bool_value ? 1.0 : 0.0;
if (value->kind == JYT_STRING) {
  char scratch[13], *heap = NULL;
  JytStr vs = jyt_value_to_heystr_borrowed(value);
  const char *text = jyt_str_cstr(&vs, scratch, sizeof scratch, &heap);
  double converted = strtod(text, NULL);
  free(heap);
  return converted;
}
  return 0.0;
}

/* Allocation-free equivalent of to_i64(json_get_index_value(a,i)): element is BORROWED (nothing to free), coercion delegated to jyt_llvm_value_to_i64. */
JYT_RT_INTERNAL long jyt_rt_json_get_index_i64(JytValue *collection, long index) {
  long range_start = 0, range_stop = 0;
  if (collection && jyt_range_bounds(collection, &range_start, &range_stop)) {
    long length = range_stop > range_start ? range_stop - range_start : 0;
    long norm = index < 0 ? length + index : index;
    return (norm >= 0 && norm < length) ? range_start + norm : 0;
  }
  if (!collection || collection->kind != JYT_ARRAY || !collection->as.array_value ||
      index < 0 || (size_t)index >= collection->as.array_value->count) {
    return 0;
  }
  JytJsonArray *array = collection->as.array_value;
  JytArrayRepr repr = jyt_json_array_repr(array);
  if (repr == JYT_ARRAY_REPR_I64) {
#if LONG_MAX >= INT64_MAX
    return (long)array->storage.i64_items[(size_t)index];
#else
    int64_t v = array->storage.i64_items[(size_t)index];
    if (v < (int64_t)LONG_MIN || v > (int64_t)LONG_MAX) {
      jyt_runtime_error("integer does not fit in 64 bits where a 64-bit integer is required");
      return 0;
    }
    return (long)v;
#endif
  }
  if (repr == JYT_ARRAY_REPR_F64) {
    return (long)array->storage.f64_items[(size_t)index];
  }
  if (repr == JYT_ARRAY_REPR_BOOL) {
    JytValue bv = jyt_bool(array->storage.bool_items[(size_t)index] != 0);
    return jyt_llvm_value_to_i64(&bv);
  }
  if (repr == JYT_ARRAY_REPR_RECORD) return 0;
  return jyt_llvm_value_to_i64(&array->storage.items[(size_t)index]);
}

/* The subscript read twins of the two reads above: a List or Bytes position outside the value fails the unit with
 * kind index (jyt_llvm_index_read_index_value); every other read answers what they answer. */
JYT_RT_INTERNAL long jyt_rt_index_read_index_i64(JytValue *collection, long index) {
  if (!jyt_index_position_in_range(collection, index)) return 0;
  return jyt_rt_json_get_index_i64(collection, index);
}

JYT_RT_INTERNAL double jyt_rt_index_read_index_f64(JytValue *collection, long index) {
  if (!jyt_index_position_in_range(collection, index)) return 0.0;
  return jyt_rt_json_get_index_f64(collection, index);
}

/* MILESTONE C: the double twin of jyt_rt_json_get_index_i64 -- the cold path of the inline
   guarded f64 element read. Element is BORROWED (nothing to free), coercion via value_to_f64. */
JYT_RT_INTERNAL double jyt_rt_json_get_index_f64(JytValue *collection, long index) {
  long range_start = 0, range_stop = 0;
  if (collection && jyt_range_bounds(collection, &range_start, &range_stop)) {
    long length = range_stop > range_start ? range_stop - range_start : 0;
    return (index >= 0 && index < length) ? (double)(range_start + index) : 0.0;
  }
  if (!collection || collection->kind != JYT_ARRAY || !collection->as.array_value ||
      index < 0 || (size_t)index >= collection->as.array_value->count) {
    return 0.0;
  }
  JytJsonArray *array = collection->as.array_value;
  JytArrayRepr repr = jyt_json_array_repr(array);
  if (repr == JYT_ARRAY_REPR_F64) return array->storage.f64_items[(size_t)index];
  if (repr == JYT_ARRAY_REPR_I64) return (double)array->storage.i64_items[(size_t)index];
  if (repr == JYT_ARRAY_REPR_BOOL) {
    JytValue bv = jyt_bool(array->storage.bool_items[(size_t)index] != 0);
    return jyt_rt_value_to_f64(&bv);
  }
  if (repr == JYT_ARRAY_REPR_RECORD) {
    JytValue mv = jyt_json_array_materialize_record_elem(array, (size_t)index);
    double out = jyt_rt_value_to_f64(&mv);
    jyt_value_release(mv);
    return out;
  }
  return jyt_rt_value_to_f64(&array->storage.items[(size_t)index]);
}

/* ---- MIR Runtime Checked & Lazy-MI Cleanup Helpers ---- */

JytValue *jyt_mir_rt_check_bytes(JytValue *val) {
  if (__builtin_expect(val != NULL && ((uintptr_t)val & 1u) == 0u && val->kind == JYT_BYTES, 1)) return val;
  jyt_runtime_fail(JYT_FAILURE_CONVERSION, "expected Bytes");
  return NULL;
}

JytValue *jyt_mir_rt_check_array(JytValue *val) {
  if (__builtin_expect(val != NULL && ((uintptr_t)val & 1u) == 0u && val->kind == JYT_ARRAY, 1)) return val;
  jyt_runtime_fail(JYT_FAILURE_CONVERSION, "expected Array");
  return NULL;
}

JytValue *jyt_mir_rt_check_object(JytValue *val) {
  if (__builtin_expect(val != NULL && ((uintptr_t)val & 1u) == 0u && val->kind == JYT_JSON, 1)) return val;
  jyt_runtime_fail(JYT_FAILURE_CONVERSION, "expected Object");
  return NULL;
}

JytValue *jyt_mir_rt_check_range(JytValue *val) {
  if (__builtin_expect(val != NULL && ((uintptr_t)val & 1u) == 0u && val->kind == JYT_JSON, 1)) return val;
  jyt_runtime_fail(JYT_FAILURE_CONVERSION, "expected Range");
  return NULL;
}

double jyt_mir_rt_check_f64_finite(double val) {
  if (__builtin_expect(__builtin_fabs(val) < __builtin_inf(), 1)) {
    return val;
  }
  jyt_llvm_fail_float_not_finite();
  return 0.0;
}

double jyt_mir_rt_check_f64_div(double d) {
  if (__builtin_expect(d != 0.0, 1)) {
    return d;
  }
  jyt_llvm_fail_float_zero_divisor();
  return 1.0;
}

void jyt_mir_rt_extract_range_i64(JytValue *r, int64_t *out_start, int64_t *out_stop) {
  int64_t sv = (int64_t)jyt_llvm_json_get_key_i64(r, JYT_SDS("start"));
  int64_t er = (int64_t)jyt_llvm_json_get_key_i64(r, JYT_SDS("stop"));
  JytValue *exp = jyt_llvm_json_plain_property_borrowed_value(r, "exclusive");
  int64_t exi = jyt_llvm_truthy_i64(exp);
  *out_start = sv;
  *out_stop = (exi != 0) ? er : (er == INT64_MAX ? INT64_MAX : er + 1);
}

void jyt_mir_rt_unbox_range_i64(JytValue *val, int64_t *out_start, int64_t *out_stop) {
  JytValue *r = jyt_mir_rt_check_range(val);
  if (!r) {
    *out_start = 0;
    *out_stop = 0;
    return;
  }
  jyt_mir_rt_extract_range_i64(r, out_start, out_stop);
}

__attribute__((noinline)) void jyt_mir_rt_bounds_fail(long index, long count) {
  jyt_index_outside_fail(index, count >= 0 ? (size_t)count : 0U, "Range");
}

int64_t jyt_mir_rt_range_index_i64(int64_t start, int64_t stop_excl, int64_t index) {
  uint64_t len = stop_excl > start ? (uint64_t)stop_excl - (uint64_t)start : 0ULL;
  uint64_t norm = index < 0 ? len + (uint64_t)index : (uint64_t)index;
  if (__builtin_expect(norm < len, 1)) {
    return (int64_t)((uint64_t)start + norm);
  }
  jyt_mir_rt_bounds_fail((long)index, (long)len);
  return 0;
}

__attribute__((noinline)) static void jyt_mir_rt_lazy_mi_cf_pop_slow(JytFrameCleanup *cf) {
  jyt_frame_cleanup_pop(cf);
}

void jyt_mir_rt_lazy_mi_cf_pop(JytFrameCleanup *cf, uint8_t *pushed) {
  if (__builtin_expect(*pushed != 0, 0)) {
    jyt_mir_rt_lazy_mi_cf_pop_slow(cf);
  }
}

void jyt_mir_rt_lazy_mi_cslot_clear(JytValue **cslot, uint8_t *pushed) {
  if (__builtin_expect(*pushed != 0, 0)) {
    *cslot = NULL;
  }
}

__attribute__((noinline)) static void jyt_mir_rt_lazy_mi_cslot_store_slow(
    JytValue *val, JytValue **cslot, uint8_t *pushed,
    JytFrameCleanup *cf, void *const *cslots, const char *kinds, int64_t scount) {
  uintptr_t w = (uintptr_t)val;
  if ((w & 1u) == 0u && w != 0u) {
    if (!*pushed) {
      jyt_frame_cleanup_push(cf, cslots, kinds, (long)scount);
      *pushed = 1u;
    }
    *cslot = val;
  } else if (*pushed) {
    *cslot = NULL;
  }
}

void jyt_mir_rt_lazy_mi_cslot_store(JytValue *val, JytValue **cslot, uint8_t *pushed,
                                    JytFrameCleanup *cf, void *const *cslots,
                                    const char *kinds, int64_t scount) {
  if (__builtin_expect((((uintptr_t)val & 1u) != 0u) && (*pushed == 0), 1)) return;
  jyt_mir_rt_lazy_mi_cslot_store_slow(val, cslot, pushed, cf, cslots, kinds, scount);
}

void jyt_mir_rt_lazy_mi_cslot_clear_idx(int64_t slot_idx, JytValue **cslot_buf, uint8_t *pushed) {
  if (__builtin_expect(*pushed != 0, 0)) {
    cslot_buf[slot_idx] = NULL;
  }
}

__attribute__((noinline)) static void jyt_mir_rt_lazy_mi_cslot_store_idx_slow(
    JytValue *val, int64_t slot_idx, JytValue **cslot_buf, uint8_t *pushed,
    JytFrameCleanup *cf, void **cslots, const char *kinds, int64_t scount) {
  uintptr_t w = (uintptr_t)val;
  if ((w & 1u) == 0u && w != 0u) {
    if (!*pushed) {
      for (int64_t i = 0; i < scount; i++) {
        cslot_buf[i] = NULL;
        cslots[i] = &cslot_buf[i];
      }
      jyt_frame_cleanup_push(cf, cslots, kinds, (long)scount);
      *pushed = 1u;
    }
    cslot_buf[slot_idx] = val;
  } else if (*pushed) {
    cslot_buf[slot_idx] = NULL;
  }
}

void jyt_mir_rt_lazy_mi_cslot_store_idx(JytValue *val, int64_t slot_idx, JytValue **cslot_buf,
                                        uint8_t *pushed, JytFrameCleanup *cf, void **cslots,
                                        const char *kinds, int64_t scount) {
  if (__builtin_expect((((uintptr_t)val & 1u) != 0u) && (*pushed == 0), 1)) return;
  jyt_mir_rt_lazy_mi_cslot_store_idx_slow(val, slot_idx, cslot_buf, pushed, cf, cslots, kinds, scount);
}

static pthread_mutex_t jyt_cagg_init_mutex = PTHREAD_MUTEX_INITIALIZER;
static JytValue ***jyt_cagg_slots = NULL;
static size_t jyt_cagg_slots_count = 0;
static size_t jyt_cagg_slots_cap = 0;

static void jyt_cagg_set_immortal_recursive(JytValue *val, int immortal) {
  if (!val) return;
  if (val->kind == JYT_JSON && val->as.json_value) {
    JytJsonObject *obj = val->as.json_value;
    if (jyt_json_object_is_flat(obj)) {
      const JytFlatRecordDesc *desc = jyt_json_flat_desc(obj);
      if ((desc->flags & 1u) != 0u) {
        for (uint32_t i = 0; i < obj->count; i++) {
          if (desc->slot_kinds[i] == JYT_FLAT_SLOT_VALUE) {
            JytValue *sv = (JytValue *)(void *)((unsigned char *)obj + desc->offsets[i]);
            jyt_cagg_set_immortal_recursive(sv, immortal);
          }
        }
      }
    } else if (!jyt_json_object_is_shaped(obj)) {
      for (uint32_t i = 0; i < obj->count; i++) {
        jyt_cagg_set_immortal_recursive(&obj->entries[i].value, immortal);
      }
    } else {
      JytValue *vals = jyt_json_shaped_values(obj);
      for (uint32_t i = 0; i < obj->count; i++) {
        jyt_cagg_set_immortal_recursive(&vals[i], immortal);
      }
    }
    __atomic_store_n(&obj->refs, immortal ? JYT_IMMORTAL_REFS32 : 1u, __ATOMIC_RELAXED);
  } else if (val->kind == JYT_ARRAY && val->as.array_value) {
    JytJsonArray *arr = val->as.array_value;
    JytArrayRepr imm_repr = jyt_json_array_repr(arr);
    if (imm_repr == JYT_ARRAY_REPR_BOXED && arr->storage.items) {
      for (size_t i = 0; i < arr->count; i++) {
        jyt_cagg_set_immortal_recursive(&arr->storage.items[i], immortal);
      }
    } else if (imm_repr == JYT_ARRAY_REPR_RECORD && arr->storage.rec_buf && arr->storage.rec_buf->has_managed) {
      const JytRecordArrayBuf *buf = arr->storage.rec_buf;
      unsigned char *base = jyt_record_array_data(buf);
      if (buf->desc) {
        const JytFlatRecordDesc *desc = buf->desc;
        for (size_t i = 0; i < arr->count; i++) {
          unsigned char *row = base + i * (size_t)buf->elem_bytes;
          for (uint32_t k = 0; k < buf->field_count; k++) {
            if (desc->slot_kinds[k] == JYT_FLAT_SLOT_VALUE) {
              jyt_cagg_set_immortal_recursive((JytValue *)(void *)(row + desc->offsets[k] - JYT_JSON_SHAPED_VALUES_OFFSET), immortal);
            }
          }
        }
      } else {
        JytValue *vals = (JytValue *)(void *)base;
        size_t total = arr->count * (size_t)buf->field_count;
        for (size_t i = 0; i < total; i++) jyt_cagg_set_immortal_recursive(&vals[i], immortal);
      }
    }
    __atomic_store_n(&arr->refs, immortal ? JYT_IMMORTAL_REFS_SZ : (size_t)1u, __ATOMIC_RELAXED);
  }
}

static uint32_t jyt_cagg_read_u32(const uint8_t *p, size_t *pos, size_t len, int *ok) {
  if (*pos + 4u > len) { *ok = 0; return 0u; }
  size_t i = *pos;
  *pos = i + 4u;
  return (uint32_t)p[i] | ((uint32_t)p[i + 1] << 8) | ((uint32_t)p[i + 2] << 16) | ((uint32_t)p[i + 3] << 24);
}

static int64_t jyt_cagg_read_i64_le(const uint8_t *p, size_t *pos, size_t len, int *ok) {
  if (*pos + 8u > len) { *ok = 0; return 0; }
  size_t i = *pos;
  *pos = i + 8u;
  uint64_t u = (uint64_t)p[i] | ((uint64_t)p[i + 1] << 8) | ((uint64_t)p[i + 2] << 16) | ((uint64_t)p[i + 3] << 24) |
               ((uint64_t)p[i + 4] << 32) | ((uint64_t)p[i + 5] << 40) | ((uint64_t)p[i + 6] << 48) | ((uint64_t)p[i + 7] << 56);
  return (int64_t)u;
}

static double jyt_cagg_read_f64_be(const uint8_t *p, size_t *pos, size_t len, int *ok) {
  if (*pos + 8u > len) { *ok = 0; return 0.0; }
  size_t i = *pos;
  *pos = i + 8u;
  uint64_t u = ((uint64_t)p[i] << 56) | ((uint64_t)p[1 + i] << 48) | ((uint64_t)p[2 + i] << 40) | ((uint64_t)p[3 + i] << 32) |
               ((uint64_t)p[4 + i] << 24) | ((uint64_t)p[5 + i] << 16) | ((uint64_t)p[6 + i] << 8) | (uint64_t)p[7 + i];
  union { uint64_t u; double d; } pun = { u };
  return pun.d;
}

static JytValue jyt_cagg_decode_val(const uint8_t *p, size_t *pos, size_t len, int *ok);

static JytValue jyt_cagg_decode_typed_array(uint8_t akind, uint32_t cnt, const uint8_t *p, size_t *pos, size_t len, int *ok) {
  JytValue *abox = jyt_llvm_json_array_literal_seed_value((long)cnt);
  for (uint32_t i = 0; i < cnt && *ok; i++) {
    if (*pos >= len) { *ok = 0; break; }
    uint8_t etag = p[(*pos)++];
    if (akind == 1u && etag == 3u) {
      abox = jyt_llvm_array_push_i64_owned(abox, jyt_cagg_read_i64_le(p, pos, len, ok));
    } else if (akind == 2u && etag == 4u) {
      abox = jyt_llvm_array_push_f64_owned(abox, jyt_cagg_read_f64_be(p, pos, len, ok));
    } else if (akind == 3u && (etag == 1u || etag == 2u)) {
      abox = jyt_llvm_array_push_bool_owned(abox, etag == 2u ? 1 : 0);
    } else {
      *ok = 0;
    }
  }
  JytValue out = *abox;
  out.box_refs = 0;
  jyt_box_cell_retire(abox);
  return out;
}

static JytValue jyt_cagg_decode_val(const uint8_t *p, size_t *pos, size_t len, int *ok) {
  if (!*ok || *pos >= len) { *ok = 0; return jyt_nil(); }
  uint8_t tag = p[(*pos)++];
  if (tag == 0u) return jyt_nil();
  if (tag == 1u) return jyt_bool(0);
  if (tag == 2u) return jyt_bool(1);
  if (tag == 3u) return jyt_i64_to_value(jyt_cagg_read_i64_le(p, pos, len, ok));
  if (tag == 4u) return jyt_float(jyt_cagg_read_f64_be(p, pos, len, ok));
  if (tag == 5u) {
    uint32_t slen = jyt_cagg_read_u32(p, pos, len, ok);
    if (!*ok || *pos + (size_t)slen > len) { *ok = 0; return jyt_nil(); }
    const char *s = (const char *)(p + *pos);
    *pos += (size_t)slen;
    return jyt_string_from_range(s, (size_t)slen);
  }
  if (tag == 6u) {
    if (*pos >= len) { *ok = 0; return jyt_nil(); }
    uint8_t akind = p[(*pos)++];
    uint32_t cnt = jyt_cagg_read_u32(p, pos, len, ok);
    if (!*ok) return jyt_nil();
    if (akind >= 1u && akind <= 3u) return jyt_cagg_decode_typed_array(akind, cnt, p, pos, len, ok);
    JytJsonArray *arr = jyt_json_array_new();
    for (uint32_t i = 0; i < cnt && *ok; i++) jyt_json_array_append_take(arr, jyt_cagg_decode_val(p, pos, len, ok));
    return jyt_json_array_value_take(arr);
  }
  if (tag == 7u) {
    uint32_t cnt = jyt_cagg_read_u32(p, pos, len, ok);
    JytJsonObject *obj = jyt_json_object_new();
    for (uint32_t i = 0; i < cnt && *ok; i++) {
      uint32_t klen = jyt_cagg_read_u32(p, pos, len, ok);
      if (!*ok || *pos + (size_t)klen > len) { *ok = 0; break; }
      const char *kptr = (const char *)(p + *pos);
      *pos += (size_t)klen;
      jyt_json_object_set_take_range(obj, kptr, (size_t)klen, jyt_cagg_decode_val(p, pos, len, ok));
    }
    return jyt_json_value_take(obj);
  }
  *ok = 0;
  return jyt_nil();
}

__attribute__((noinline)) void *jyt_mir_rt_cagg_init(void *slot_ptr, const void *desc, int64_t len) {
  if (!slot_ptr) return NULL;
  JytValue **slot = (JytValue **)slot_ptr;
  pthread_mutex_lock(&jyt_cagg_init_mutex);
  JytValue *existing = __atomic_load_n(slot, __ATOMIC_ACQUIRE);
  if (existing) {
    pthread_mutex_unlock(&jyt_cagg_init_mutex);
    return existing;
  }
  JytRegionSuspend saved_region = jyt_region_suspend_begin();
  size_t pos = 0;
  int ok = (desc != NULL && len > 0);
  JytValue built = jyt_cagg_decode_val((const uint8_t *)desc, &pos, len > 0 ? (size_t)len : 0u, &ok);
  JytValue *box = jyt_llvm_box_value(built);
  jyt_value_prepare_global_share(box);
  jyt_cagg_set_immortal_recursive(box, 1);
  __atomic_store_n(&box->box_refs, JYT_IMMORTAL_REFS32, __ATOMIC_RELAXED);
  jyt_region_suspend_end(saved_region);
  if (jyt_cagg_slots_count == jyt_cagg_slots_cap) {
    size_t next_cap = jyt_cagg_slots_cap ? jyt_cagg_slots_cap * 2u : 64u;
    JytValue ***grown = (JytValue ***)realloc(jyt_cagg_slots, next_cap * sizeof(JytValue **));
    if (grown) {
      jyt_cagg_slots = grown;
      jyt_cagg_slots_cap = next_cap;
    }
  }
  if (jyt_cagg_slots_count < jyt_cagg_slots_cap) {
    jyt_rt_containers_ensure_ops();
    jyt_cagg_slots[jyt_cagg_slots_count++] = slot;
  }
  __atomic_store_n(slot, box, __ATOMIC_RELEASE);
  pthread_mutex_unlock(&jyt_cagg_init_mutex);
  return box;
}

void *jyt_mir_rt_cagg_load(void *cagg, int64_t len) {
  void *cached = __atomic_load_n((void **)cagg, __ATOMIC_ACQUIRE);
  if (__builtin_expect(cached != NULL, 1)) return cached;
  return jyt_mir_rt_cagg_init(cagg, (const unsigned char *)cagg + 8, len);
}

int64_t jyt_mir_rt_pre_arr(JytValue *c, int64_t elem_kind, int64_t mut, int64_t *out_cnt, void **out_items) {
  if (__builtin_expect(c == NULL || ((uintptr_t)c & 1u) != 0u, 0)) return 0;
  if (mut) {
    if (__builtin_expect(jyt_array_fast_bypass ||
                         atomic_load_explicit(&jyt_concurrent_user_threads, memory_order_relaxed) != 0 ||
                         c->box_refs != 0, 0)) {
      return 0;
    }
  }
  if (__builtin_expect(c->kind != JYT_ARRAY || c->as.array_value == NULL, 0)) return 0;
  JytJsonArray *arr = c->as.array_value;
  JytArrayRepr want = elem_kind == 0 ? JYT_ARRAY_REPR_I64
                    : (elem_kind == 1 ? JYT_ARRAY_REPR_F64 : JYT_ARRAY_REPR_BOOL);
  if (__builtin_expect(jyt_json_array_repr(arr) != want || (mut && !jyt_rc_array_is_unique(arr)), 0)) return 0;
  *out_cnt = (int64_t)arr->count;
  *out_items = arr->storage.raw_data;
  return 1;
}

int64_t jyt_mir_rt_pre_arr_ensure_unique(JytValue *c, int64_t elem_kind, int64_t mut, int64_t *out_cnt, void **out_items) {
  if (__builtin_expect(c == NULL || ((uintptr_t)c & 1u) != 0u, 0)) return 0;
  if (mut) {
    if (__builtin_expect(jyt_array_fast_bypass ||
                         atomic_load_explicit(&jyt_concurrent_user_threads, memory_order_relaxed) != 0 ||
                         c->box_refs != 0, 0)) {
      return 0;
    }
  }
  if (__builtin_expect(c->kind != JYT_ARRAY || c->as.array_value == NULL, 0)) return 0;
  JytJsonArray *arr = c->as.array_value;
  JytArrayRepr want = elem_kind == 0 ? JYT_ARRAY_REPR_I64
                    : (elem_kind == 1 ? JYT_ARRAY_REPR_F64 : JYT_ARRAY_REPR_BOOL);
  if (__builtin_expect(jyt_json_array_repr(arr) != want, 0)) return 0;
  if (mut && !jyt_rc_array_is_unique(arr)) {
    jyt_box_assert_sole(c, __func__);
    JytJsonArray *copy = jyt_json_array_clone(arr);
    jyt_json_array_release(arr);
    c->as.array_value = copy;
    arr = copy;
  }
  *out_cnt = (int64_t)arr->count;
  *out_items = arr->storage.raw_data;
  return 1;
}

void jyt_debug_bounds_check(int64_t idx, int64_t cnt) {
  if (__builtin_expect((uint64_t)idx >= (uint64_t)cnt, 0)) {
    fprintf(stderr, "hey: JYT_DEBUG_BOUNDS violation: index %lld out of bounds [0, %lld)\n",
            (long long)idx, (long long)cnt);
    abort();
  }
}

__attribute__((noinline, cold)) static int64_t jyt_mir_rt_dense_get_i64_oob(JytValue *c, int64_t idx) {
  return jyt_llvm_array_get_i64(c, idx);
}
__attribute__((noinline, cold)) static double jyt_mir_rt_dense_get_f64_oob(JytValue *c, int64_t idx) {
  return jyt_llvm_array_get_f64(c, idx);
}
__attribute__((noinline, cold)) static int64_t jyt_mir_rt_dense_get_bool_oob(JytValue *c, int64_t idx) {
  return jyt_llvm_array_get_bool(c, idx);
}
__attribute__((noinline, cold)) static JytValue *jyt_mir_rt_dense_get_mi_oob(JytValue *c, int64_t idx) {
  return jyt_llvm_array_get_mi(c, idx);
}
__attribute__((noinline, cold)) static JytValue *jyt_mir_rt_dense_set_i64_oob(JytValue *c, int64_t idx, int64_t val) {
  return jyt_llvm_array_set_i64_take_receiver(c, idx, val);
}
__attribute__((noinline, cold)) static JytValue *jyt_mir_rt_dense_set_f64_oob(JytValue *c, int64_t idx, double val) {
  return jyt_llvm_array_set_f64_take_receiver(c, idx, val);
}
__attribute__((noinline, cold)) static JytValue *jyt_mir_rt_dense_set_bool_oob(JytValue *c, int64_t idx, int64_t val) {
  return jyt_llvm_array_set_bool_take_receiver(c, idx, val);
}

int64_t jyt_mir_rt_dense_get_i64(JytValue *c, const void *items, int64_t cnt, int64_t idx) {
  if (__builtin_expect((uint64_t)idx < (uint64_t)cnt, 1)) {
    return ((const int64_t *)items)[(size_t)idx];
  }
  return jyt_mir_rt_dense_get_i64_oob(c, idx);
}

double jyt_mir_rt_dense_get_f64(JytValue *c, const void *items, int64_t cnt, int64_t idx) {
  if (__builtin_expect((uint64_t)idx < (uint64_t)cnt, 1)) {
    return ((const double *)items)[(size_t)idx];
  }
  return jyt_mir_rt_dense_get_f64_oob(c, idx);
}

int64_t jyt_mir_rt_dense_get_bool(JytValue *c, const void *items, int64_t cnt, int64_t idx) {
  if (__builtin_expect((uint64_t)idx < (uint64_t)cnt, 1)) {
    return ((const uint8_t *)items)[(size_t)idx] ? 1 : 0;
  }
  return jyt_mir_rt_dense_get_bool_oob(c, idx);
}

JytValue *jyt_mir_rt_dense_get_mi(JytValue *c, const void *items, int64_t cnt, int64_t idx) {
  if (__builtin_expect((uint64_t)idx < (uint64_t)cnt, 1)) {
    return jyt_llvm_i64_to_mi(((const int64_t *)items)[(size_t)idx]);
  }
  return jyt_mir_rt_dense_get_mi_oob(c, idx);
}

JytValue *jyt_mir_rt_dense_set_i64(JytValue *c, void *items, int64_t cnt, int64_t idx, int64_t val) {
  if (__builtin_expect((uint64_t)idx < (uint64_t)cnt, 1)) {
    jyt_fast_json_puts++;
    ((int64_t *)items)[(size_t)idx] = val;
    return c;
  }
  return jyt_mir_rt_dense_set_i64_oob(c, idx, val);
}

JytValue *jyt_mir_rt_dense_set_f64(JytValue *c, void *items, int64_t cnt, int64_t idx, double val) {
  if (__builtin_expect((uint64_t)idx < (uint64_t)cnt && isfinite(val), 1)) {
    jyt_fast_json_puts++;
    ((double *)items)[(size_t)idx] = val;
    return c;
  }
  return jyt_mir_rt_dense_set_f64_oob(c, idx, val);
}

JytValue *jyt_mir_rt_dense_set_bool(JytValue *c, void *items, int64_t cnt, int64_t idx, int64_t val) {
  if (__builtin_expect((uint64_t)idx < (uint64_t)cnt, 1)) {
    jyt_fast_json_puts++;
    ((uint8_t *)items)[(size_t)idx] = val ? 1u : 0u;
    return c;
  }
  return jyt_mir_rt_dense_set_bool_oob(c, idx, val);
}

__attribute__((noinline, cold)) static JytValue *jyt_mir_rt_dense_set_mi_slow(
    JytValue *c, int64_t *cnt_ptr, int64_t idx, JytValue *val) {
  *cnt_ptr = 0;
  return jyt_llvm_array_set_mi_take_receiver(c, idx, val);
}

JytValue *jyt_mir_rt_dense_set_mi(JytValue *c, void *items, int64_t *cnt_ptr, int64_t idx, JytValue *val) {
  int64_t cnt = *cnt_ptr;
  if (__builtin_expect(jyt_mi_is_inline(val) && (uint64_t)idx < (uint64_t)cnt, 1)) {
    jyt_fast_json_puts++;
    ((int64_t *)items)[(size_t)idx] = jyt_mi_decode_inline(val);
    return c;
  }
  return jyt_mir_rt_dense_set_mi_slow(c, cnt_ptr, idx, val);
}

__attribute__((noinline, cold)) static void jyt_mir_rt_inplace_put_oob(void) {
  jyt_llvm_list_put_outside();
}

__attribute__((noinline, cold)) static void jyt_mir_rt_inplace_put_nonfinite(void) {
  jyt_llvm_fail_float_not_finite();
}

void jyt_mir_rt_inplace_set_i64(void *items, int64_t cnt, int64_t idx, int64_t val,
                                uint8_t *dirty, int64_t *saved_idx, int64_t *saved_val) {
  if (__builtin_expect((uint64_t)idx >= (uint64_t)cnt, 0)) {
    jyt_mir_rt_inplace_put_oob();
    return;
  }
  int64_t *p = &((int64_t *)items)[(size_t)idx];
  if (!*dirty) {
    *saved_idx = idx;
    *saved_val = *p;
    *dirty = 1u;
  }
  *p = val;
  jyt_fast_json_puts++;
}

void jyt_mir_rt_inplace_set_f64(void *items, int64_t cnt, int64_t idx, double val,
                                uint8_t *dirty, int64_t *saved_idx, double *saved_val) {
  if (__builtin_expect((uint64_t)idx >= (uint64_t)cnt, 0)) {
    jyt_mir_rt_inplace_put_oob();
    return;
  }
  if (__builtin_expect(!isfinite(val), 0)) {
    jyt_mir_rt_inplace_put_nonfinite();
    return;
  }
  double *p = &((double *)items)[(size_t)idx];
  if (!*dirty) {
    *saved_idx = idx;
    *saved_val = *p;
    *dirty = 1u;
  }
  *p = val;
  jyt_fast_json_puts++;
}

void jyt_mir_rt_inplace_set_bool(void *items, int64_t cnt, int64_t idx, int64_t val,
                                 uint8_t *dirty, int64_t *saved_idx, uint8_t *saved_val) {
  if (__builtin_expect((uint64_t)idx >= (uint64_t)cnt, 0)) {
    jyt_mir_rt_inplace_put_oob();
    return;
  }
  uint8_t *p = &((uint8_t *)items)[(size_t)idx];
  if (!*dirty) {
    *saved_idx = idx;
    *saved_val = *p;
    *dirty = 1u;
  }
  *p = val ? 1u : 0u;
  jyt_fast_json_puts++;
}

void jyt_mir_rt_inplace_restore_i64(void *items, uint8_t *dirty, int64_t saved_idx, int64_t saved_val) {
  if (*dirty) {
    ((int64_t *)items)[(size_t)saved_idx] = saved_val;
    *dirty = 0u;
  }
}

void jyt_mir_rt_inplace_restore_f64(void *items, uint8_t *dirty, int64_t saved_idx, double saved_val) {
  if (*dirty) {
    ((double *)items)[(size_t)saved_idx] = saved_val;
    *dirty = 0u;
  }
}

void jyt_mir_rt_inplace_restore_bool(void *items, uint8_t *dirty, int64_t saved_idx, uint8_t saved_val) {
  if (*dirty) {
    ((uint8_t *)items)[(size_t)saved_idx] = saved_val;
    *dirty = 0u;
  }
}

void jyt_mir_rt_post_dense_puts(int64_t count) {
  if (__builtin_expect(count > 0, 1)) {
    jyt_fast_json_puts += (uint64_t)count;
  }
}

int64_t jyt_mir_rt_pre_push_scalar(JytValue *c, int64_t elem_kind, int64_t add_count, void **out_dst) {
  if (__builtin_expect(add_count <= 0, 0)) return 0;
  if (__builtin_expect(jyt_array_fast_bypass ||
                       atomic_load_explicit(&jyt_concurrent_user_threads, memory_order_relaxed) != 0 ||
                       c == NULL || ((uintptr_t)c & 1u) != 0u ||
                       c->box_refs != 0 || c->kind != JYT_ARRAY || c->as.array_value == NULL, 0)) {
    return 0;
  }
  JytArrayRepr want = elem_kind == 0 ? JYT_ARRAY_REPR_I64
                    : (elem_kind == 1 ? JYT_ARRAY_REPR_F64
                    : (elem_kind == 2 ? JYT_ARRAY_REPR_BOOL : JYT_ARRAY_REPR_EMPTY));
  if (__builtin_expect(want == JYT_ARRAY_REPR_EMPTY, 0)) return 0;
  JytJsonArray *arr = c->as.array_value;
  if (__builtin_expect(!jyt_rc_array_is_unique(arr), 0)) return 0;
  JytArrayRepr repr = jyt_json_array_repr(arr);
  if (repr != want && repr != JYT_ARRAY_REPR_EMPTY) return 0;
  size_t add_sz = (size_t)add_count;
  if (__builtin_expect(add_sz > ((size_t)1 << 30) || arr->count > ((size_t)1 << 30) - add_sz, 0)) return 0;
  size_t need = arr->count + add_sz;
  size_t cap = jyt_json_array_capacity(arr);
  if (repr == JYT_ARRAY_REPR_EMPTY) {
    if (jyt_json_array_values_inline(arr) && arr->storage.raw_data && cap >= need) {
      arr->capacity = (arr->capacity & ~JYT_JSON_ARRAY_REPR_MASK) | jyt_json_array_repr_bits(want);
    } else {
      jyt_json_array_resize_storage(arr, need, want);
    }
  } else if (need > cap || !arr->storage.raw_data) {
    jyt_json_array_resize_storage(arr, need, want);
  }
  if (__builtin_expect(!arr->storage.raw_data, 0)) return 0;
  size_t esz = jyt_json_array_elem_size(want);
  *out_dst = (void *)((unsigned char *)arr->storage.raw_data + arr->count * esz);
  return 1;
}

void jyt_mir_rt_post_push_scalar(JytValue *c, int64_t add_count) {
  if (__builtin_expect(c != NULL && c->as.array_value != NULL && add_count > 0, 1)) {
    c->as.array_value->count += (size_t)add_count;
    jyt_fast_array_appends += (uint64_t)add_count;
  }
}

int64_t jyt_mir_rt_pre_push_i64(JytValue *c, int64_t add_count, void **out_dst) {
  return jyt_mir_rt_pre_push_scalar(c, 0, add_count, out_dst);
}

void jyt_mir_rt_post_push_i64(JytValue *c, int64_t add_count) {
  jyt_mir_rt_post_push_scalar(c, add_count);
}

JYT_RT_INTERNAL void jyt_mir_drain_const_aggregates(void) {
  pthread_mutex_lock(&jyt_cagg_init_mutex);
  JytValue ***slots = jyt_cagg_slots;
  size_t n = jyt_cagg_slots_count;
  jyt_cagg_slots = NULL;
  jyt_cagg_slots_count = 0;
  jyt_cagg_slots_cap = 0;
  pthread_mutex_unlock(&jyt_cagg_init_mutex);
  if (!slots) return;
  for (size_t i = 0; i < n; i++) {
    JytValue *box = __atomic_exchange_n(slots[i], NULL, __ATOMIC_ACQ_REL);
    if (box) {
      jyt_cagg_set_immortal_recursive(box, 0);
      __atomic_store_n(&box->box_refs, 0u, __ATOMIC_RELAXED);
      jyt_llvm_release_value_ptr(box);
    }
  }
  free(slots);
}

/* ---- Unboxed IntArray & Bytes `managed_int` (`mi`) helpers ---- */

long jyt_llvm_byte_at_mi_i64(JytValue *value, JytValue *index) {
  if (!value || value->kind != JYT_BYTES) {
    jyt_runtime_error("Bytes.at expects bytes");
    return 0;
  }
  int64_t idx = 0;
  if (!jyt_mi_fits_i64(index, &idx)) {
    JytValue key = jyt_mi_peek_value(index);
    jyt_index_value_in_range(value, &key);
    return 0;
  }
  if (idx < 0 || (uint64_t)idx >= (uint64_t)jyt_bytes_value_length(value)) {
    jyt_index_outside_fail((long)idx, jyt_bytes_value_length(value), "Bytes");
    return 0;
  }
  return (long)jyt_bytes_value_data(value)[(size_t)idx];
}

int64_t jyt_llvm_array_get_mi_idx_i64(JytValue *collection, JytValue *index) {
  int64_t idx = 0;
  if (__builtin_expect(jyt_mi_fits_i64(index, &idx), 1)) {
    return jyt_llvm_array_get_i64(collection, idx);
  }
  JytValue key = jyt_mi_peek_value(index);
  JytValue *boxed = jyt_llvm_index_read_value(collection, &key);
  int64_t out = (int64_t)jyt_llvm_value_to_i64(boxed);
  jyt_llvm_release_value_ptr(boxed);
  return out;
}

__attribute__((noinline)) static JytValue *jyt_llvm_array_get_mi_slow(JytValue *collection, int64_t index) {
  if (collection != NULL && collection->kind == JYT_ARRAY && collection->as.array_value != NULL) {
    JytJsonArray *array = collection->as.array_value;
    if (index >= 0 && (uint64_t)index < (uint64_t)array->count) {
      JytArrayRepr repr = jyt_json_array_repr(array);
      if (repr == JYT_ARRAY_REPR_BOXED) return jyt_llvm_checked_mi_value(&array->storage.items[(size_t)index]);
      if (repr == JYT_ARRAY_REPR_F64) return jyt_llvm_i64_to_mi((int64_t)array->storage.f64_items[(size_t)index]);
    }
  }
  JytValue key = jyt_i64_to_value(index);
  JytValue *boxed = jyt_llvm_index_read_value(collection, &key);
  jyt_value_release(key);
  JytValue *out = jyt_llvm_checked_mi_value(boxed);
  jyt_llvm_release_value_ptr(boxed);
  return out;
}

JytValue *jyt_llvm_array_get_mi(JytValue *collection, int64_t index) {
  if (__builtin_expect(collection != NULL && ((uintptr_t)collection & 1u) == 0u &&
                       collection->kind == JYT_ARRAY && collection->as.array_value != NULL, 1)) {
    JytJsonArray *array = collection->as.array_value;
    if (__builtin_expect((uint64_t)index < (uint64_t)array->count &&
                         jyt_json_array_repr(array) == JYT_ARRAY_REPR_I64, 1)) {
      return jyt_llvm_i64_to_mi(array->storage.i64_items[(size_t)index]);
    }
  }
  return jyt_llvm_array_get_mi_slow(collection, index);
}

__attribute__((noinline)) static JytValue *jyt_llvm_array_get_mi_mi_slow(JytValue *collection, JytValue *index) {
  int64_t idx = 0;
  if (jyt_mi_fits_i64(index, &idx)) return jyt_llvm_array_get_mi(collection, idx);
  JytValue key = jyt_mi_peek_value(index);
  JytValue *boxed = jyt_llvm_index_read_value(collection, &key);
  JytValue *out = jyt_llvm_checked_mi_value(boxed);
  jyt_llvm_release_value_ptr(boxed);
  return out;
}

JytValue *jyt_llvm_array_get_mi_mi(JytValue *collection, JytValue *index) {
  if (__builtin_expect(jyt_mi_is_inline(index), 1)) {
    return jyt_llvm_array_get_mi(collection, jyt_mi_decode_inline(index));
  }
  return jyt_llvm_array_get_mi_mi_slow(collection, index);
}

JytValue *jyt_llvm_array_set_mi(JytValue *collection, int64_t index, JytValue *value) {
  int64_t iv = 0;
  if (__builtin_expect(jyt_mi_fits_i64(value, &iv), 1)) {
    return jyt_llvm_array_set_i64(collection, index, iv);
  }
  JytValue key = jyt_i64_to_value(index);
  JytValue val = jyt_mi_peek_value(value);
  JytValue *out = jyt_llvm_json_put_value(collection, &key, &val);
  jyt_value_release(key);
  return out;
}

__attribute__((noinline)) static JytValue *jyt_llvm_array_set_mi_take_receiver_slow(JytValue *collection, int64_t index, JytValue *value) {
  int64_t iv = 0;
  if (jyt_mi_fits_i64(value, &iv)) return jyt_llvm_array_set_i64_take_receiver(collection, index, iv);
  JytValue key = jyt_i64_to_value(index);
  JytValue val = jyt_mi_peek_value(value);
  JytValue *out = jyt_llvm_json_put_value_take_receiver(collection, &key, &val);
  jyt_value_release(key);
  return out;
}

JytValue *jyt_llvm_array_set_mi_take_receiver(JytValue *collection, int64_t index, JytValue *value) {
  if (__builtin_expect(jyt_mi_is_inline(value), 1)) {
    return jyt_llvm_array_set_i64_take_receiver(collection, index, jyt_mi_decode_inline(value));
  }
  return jyt_llvm_array_set_mi_take_receiver_slow(collection, index, value);
}

JytValue *jyt_llvm_array_set_mi_mi(JytValue *collection, JytValue *index, JytValue *value) {
  int64_t idx = 0;
  if (__builtin_expect(jyt_mi_fits_i64(index, &idx), 1)) {
    return jyt_llvm_array_set_mi(collection, idx, value);
  }
  JytValue key = jyt_mi_peek_value(index);
  JytValue val = jyt_mi_peek_value(value);
  return jyt_llvm_json_put_value(collection, &key, &val);
}

JytValue *jyt_llvm_array_set_mi_mi_take_receiver(JytValue *collection, JytValue *index, JytValue *value) {
  int64_t idx = 0;
  if (__builtin_expect(jyt_mi_fits_i64(index, &idx), 1)) {
    return jyt_llvm_array_set_mi_take_receiver(collection, idx, value);
  }
  JytValue key = jyt_mi_peek_value(index);
  JytValue val = jyt_mi_peek_value(value);
  return jyt_llvm_json_put_value_take_receiver(collection, &key, &val);
}

JytValue *jyt_llvm_array_push_mi(JytValue *collection, JytValue *value) {
  int64_t iv = 0;
  if (__builtin_expect(jyt_mi_fits_i64(value, &iv), 1)) {
    return jyt_llvm_array_push_i64(collection, iv);
  }
  JytValue val = jyt_mi_peek_value(value);
  return jyt_llvm_json_push_value(collection, &val);
}

JytValue *jyt_llvm_array_push_mi_owned(JytValue *collection, JytValue *value) {
  int64_t iv = 0;
  if (__builtin_expect(jyt_mi_fits_i64(value, &iv), 1)) {
    return jyt_llvm_array_push_i64_owned(collection, iv);
  }
  JytValue val = jyt_mi_peek_value(value);
  return jyt_llvm_json_push_value_owned(collection, &val);
}

JytValue *jyt_llvm_array_push_mi_take_receiver(JytValue *collection, JytValue *value) {
  int64_t iv = 0;
  if (__builtin_expect(jyt_mi_fits_i64(value, &iv), 1)) {
    return jyt_llvm_array_push_i64_take_receiver(collection, iv);
  }
  JytValue val = jyt_mi_peek_value(value);
  return jyt_llvm_json_push_value_take_receiver(collection, &val);
}

/* ---- Single-probe JytJsonObject lookup/insert & Map.{update,increment} ---- */

static JytValue *jyt_json_object_probe_or_insert(JytJsonObject *object, const char *key, size_t length,
                                                 int share_sds_key, int *inserted_out) {
  JYT_RC_ASSERT_LIVE("json_object", "jyt_json_object_probe_or_insert", object);
  if (jyt_json_object_is_flat(object)) {
    jyt_json_object_unshape(object);
  }
  if (jyt_json_object_is_shaped(object)) {
    const char *const *keys = jyt_json_shaped_keys(object);
    for (uint32_t i = 0; i < object->count; i++) {
      if (jyt_json_shaped_key_equal(keys[i], key, length)) {
        *inserted_out = 0;
        return &jyt_json_shaped_values(object)[i];
      }
    }
    jyt_json_object_unshape(object);
  }
  if (!object->index && object->count >= JYT_JSON_INDEX_THRESHOLD) jyt_json_index_build(object);
  if (object->index) {
    JytJsonHashIndex *index = object->index;
    if (__builtin_expect(object->count <= 32u, 0)) {
      size_t last = __atomic_load_n(&index->last_hit, __ATOMIC_RELAXED);
      if (last && last <= object->count) {
        JytJsonPair *pair = &object->entries[last - 1u];
        if (pair->key && jyt_json_key_equal_range(pair->key, jyt_json_pair_key_length(object, pair), key, length)) {
          *inserted_out = 0;
          return &pair->value;
        }
      }
    }
    uint64_t hash = share_sds_key ? jyt_json_key_hash_sds(key, length) : jyt_json_key_hash(key, length);
    uint64_t tag = JYT_JSON_SLOT_TAG(hash);
    size_t pos = (size_t)hash & index->mask;
    for (;;) {
      uint64_t slot = index->slots[pos];
      if (slot == 0) break;
      if ((slot & 0xffffffff00000000ULL) == tag) {
        size_t entry = JYT_JSON_SLOT_ENTRY(slot);
        JytJsonPair *pair = &object->entries[entry - 1u];
        if (pair->key && jyt_json_key_equal_range(pair->key, jyt_json_pair_key_length(object, pair), key, length)) {
          if (__builtin_expect(object->count <= 32u, 0)) {
            __atomic_store_n(&index->last_hit, entry, __ATOMIC_RELAXED);
          }
          *inserted_out = 0;
          return &pair->value;
        }
      }
      pos = (pos + 1u) & index->mask;
    }
    jyt_json_object_promote_borrowed_keys(object);
    jyt_json_object_reserve(object, object->count + 1u);
    size_t entry_idx = object->count++;
    JytJsonPair *pair = &object->entries[entry_idx];
    if (share_sds_key) {
      jyt_sds_retain(key);
      pair->key = (char *)key;
    } else {
      pair->key = jyt_json_key_copy_range(key, length);
    }
    object->keys_borrowed = 0;
    jyt_slot_clear_nil(&pair->value);
    if ((index->used + 1u) * 10u >= index->capacity * 7u) {
      jyt_json_index_add(object, entry_idx);
    } else {
      index->slots[pos] = tag | (uint64_t)(entry_idx + 1u);
      index->used++;
    }
    if (object->index) __atomic_store_n(&object->index->last_hit, entry_idx + 1u, __ATOMIC_RELAXED);
    jyt_json_object_invalidate_shape(object);
    *inserted_out = 1;
    return &pair->value;
  }
  for (uint32_t i = 0; i < object->count; i++) {
    JytJsonPair *pair = &object->entries[i];
    if (pair->key && jyt_json_key_equal_range(pair->key, jyt_json_pair_key_length(object, pair), key, length)) {
      *inserted_out = 0;
      return &pair->value;
    }
  }
  jyt_json_object_promote_borrowed_keys(object);
  jyt_json_object_reserve(object, object->count + 1u);
  size_t entry_idx = object->count++;
  JytJsonPair *pair = &object->entries[entry_idx];
  if (share_sds_key) {
    jyt_sds_retain(key);
    pair->key = (char *)key;
  } else {
    pair->key = jyt_json_key_copy_range(key, length);
  }
  object->keys_borrowed = 0;
  jyt_slot_clear_nil(&pair->value);
  if (object->count >= JYT_JSON_INDEX_THRESHOLD) jyt_json_index_build(object);
  jyt_json_object_invalidate_shape(object);
  *inserted_out = 1;
  return &pair->value;
}

static inline int jyt_str_can_share_sds_key(const JytStr *key, const char *kdata, size_t klen) {
  if (jyt_str_is_short(key)) return 0;
  JytStrClass klass = jyt_str_class(key);
  if (klass != JYT_STR_OWNED && klass != JYT_STR_STATIC) return 0;
  return kdata != NULL && jyt_sds_length(kdata) == klen;
}

JytValue *jyt_llvm_json_put_str_str(JytValue *collection, const JytStr *key, const JytStr *value) {
  if (!collection || !key || !value) return jyt_llvm_box_value(jyt_nil());
  JytValue key_view = jyt_str_borrowed_key_value(key);
  JytValue val = {0};
  jyt_value_set_str_consume(&val, jyt_str_to_owned(value));
  JytValue *out = jyt_llvm_json_put_value(collection, &key_view, &val);
  jyt_value_release(val);
  jyt_str_borrowed_key_release(&key_view);
  return out;
}

JytValue *jyt_llvm_json_put_str_str_take_receiver(JytValue *collection, const JytStr *key, const JytStr *value) {
  if (collection && key && value && collection->box_refs == 0 && collection->kind == JYT_JSON && collection->as.json_value) {
    const char *kdata = jyt_str_data(key);
    size_t klen = jyt_str_length(key);
    if (__builtin_expect(klen == 0 || kdata[0] != JYT_MAP_INT_KEY_MARK, 1)) {
      jyt_box_assert_sole(collection, __func__);
      JytJsonObject *obj = collection->as.json_value;
      JytValue sv = {0};
      jyt_value_set_str_consume(&sv, jyt_str_to_owned(value));
      if (__builtin_expect(jyt_rc_write_decision(jyt_rc_object_is_unique(obj)), 1)) {
        jyt_alloc_count(JYT_SHARD_JSON_PUT_KEY_FAST);
        int inserted = 0;
        int share = jyt_str_can_share_sds_key(key, kdata, klen);
        JytValue *slot = jyt_json_object_probe_or_insert(obj, kdata ? kdata : "", klen, share, &inserted);
        if (!inserted) jyt_value_release(*slot);
        jyt_slot_write_payload(slot, sv);
        return collection;
      }
      JytJsonObject *copy = jyt_json_object_clone(obj);
      jyt_json_object_release(obj);
      collection->as.json_value = copy;
      jyt_alloc_count(JYT_SHARD_JSON_PUT_KEY_FAST);
      int inserted = 0;
      int share = jyt_str_can_share_sds_key(key, kdata, klen);
      JytValue *slot = jyt_json_object_probe_or_insert(copy, kdata ? kdata : "", klen, share, &inserted);
      if (!inserted) jyt_value_release(*slot);
      jyt_slot_write_payload(slot, sv);
      return collection;
    }
  }
  JytValue *out = jyt_llvm_json_put_str_str(collection, key, value);
  jyt_llvm_release_value_ptr(collection);
  return out;
}

JytValue *jyt_llvm_json_put_str_i64(JytValue *collection, const JytStr *key, int64_t value) {
  if (!collection || !key) return jyt_llvm_box_value(jyt_nil());
  JytValue key_view = jyt_str_borrowed_key_value(key);
  JytValue val = jyt_i64_to_value(value);
  JytValue *out = jyt_llvm_json_put_value(collection, &key_view, &val);
  jyt_value_release(val);
  jyt_str_borrowed_key_release(&key_view);
  return out;
}

JytValue *jyt_llvm_json_put_str_i64_take_receiver(JytValue *collection, const JytStr *key, int64_t value) {
  if (collection && key && collection->box_refs == 0 && collection->kind == JYT_JSON && collection->as.json_value) {
    const char *kdata = jyt_str_data(key);
    size_t klen = jyt_str_length(key);
    if (__builtin_expect(klen == 0 || kdata[0] != JYT_MAP_INT_KEY_MARK, 1)) {
      jyt_box_assert_sole(collection, __func__);
      JytJsonObject *obj = collection->as.json_value;
      if (__builtin_expect(jyt_rc_write_decision(jyt_rc_object_is_unique(obj)), 1)) {
        jyt_alloc_count(JYT_SHARD_JSON_PUT_KEY_FAST);
        int inserted = 0;
        int share = jyt_str_can_share_sds_key(key, kdata, klen);
        JytValue *slot = jyt_json_object_probe_or_insert(obj, kdata ? kdata : "", klen, share, &inserted);
        if (!inserted) jyt_value_release(*slot);
        jyt_slot_write_payload(slot, jyt_i64_to_value(value));
        return collection;
      }
      JytJsonObject *copy = jyt_json_object_clone(obj);
      jyt_json_object_release(obj);
      collection->as.json_value = copy;
      jyt_alloc_count(JYT_SHARD_JSON_PUT_KEY_FAST);
      int inserted = 0;
      int share = jyt_str_can_share_sds_key(key, kdata, klen);
      JytValue *slot = jyt_json_object_probe_or_insert(copy, kdata ? kdata : "", klen, share, &inserted);
      if (!inserted) jyt_value_release(*slot);
      jyt_slot_write_payload(slot, jyt_i64_to_value(value));
      return collection;
    }
  }
  JytValue *out = jyt_llvm_json_put_str_i64(collection, key, value);
  jyt_llvm_release_value_ptr(collection);
  return out;
}

JytValue *jyt_llvm_json_put_str_f64(JytValue *collection, const JytStr *key, double value) {
  if (!collection || !key) return jyt_llvm_box_value(jyt_nil());
  JytValue val = jyt_float(value);
  JytValue key_view = jyt_str_borrowed_key_value(key);
  JytValue *out = jyt_llvm_json_put_value(collection, &key_view, &val);
  jyt_str_borrowed_key_release(&key_view);
  return out;
}

JytValue *jyt_llvm_json_put_str_f64_take_receiver(JytValue *collection, const JytStr *key, double value) {
  if (!isfinite(value)) {
    (void)jyt_float(value);
    jyt_llvm_release_value_ptr(collection);
    return jyt_llvm_box_value(jyt_nil());
  }
  JytValue fv = jyt_f64_to_value_unchecked(value);
  if (collection && key && collection->box_refs == 0 && collection->kind == JYT_JSON && collection->as.json_value) {
    const char *kdata = jyt_str_data(key);
    size_t klen = jyt_str_length(key);
    if (__builtin_expect(klen == 0 || kdata[0] != JYT_MAP_INT_KEY_MARK, 1)) {
      jyt_box_assert_sole(collection, __func__);
      JytJsonObject *obj = collection->as.json_value;
      if (__builtin_expect(jyt_rc_write_decision(jyt_rc_object_is_unique(obj)), 1)) {
        jyt_alloc_count(JYT_SHARD_JSON_PUT_KEY_FAST);
        int inserted = 0;
        int share = jyt_str_can_share_sds_key(key, kdata, klen);
        JytValue *slot = jyt_json_object_probe_or_insert(obj, kdata ? kdata : "", klen, share, &inserted);
        if (!inserted) jyt_value_release(*slot);
        jyt_slot_write_payload(slot, fv);
        return collection;
      }
      JytJsonObject *copy = jyt_json_object_clone(obj);
      jyt_json_object_release(obj);
      collection->as.json_value = copy;
      jyt_alloc_count(JYT_SHARD_JSON_PUT_KEY_FAST);
      int inserted = 0;
      int share = jyt_str_can_share_sds_key(key, kdata, klen);
      JytValue *slot = jyt_json_object_probe_or_insert(copy, kdata ? kdata : "", klen, share, &inserted);
      if (!inserted) jyt_value_release(*slot);
      jyt_slot_write_payload(slot, fv);
      return collection;
    }
  }
  JytValue *out = jyt_llvm_json_put_str_f64(collection, key, value);
  jyt_llvm_release_value_ptr(collection);
  return out;
}

JytValue *jyt_llvm_json_put_str_bool(JytValue *collection, const JytStr *key, int64_t value) {
  if (!collection || !key) return jyt_llvm_box_value(jyt_nil());
  JytValue key_view = jyt_str_borrowed_key_value(key);
  JytValue val = jyt_bool(value != 0);
  JytValue *out = jyt_llvm_json_put_value(collection, &key_view, &val);
  jyt_str_borrowed_key_release(&key_view);
  return out;
}

JytValue *jyt_llvm_json_put_str_bool_take_receiver(JytValue *collection, const JytStr *key, int64_t value) {
  JytValue bv = jyt_bool(value != 0);
  if (collection && key && collection->box_refs == 0 && collection->kind == JYT_JSON && collection->as.json_value) {
    const char *kdata = jyt_str_data(key);
    size_t klen = jyt_str_length(key);
    if (__builtin_expect(klen == 0 || kdata[0] != JYT_MAP_INT_KEY_MARK, 1)) {
      jyt_box_assert_sole(collection, __func__);
      JytJsonObject *obj = collection->as.json_value;
      if (__builtin_expect(jyt_rc_write_decision(jyt_rc_object_is_unique(obj)), 1)) {
        jyt_alloc_count(JYT_SHARD_JSON_PUT_KEY_FAST);
        int inserted = 0;
        int share = jyt_str_can_share_sds_key(key, kdata, klen);
        JytValue *slot = jyt_json_object_probe_or_insert(obj, kdata ? kdata : "", klen, share, &inserted);
        if (!inserted) jyt_value_release(*slot);
        jyt_slot_write_payload(slot, bv);
        return collection;
      }
      JytJsonObject *copy = jyt_json_object_clone(obj);
      jyt_json_object_release(obj);
      collection->as.json_value = copy;
      jyt_alloc_count(JYT_SHARD_JSON_PUT_KEY_FAST);
      int inserted = 0;
      int share = jyt_str_can_share_sds_key(key, kdata, klen);
      JytValue *slot = jyt_json_object_probe_or_insert(copy, kdata ? kdata : "", klen, share, &inserted);
      if (!inserted) jyt_value_release(*slot);
      jyt_slot_write_payload(slot, bv);
      return collection;
    }
  }
  JytValue *out = jyt_llvm_json_put_str_bool(collection, key, value);
  jyt_llvm_release_value_ptr(collection);
  return out;
}

JytValue *jyt_llvm_json_put_str_mi(JytValue *collection, const JytStr *key, JytValue *value) {
  int64_t iv = 0;
  if (__builtin_expect(jyt_mi_fits_i64(value, &iv), 1)) {
    return jyt_llvm_json_put_str_i64(collection, key, iv);
  }
  JytValue key_view = jyt_str_borrowed_key_value(key);
  JytValue val = jyt_mi_peek_value(value);
  JytValue *out = jyt_llvm_json_put_value(collection, &key_view, &val);
  jyt_str_borrowed_key_release(&key_view);
  return out;
}

JytValue *jyt_llvm_json_put_str_mi_take_receiver(JytValue *collection, const JytStr *key, JytValue *value) {
  int64_t iv = 0;
  if (__builtin_expect(jyt_mi_fits_i64(value, &iv), 1)) {
    return jyt_llvm_json_put_str_i64_take_receiver(collection, key, iv);
  }
  JytValue key_view = jyt_str_borrowed_key_value(key);
  JytValue val = jyt_mi_peek_value(value);
  JytValue *out = jyt_llvm_json_put_value_take_receiver(collection, &key_view, &val);
  jyt_str_borrowed_key_release(&key_view);
  return out;
}

static JytValue jyt_map_increment_add_values(JytValue existing, JytValue delta) {
  if (existing.kind == JYT_INT && delta.kind == JYT_INT) {
    long sum;
    if (__builtin_expect(!__builtin_add_overflow(existing.as.int_value, delta.as.int_value, &sum), 1)) {
      return jyt_int(sum);
    }
  }
  if (!jyt_value_is_int(existing)) {
    jyt_value_release(existing);
    jyt_value_release(delta);
    jyt_runtime_fail(JYT_FAILURE_ARITHMETIC, "Map.increment existing value must be an Int");
    return jyt_int(0);
  }
  return jyt_int_add_any(existing, delta);
}

JytValue jyt_map_increment_builtin(JytValue map, JytValue key, JytValue delta) {
  char *owned_key = NULL;
  void *slots[] = {&map, &key, &delta, &owned_key};
  JytFrameCleanup frame;
  jyt_frame_cleanup_push(&frame, slots, "VVVf", 4);
  JytValue result = jyt_nil();
  if ((map.kind != JYT_JSON && map.kind != JYT_NIL) || !jyt_value_is_int(delta)) {
    jyt_runtime_error("Map.increment expects a Map, String or Int key, and Int delta");
    goto done;
  }
  const char *key_bytes = NULL;
  size_t key_length = 0;
  if (!jyt_map_key_bytes(&key, "Map.increment", &owned_key, &key_bytes, &key_length)) goto done;
  int inplace = 0;
  JytJsonObject *obj = jyt_json_object_for_write(map, &inplace);
  if (!inplace) jyt_value_release(map);
  jyt_slot_write_payload(&map, jyt_json_value_take(obj));
  jyt_alloc_count(JYT_SHARD_JSON_PUTS);
  int inserted = 0;
  JytValue *slot = jyt_json_object_probe_or_insert(obj, key_bytes, key_length, 0, &inserted);
  JytValue delta_taken = delta;
  jyt_slot_clear_nil(&delta);
  if (inserted) {
    jyt_slot_write_payload(slot, delta_taken);
  } else {
    JytValue prev = *slot;
    jyt_slot_clear_nil(slot);
    JytValue sum = jyt_map_increment_add_values(prev, delta_taken);
    jyt_slot_write_payload(slot, sum);
  }
  result = map;
  jyt_slot_clear_nil(&map);
done:
  jyt_value_release(map);
  jyt_value_release(key);
  jyt_value_release(delta);
  free(owned_key);
  jyt_frame_cleanup_pop(&frame);
  return result;
}

JytValue *jyt_llvm_map_increment_str_i64_take_receiver(JytValue *map, const JytStr *key, int64_t delta) {
  if (map && key && map->box_refs == 0 && (map->kind == JYT_JSON || map->kind == JYT_NIL)) {
    const char *kdata = jyt_str_data(key);
    size_t klen = jyt_str_length(key);
    if (__builtin_expect(klen == 0 || kdata[0] != JYT_MAP_INT_KEY_MARK, 1)) {
      jyt_box_assert_sole(map, __func__);
      JytJsonObject *obj = map->kind == JYT_JSON ? map->as.json_value : NULL;
      if (!obj) {
        obj = jyt_json_object_new();
        map->kind = JYT_JSON;
        map->as.json_value = obj;
      } else if (!jyt_rc_write_decision(jyt_rc_object_is_unique(obj))) {
        JytJsonObject *copy = jyt_json_object_clone(obj);
        jyt_json_object_release(obj);
        obj = copy;
        map->as.json_value = obj;
      }
      jyt_alloc_count(JYT_SHARD_JSON_PUTS);
      int inserted = 0;
      int share = jyt_str_can_share_sds_key(key, kdata, klen);
      JytValue *slot = jyt_json_object_probe_or_insert(obj, kdata ? kdata : "", klen, share, &inserted);
      if (inserted) {
        jyt_slot_write_payload(slot, jyt_i64_to_value(delta));
        return map;
      }
#if LONG_MAX >= INT64_MAX
      if (__builtin_expect(slot->kind == JYT_INT, 1)) {
        long sum;
        if (__builtin_expect(!__builtin_add_overflow(slot->as.int_value, (long)delta, &sum), 1)) {
          slot->as.int_value = sum;
          return map;
        }
      }
#endif
      JytValue prev = *slot;
      jyt_slot_clear_nil(slot);
      JytValue next = jyt_map_increment_add_values(prev, jyt_i64_to_value(delta));
      jyt_slot_write_payload(slot, next);
      return map;
    }
  }
  JytValue *out = jyt_llvm_map_increment_str_i64(map, key, delta);
  jyt_llvm_release_value_ptr(map);
  return out;
}

JytValue *jyt_llvm_map_increment_str_i64(JytValue *map, const JytStr *key, int64_t delta) {
  if (!map || !key) return jyt_llvm_box_value(jyt_nil());
  JytValue receiver = *map;
  if (__builtin_expect(receiver.kind == JYT_JSON || receiver.kind == JYT_NIL, 1)) {
    JytValue *cloned_box = jyt_llvm_box_value(jyt_value_clone(receiver));
    return jyt_llvm_map_increment_str_i64_take_receiver(cloned_box, key, delta);
  }
  JytValue key_view = jyt_str_borrowed_key_value(key);
  JytValue *out = jyt_llvm_box_value(jyt_map_increment_builtin(jyt_value_clone(receiver), jyt_value_clone(key_view), jyt_i64_to_value(delta)));
  jyt_str_borrowed_key_release(&key_view);
  return out;
}

JytValue *jyt_llvm_map_increment_str_mi(JytValue *map, const JytStr *key, JytValue *delta) {
  int64_t dv = 0;
  if (__builtin_expect(jyt_mi_fits_i64(delta, &dv), 1)) {
    return jyt_llvm_map_increment_str_i64(map, key, dv);
  }
  JytValue receiver = map ? *map : jyt_nil();
  JytValue key_view = jyt_str_borrowed_key_value(key);
  JytValue *out = jyt_llvm_box_value(jyt_map_increment_builtin(jyt_value_clone(receiver), jyt_value_clone(key_view), jyt_mi_clone_value(delta)));
  jyt_str_borrowed_key_release(&key_view);
  return out;
}

JytValue *jyt_llvm_map_increment_str_mi_take_receiver(JytValue *map, const JytStr *key, JytValue *delta) {
  int64_t dv = 0;
  if (__builtin_expect(jyt_mi_fits_i64(delta, &dv), 1)) {
    return jyt_llvm_map_increment_str_i64_take_receiver(map, key, dv);
  }
  JytValue *out = jyt_llvm_map_increment_str_mi(map, key, delta);
  jyt_llvm_release_value_ptr(map);
  return out;
}

JytValue *jyt_llvm_map_increment_i64_value(JytValue *map, JytValue *key, long delta) {
  if (key && key->kind == JYT_STRING) {
    JytStr ks = jyt_value_to_heystr_borrowed(key);
    return jyt_llvm_map_increment_str_i64(map, &ks, (int64_t)delta);
  }
  if (key && key->kind == JYT_BYTES) {
    const char *bdata = (const char *)jyt_bytes_value_data(key);
    size_t blen = jyt_bytes_value_length(key);
    JytStr borrowed = jyt_str_borrow_bytes(bdata ? bdata : "", blen);
    return jyt_llvm_map_increment_str_i64(map, &borrowed, (int64_t)delta);
  }
  return jyt_llvm_box_value(jyt_map_increment_builtin(
      map ? jyt_value_clone(*map) : jyt_nil(),
      key ? jyt_value_clone(*key) : jyt_nil(),
      jyt_int(delta)));
}

JytValue *jyt_llvm_map_increment_i64_value_take_receiver(JytValue *map, JytValue *key, long delta) {
  if (key && key->kind == JYT_STRING && map != key) {
    JytStr ks = jyt_value_to_heystr_borrowed(key);
    return jyt_llvm_map_increment_str_i64_take_receiver(map, &ks, (int64_t)delta);
  }
  if (key && key->kind == JYT_BYTES && map != key) {
    const char *bdata = (const char *)jyt_bytes_value_data(key);
    size_t blen = jyt_bytes_value_length(key);
    JytStr borrowed = jyt_str_borrow_bytes(bdata ? bdata : "", blen);
    return jyt_llvm_map_increment_str_i64_take_receiver(map, &borrowed, (int64_t)delta);
  }
  JytValue *out = jyt_llvm_map_increment_i64_value(map, key, delta);
  jyt_llvm_release_value_ptr(map);
  return out;
}

JytValue *jyt_llvm_map_increment_value(JytValue *map, JytValue *key, JytValue *delta) {
  if (delta && delta->kind == JYT_INT) {
    return jyt_llvm_map_increment_i64_value(map, key, delta->as.int_value);
  }
  return jyt_llvm_box_value(jyt_map_increment_builtin(
      map ? jyt_value_clone(*map) : jyt_nil(),
      key ? jyt_value_clone(*key) : jyt_nil(),
      delta ? jyt_value_clone(*delta) : jyt_nil()));
}

JytValue *jyt_llvm_map_increment_value_take_receiver(JytValue *map, JytValue *key, JytValue *delta) {
  if (delta && delta->kind == JYT_INT && map != key && map != delta) {
    return jyt_llvm_map_increment_i64_value_take_receiver(map, key, delta->as.int_value);
  }
  JytValue *out = jyt_llvm_map_increment_value(map, key, delta);
  jyt_llvm_release_value_ptr(map);
  return out;
}

/* Invoke unary updater on `current_owned` (taking ownership of `current_owned`), returning an owned `JytValue`. */
static JytValue jyt_map_update_invoke_unary(JytValue *updater, JytValue current_owned) {
  JytValue held = current_owned;
  void *slots[] = {&held};
  JytFrameCleanup frame;
  jyt_frame_cleanup_push(&frame, slots, "V", 1);
  JytValue *argv[1] = {&held};
  JytValue *res_box = NULL;
  if (updater && updater->kind == JYT_CALLABLE && updater->as.callable_value) {
    JytCallable *def = updater->as.callable_value;
    if (def->entry && def->binding == JYT_CALLABLE_BINDS_BY_POSITION && def->arity == 1 && jyt_callable_bound_count(*updater) == 0) {
      res_box = def->entry(argv, 1);
    } else {
      res_box = jyt_llvm_callable_invoke(updater, argv, 1);
    }
  } else {
    res_box = jyt_llvm_callable_invoke(updater, argv, 1);
  }
  jyt_value_release(held);
  jyt_slot_clear_nil(&held);
  jyt_frame_cleanup_pop(&frame);
  if (!res_box) return jyt_nil();
  if (res_box->box_refs == 0) {
    JytValue out = *res_box;
    jyt_box_cell_retire(res_box);
    return out;
  }
  JytValue out = jyt_value_clone(*res_box);
  jyt_llvm_release_value_ptr(res_box);
  return out;
}

JytValue *jyt_llvm_map_update_str_value_take_receiver(JytValue *map, const JytStr *key,
                                                      JytValue *default_value, JytValue *updater) {
  if (!updater || updater->kind != JYT_CALLABLE || !updater->as.callable_value) {
    jyt_llvm_release_value_ptr(map);
    jyt_rt_non_callable_error(updater);
    return jyt_llvm_nil_value();
  }
  if (map && key && default_value && map->box_refs == 0 &&
      map != default_value && map != updater &&
      (map->kind == JYT_JSON || map->kind == JYT_NIL)) {
    const char *kdata = jyt_str_data(key);
    size_t klen = jyt_str_length(key);
    if (__builtin_expect(klen == 0 || kdata[0] != JYT_MAP_INT_KEY_MARK, 1)) {
      jyt_box_assert_sole(map, __func__);
      JytJsonObject *obj = map->kind == JYT_JSON ? map->as.json_value : NULL;
      if (!obj) {
        obj = jyt_json_object_new();
        map->kind = JYT_JSON;
        map->as.json_value = obj;
      } else if (!jyt_rc_write_decision(jyt_rc_object_is_unique(obj))) {
        JytJsonObject *copy = jyt_json_object_clone(obj);
        jyt_json_object_release(obj);
        obj = copy;
        map->as.json_value = obj;
      }
      jyt_alloc_count(JYT_SHARD_JSON_PUTS);
      int inserted = 0;
      int share = jyt_str_can_share_sds_key(key, kdata, klen);
      JytValue *slot = jyt_json_object_probe_or_insert(obj, kdata ? kdata : "", klen, share, &inserted);
      if (inserted) {
        jyt_slot_write_payload(slot, jyt_value_clone(*default_value));
        return map;
      }
      /* Move existing payload out of sole-owned map slot before calling updater:
       * updater sees refs==1 on the entry value (enabling in-place Perceus reuse),
       * while `map` remains protected in a frame cleanup slot if updater unwinds. */
      JytValue prev = *slot;
      jyt_slot_clear_nil(slot);
      JytValue *guarded_map = map;
      void *slots[] = {&guarded_map};
      JytFrameCleanup frame;
      jyt_frame_cleanup_push(&frame, slots, "v", 1);
      JytValue updated = jyt_map_update_invoke_unary(updater, prev);
      guarded_map = NULL;
      jyt_frame_cleanup_pop(&frame);
      jyt_rc_assert_acyclic(obj, updated, "jyt_llvm_map_update");
      jyt_slot_write_payload(slot, updated);
      return map;
    }
  }
  JytValue *out = jyt_llvm_map_update_str_value(map, key, default_value, updater);
  jyt_llvm_release_value_ptr(map);
  return out;
}

__attribute__((noinline)) static JytValue *jyt_map_update_probe_take_receiver_slow(
    JytValue *map, const JytStr *key, JytValue **out_slot, JytValue **out_map) {
  if (__builtin_expect(!map || !key, 0)) {
    jyt_runtime_error("Map.update expects a Map or nil");
    *out_slot = NULL;
    *out_map = jyt_llvm_nil_value();
    return NULL;
  }
  if (__builtin_expect(map->kind != JYT_JSON && map->kind != JYT_NIL, 0)) {
    jyt_llvm_release_value_ptr(map);
    jyt_runtime_error("Map.update expects a Map or nil");
    *out_slot = NULL;
    *out_map = jyt_llvm_nil_value();
    return NULL;
  }
  if (__builtin_expect(map->box_refs != 0u, 0)) {
    JytValue cloned = jyt_value_clone(*map);
    jyt_llvm_release_value_ptr(map);
    map = jyt_llvm_box_value(cloned);
  }
  const char *kdata = jyt_str_data(key);
  size_t klen = jyt_str_length(key);
  JytJsonObject *obj = map->kind == JYT_JSON ? map->as.json_value : NULL;
  if (!obj) {
    obj = jyt_json_object_new();
    map->kind = JYT_JSON;
    map->as.json_value = obj;
  } else if (!jyt_rc_write_decision(jyt_rc_object_is_unique(obj))) {
    JytJsonObject *copy = jyt_json_object_clone(obj);
    jyt_json_object_release(obj);
    obj = copy;
    map->as.json_value = obj;
  }
  jyt_alloc_count(JYT_SHARD_JSON_PUTS);
  int inserted = 0;
  int share = jyt_str_can_share_sds_key(key, kdata, klen);
  JytValue *slot = jyt_json_object_probe_or_insert(obj, kdata ? kdata : "", klen, share, &inserted);
  *out_slot = slot;
  *out_map = map;
  if (inserted) return NULL;
  JytValue prev = *slot;
  jyt_slot_clear_nil(slot);
  return jyt_llvm_box_value(prev);
}

JytValue *jyt_map_update_probe_take_receiver(
    JytValue *map, const JytStr *key, JytValue **out_slot, JytValue **out_map) {
#ifdef JYT_RUNTIME_TEST_HOOKS
  if (__builtin_expect(jyt_rc_cow_force_shared, 0)) {
    return jyt_map_update_probe_take_receiver_slow(map, key, out_slot, out_map);
  }
#endif
  if (__builtin_expect(map && key && map->box_refs == 0u && map->kind == JYT_JSON &&
                       !jyt_rc_assert_enabled && !jyt_alloc_stats_enabled, 1)) {
    JytJsonObject *obj = map->as.json_value;
    if (__builtin_expect(obj && obj->index && !obj->keys_borrowed, 1)) {
      int unique = __builtin_expect(atomic_load_explicit(&jyt_concurrent_user_threads, memory_order_relaxed) == 0, 1)
                       ? jyt_rc_count_is_unique((size_t)obj->refs)
                       : jyt_rc_object_is_unique(obj);
      if (__builtin_expect(unique, 1)) {
        const char *kdata = jyt_str_data(key);
        size_t klen = jyt_str_length(key);
        const char *kptr = kdata ? kdata : "";
        JytJsonHashIndex *index = obj->index;
        uint64_t hash = jyt_json_key_hash_str(key, kptr, klen);
        uint64_t tag = JYT_JSON_SLOT_TAG(hash);
        size_t pos = (size_t)hash & index->mask;
        for (;;) {
          uint64_t s = index->slots[pos];
          if (__builtin_expect(s == 0, 0)) break;
          if (__builtin_expect((s & 0xffffffff00000000ULL) == tag, 1)) {
            JytJsonPair *pair = &obj->entries[JYT_JSON_SLOT_ENTRY(s) - 1u];
            if (__builtin_expect(pair->key &&
                                 jyt_json_key_equal_range(pair->key, jyt_json_pair_key_length(obj, pair), kptr, klen),
                                 1)) {
              *out_slot = &pair->value;
              *out_map = map;
              JytValue prev = pair->value;
              jyt_slot_clear_nil(&pair->value);
              return jyt_llvm_box_value(prev);
            }
          }
          pos = (pos + 1u) & index->mask;
        }
      }
    }
  }
  return jyt_map_update_probe_take_receiver_slow(map, key, out_slot, out_map);
}

JytValue *jyt_map_update_probe_value_take_receiver(JytValue *map, JytValue *key, JytValue **out_slot, JytValue **out_map) {
  if (__builtin_expect(key && key->kind == JYT_STRING && map != key, 1)) {
    JytStr ks = jyt_value_to_heystr_borrowed(key);
    return jyt_map_update_probe_take_receiver(map, &ks, out_slot, out_map);
  }
  if (key && key->kind == JYT_BYTES && map != key) {
    const char *bdata = (const char *)jyt_bytes_value_data(key);
    size_t blen = jyt_bytes_value_length(key);
    JytStr borrowed = jyt_str_borrow_bytes(bdata ? bdata : "", blen);
    return jyt_map_update_probe_take_receiver(map, &borrowed, out_slot, out_map);
  }
  if (!key) {
    jyt_llvm_release_value_ptr(map);
    jyt_runtime_error("Map.update expects a key");
    *out_slot = NULL;
    *out_map = jyt_llvm_nil_value();
    return NULL;
  }
  JytValue key_peek = *key;
  char *owned_key = NULL;
  const char *key_bytes = NULL;
  size_t key_length = 0;
  if (!jyt_map_key_bytes(&key_peek, "Map.update", &owned_key, &key_bytes, &key_length)) {
    free(owned_key);
    jyt_llvm_release_value_ptr(map);
    *out_slot = NULL;
    *out_map = jyt_llvm_nil_value();
    return NULL;
  }
  JytStr str_key = jyt_str_from_bytes(key_bytes, key_length);
  free(owned_key);
  JytValue *res = jyt_map_update_probe_take_receiver(map, &str_key, out_slot, out_map);
  jyt_str_release(&str_key);
  return res;
}

__attribute__((noinline)) static int64_t jyt_llvm_i64_less_value_i64_slow(int64_t left, JytValue *right) {
  JytValue lv = jyt_int((long)left);
  return (int64_t)jyt_llvm_value_less_i64(&lv, right);
}

JYT_ALWAYS_INLINE int64_t jyt_llvm_i64_less_value_i64(int64_t left, JytValue *right) {
  if (__builtin_expect(right && right->kind == JYT_INT, 1)) {
    return left < (int64_t)right->as.int_value ? 1 : 0;
  }
  return jyt_llvm_i64_less_value_i64_slow(left, right);
}

__attribute__((noinline)) static int64_t jyt_llvm_i64_greater_value_i64_slow(int64_t left, JytValue *right) {
  JytValue lv = jyt_int((long)left);
  return (int64_t)jyt_llvm_value_greater_i64(&lv, right);
}

JYT_ALWAYS_INLINE int64_t jyt_llvm_i64_greater_value_i64(int64_t left, JytValue *right) {
  if (__builtin_expect(right && right->kind == JYT_INT, 1)) {
    return left > (int64_t)right->as.int_value ? 1 : 0;
  }
  return jyt_llvm_i64_greater_value_i64_slow(left, right);
}

JYT_ALWAYS_INLINE JytValue *jyt_llvm_value_add_i64(JytValue *left, int64_t right) {
  if (__builtin_expect(left && left->kind == JYT_INT, 1)) {
    long lv = left->as.int_value;
    long sum = 0;
    if (__builtin_expect(!__builtin_add_overflow(lv, (long)right, &sum), 1)) {
      return jyt_llvm_box_int(sum);
    }
  }
  JytValue rv = jyt_int((long)right);
  return jyt_llvm_add_value(left, &rv);
}

JYT_ALWAYS_INLINE JytValue *jyt_llvm_value_add_i64_into(JytValue *left, int64_t right, JytValue *tmp) {
  if (__builtin_expect(left && left->kind == JYT_INT && tmp != NULL, 1)) {
    long lv = left->as.int_value;
    long sum = 0;
    if (__builtin_expect(!__builtin_add_overflow(lv, (long)right, &sum), 1)) {
      tmp->kind = JYT_INT;
      tmp->box_refs = JYT_IMMORTAL_REFS32;
      tmp->as.int_value = sum;
      return tmp;
    }
  }
  JytValue rv = jyt_int((long)right);
  return jyt_llvm_add_value(left, &rv);
}

__attribute__((noinline)) static void jyt_map_update_commit_slot_take_slow(JytValue *map, JytValue *slot, JytValue *val_take) {
  if (!slot) {
    jyt_llvm_release_value_ptr(val_take);
    return;
  }
  JytValue updated = jyt_nil();
  if (val_take) {
    if (__builtin_expect(val_take->box_refs == 0u, 1)) {
      updated = *val_take;
      jyt_box_cell_retire(val_take);
    } else {
      updated = jyt_value_clone(*val_take);
      jyt_llvm_release_value_ptr(val_take);
    }
  }
  if (map && map->kind == JYT_JSON && map->as.json_value) {
    jyt_rc_assert_acyclic(map->as.json_value, updated, "jyt_llvm_map_update");
  }
  jyt_slot_write_payload(slot, updated);
}

JYT_ALWAYS_INLINE void jyt_map_update_commit_slot_take(JytValue *map, JytValue *slot, JytValue *val_take) {
  if (__builtin_expect(slot && val_take && val_take->box_refs == 0u && !jyt_rc_assert_enabled, 1)) {
    JytValue updated = *val_take;
    jyt_box_cell_retire(val_take);
    jyt_slot_write_payload(slot, updated);
    return;
  }
  jyt_map_update_commit_slot_take_slow(map, slot, val_take);
}

void jyt_map_update_commit_slot_clone(JytValue *map, JytValue *slot, JytValue *val_borrow) {
  if (!slot) return;
  JytValue cloned = val_borrow ? jyt_value_clone(*val_borrow) : jyt_nil();
  if (map && map->kind == JYT_JSON && map->as.json_value) {
    jyt_rc_assert_acyclic(map->as.json_value, cloned, "jyt_llvm_map_update");
  }
  jyt_slot_write_payload(slot, cloned);
}

JytValue *jyt_llvm_map_update_str_value(JytValue *map, const JytStr *key,
                                        JytValue *default_value, JytValue *updater) {
  if (!map || !key || !default_value) return jyt_llvm_nil_value();
  if (!updater || updater->kind != JYT_CALLABLE || !updater->as.callable_value) {
    jyt_rt_non_callable_error(updater);
    return jyt_llvm_nil_value();
  }
  JytValue receiver = *map;
  if (receiver.kind != JYT_JSON && receiver.kind != JYT_NIL) {
    jyt_runtime_error("Map.update expects a Map or nil");
    return jyt_llvm_nil_value();
  }
  JytValue def_peek = *default_value;
  JytValue *cloned_box = jyt_llvm_box_value(jyt_value_clone(receiver));
  return jyt_llvm_map_update_str_value_take_receiver(cloned_box, key, &def_peek, updater);
}

JytValue *jyt_llvm_map_update_value_take_receiver(JytValue *map, JytValue *key,
                                                  JytValue *default_value, JytValue *updater) {
  if (key && key->kind == JYT_STRING && map != key) {
    JytStr ks = jyt_value_to_heystr_borrowed(key);
    return jyt_llvm_map_update_str_value_take_receiver(map, &ks, default_value, updater);
  }
  if (key && key->kind == JYT_BYTES && map != key) {
    const char *bdata = (const char *)jyt_bytes_value_data(key);
    size_t blen = jyt_bytes_value_length(key);
    JytStr borrowed = jyt_str_borrow_bytes(bdata ? bdata : "", blen);
    return jyt_llvm_map_update_str_value_take_receiver(map, &borrowed, default_value, updater);
  }
  JytValue *out = jyt_llvm_map_update_value(map, key, default_value, updater);
  jyt_llvm_release_value_ptr(map);
  return out;
}

JytValue *jyt_llvm_map_update_value(JytValue *map, JytValue *key,
                                    JytValue *default_value, JytValue *updater) {
  if (!map || !key || !default_value) return jyt_llvm_nil_value();
  if (key->kind == JYT_STRING) {
    JytStr ks = jyt_value_to_heystr_borrowed(key);
    return jyt_llvm_map_update_str_value(map, &ks, default_value, updater);
  }
  if (key->kind == JYT_BYTES) {
    const char *bdata = (const char *)jyt_bytes_value_data(key);
    size_t blen = jyt_bytes_value_length(key);
    JytStr borrowed = jyt_str_borrow_bytes(bdata ? bdata : "", blen);
    return jyt_llvm_map_update_str_value(map, &borrowed, default_value, updater);
  }
  if (!updater || updater->kind != JYT_CALLABLE || !updater->as.callable_value) {
    jyt_rt_non_callable_error(updater);
    return jyt_llvm_nil_value();
  }
  JytValue receiver = *map;
  JytValue key_peek = *key;
  if (receiver.kind != JYT_JSON && receiver.kind != JYT_NIL) {
    jyt_runtime_error("Map.update expects a Map or nil");
    return jyt_llvm_nil_value();
  }
  char *owned_key = NULL;
  const char *key_bytes = NULL;
  size_t key_length = 0;
  if (!jyt_map_key_bytes(&key_peek, "Map.update", &owned_key, &key_bytes, &key_length)) {
    free(owned_key);
    return jyt_llvm_nil_value();
  }
  JytStr str_key = jyt_str_from_bytes(key_bytes, key_length);
  free(owned_key);
  void *slots[] = {&str_key};
  JytFrameCleanup frame;
  jyt_frame_cleanup_push(&frame, slots, "S", 1);
  JytValue *res = jyt_llvm_map_update_str_value(map, &str_key, default_value, updater);
  jyt_str_release(&str_key);
  JytStr empty_s = jyt_str_empty();
  memcpy(&str_key, &empty_s, sizeof(JytStr));
  jyt_frame_cleanup_pop(&frame);
  return res;
}

/* ============================================================================
 * M2.2: Single-probe SwissTable OP_MAP_UPSERT runtime fast paths
 * ============================================================================ */
static inline JytValue *jyt_map_upsert_prepare_unique(JytValue *map, int take_receiver, JytJsonObject **out_obj) {
  if (__builtin_expect(!map || (map->kind != JYT_JSON && map->kind != JYT_NIL), 0)) {
    if (take_receiver && map) jyt_llvm_release_value_ptr(map);
    jyt_runtime_error("put expects an object");
    *out_obj = NULL;
    return jyt_llvm_nil_value();
  }
  if (!take_receiver) {
    JytValue cloned = jyt_value_clone(*map);
    map = jyt_llvm_box_value(cloned);
  } else if (__builtin_expect(map->box_refs != 0u, 0)) {
    JytValue cloned = jyt_value_clone(*map);
    jyt_llvm_release_value_ptr(map);
    map = jyt_llvm_box_value(cloned);
  }
  JytJsonObject *obj = map->kind == JYT_JSON ? map->as.json_value : NULL;
  if (!obj) {
    obj = jyt_json_object_new();
    map->kind = JYT_JSON;
    map->as.json_value = obj;
  } else if (!jyt_rc_write_decision(jyt_rc_object_is_unique(obj))) {
    JytJsonObject *copy = jyt_json_object_clone(obj);
    jyt_json_object_release(obj);
    obj = copy;
    map->as.json_value = obj;
  }
  *out_obj = obj;
  return map;
}

static inline JytValue jyt_map_upsert_add_values_core(JytValue left, JytValue right) {
  if (__builtin_expect(left.kind == JYT_INT && right.kind == JYT_INT, 1)) {
    long sum = 0;
    if (__builtin_expect(!__builtin_add_overflow(left.as.int_value, right.as.int_value, &sum), 1)) {
      JytValue out = {0};
      out.kind = JYT_INT;
      out.as.int_value = sum;
      return out;
    }
  } else if (left.kind == JYT_FLOAT && right.kind == JYT_FLOAT) {
    double sum = jyt_mir_rt_check_f64_finite(left.as.float_value + right.as.float_value);
    JytValue out = {0};
    out.kind = JYT_FLOAT;
    out.as.float_value = sum;
    return out;
  }
  JytValue *lb = jyt_llvm_box_value(jyt_value_clone(left));
  JytValue *rb = jyt_llvm_box_value(jyt_value_clone(right));
  void *add_slots[] = {&lb, &rb};
  JytFrameCleanup add_frame;
  jyt_frame_cleanup_push(&add_frame, add_slots, "vv", 2);
  JytValue *sum_b = jyt_llvm_add_value(lb, rb);
  jyt_frame_cleanup_pop(&add_frame);
  jyt_llvm_release_value_ptr(lb);
  jyt_llvm_release_value_ptr(rb);
  return jyt_runtime_take_boxed_value(sum_b, jyt_nil());
}

static JytValue *jyt_map_upsert_add_str_val_impl(
    JytValue *map, const JytStr *key, JytValue *init_val, JytValue *delta_val,
    int64_t add_on_insert, int take_receiver) {
  if (__builtin_expect(!key, 0)) {
    if (take_receiver && map) jyt_llvm_release_value_ptr(map);
    jyt_runtime_error("put expects a key");
    return jyt_llvm_nil_value();
  }
  JytJsonObject *obj = NULL;
  map = jyt_map_upsert_prepare_unique(map, take_receiver, &obj);
  if (!obj) return map;
  jyt_alloc_count(JYT_SHARD_JSON_PUTS);
  const char *kdata = jyt_str_data(key);
  size_t klen = jyt_str_length(key);
  int inserted = 0;
  int share = jyt_str_can_share_sds_key(key, kdata, klen);
  JytValue *slot = jyt_json_object_probe_or_insert(obj, kdata ? kdata : "", klen, share, &inserted);
  JytValue dv = delta_val ? *delta_val : jyt_nil();
  if (__builtin_expect(!inserted, 1)) {
    if (__builtin_expect(slot->kind == JYT_INT && dv.kind == JYT_INT, 1)) {
      long sum = 0;
      if (__builtin_expect(!__builtin_add_overflow(slot->as.int_value, dv.as.int_value, &sum), 1)) {
        slot->as.int_value = sum;
        return map;
      }
    } else if (__builtin_expect(slot->kind == JYT_FLOAT && dv.kind == JYT_FLOAT, 1)) {
      void *f_slots[] = {&map};
      JytFrameCleanup f_frame;
      jyt_frame_cleanup_push(&f_frame, f_slots, "v", 1);
      slot->as.float_value = jyt_mir_rt_check_f64_finite(slot->as.float_value + dv.as.float_value);
      jyt_frame_cleanup_pop(&f_frame);
      return map;
    }
    JytValue prev = *slot;
    jyt_slot_clear_nil(slot);
    void *u_slots[] = {&map, &prev};
    JytFrameCleanup u_frame;
    jyt_frame_cleanup_push(&u_frame, u_slots, "vV", 2);
    JytValue next = jyt_map_upsert_add_values_core(prev, dv);
    jyt_frame_cleanup_pop(&u_frame);
    jyt_value_release(prev);
    jyt_rc_assert_acyclic(obj, next, "jyt_map_upsert_add");
    jyt_slot_write_payload(slot, next);
    return map;
  }
  JytValue iv = init_val ? *init_val : jyt_nil();
  JytValue first;
  if (add_on_insert) {
    void *i_slots[] = {&map};
    JytFrameCleanup i_frame;
    jyt_frame_cleanup_push(&i_frame, i_slots, "v", 1);
    first = jyt_map_upsert_add_values_core(iv, dv);
    jyt_frame_cleanup_pop(&i_frame);
  } else {
    first = jyt_value_clone(iv);
  }
  jyt_rc_assert_acyclic(obj, first, "jyt_map_upsert_add");
  jyt_slot_write_payload(slot, first);
  return map;
}

static JytValue *jyt_map_upsert_add_val_impl(
    JytValue *map, JytValue *key, JytValue *init_val, JytValue *delta_val,
    int64_t add_on_insert, int take_receiver) {
  if (__builtin_expect(key && key->kind == JYT_STRING && map != key, 1)) {
    JytStr ks = jyt_value_to_heystr_borrowed(key);
    return jyt_map_upsert_add_str_val_impl(map, &ks, init_val, delta_val, add_on_insert, take_receiver);
  }
  if (!key) {
    if (take_receiver && map) jyt_llvm_release_value_ptr(map);
    jyt_runtime_error("put expects a key");
    return jyt_llvm_nil_value();
  }
  JytValue key_peek = *key;
  char *owned_key = NULL;
  const char *key_bytes = NULL;
  size_t key_length = 0;
  JytValue *owned_map = take_receiver ? map : NULL;
  void *k_slots[] = {&owned_map, &owned_key};
  JytFrameCleanup k_frame;
  jyt_frame_cleanup_push(&k_frame, k_slots, "vf", 2);
  int key_ok = jyt_map_key_bytes(&key_peek, "put", &owned_key, &key_bytes, &key_length);
  jyt_frame_cleanup_pop(&k_frame);
  if (!key_ok) {
    free(owned_key);
    if (take_receiver && map) jyt_llvm_release_value_ptr(map);
    return jyt_llvm_nil_value();
  }
  JytStr str_key = jyt_str_from_bytes(key_bytes, key_length);
  free(owned_key);
  void *s_slots[] = {&str_key};
  JytFrameCleanup s_frame;
  jyt_frame_cleanup_push(&s_frame, s_slots, "S", 1);
  JytValue *res = jyt_map_upsert_add_str_val_impl(map, &str_key, init_val, delta_val, add_on_insert, take_receiver);
  jyt_frame_cleanup_pop(&s_frame);
  jyt_str_release(&str_key);
  return res;
}

JytValue *jyt_map_upsert_add_str_val_take_receiver(JytValue *map, const JytStr *key, JytValue *init_val, JytValue *delta_val, int64_t add_on_insert) {
  return jyt_map_upsert_add_str_val_impl(map, key, init_val, delta_val, add_on_insert, 1);
}
JytValue *jyt_map_upsert_add_str_val(JytValue *map, const JytStr *key, JytValue *init_val, JytValue *delta_val, int64_t add_on_insert) {
  return jyt_map_upsert_add_str_val_impl(map, key, init_val, delta_val, add_on_insert, 0);
}
JytValue *jyt_map_upsert_add_val_take_receiver(JytValue *map, JytValue *key, JytValue *init_val, JytValue *delta_val, int64_t add_on_insert) {
  return jyt_map_upsert_add_val_impl(map, key, init_val, delta_val, add_on_insert, 1);
}
JytValue *jyt_map_upsert_add_val(JytValue *map, JytValue *key, JytValue *init_val, JytValue *delta_val, int64_t add_on_insert) {
  return jyt_map_upsert_add_val_impl(map, key, init_val, delta_val, add_on_insert, 0);
}

static JytValue *jyt_map_upsert_add_i64_str_impl(
    JytValue *map, const JytStr *key, int64_t init_val, int64_t delta_val,
    int64_t add_on_insert, int take_receiver) {
  JytValue iv = {0}; iv.kind = JYT_INT; iv.as.int_value = (long)init_val;
  JytValue dv = {0}; dv.kind = JYT_INT; dv.as.int_value = (long)delta_val;
  return jyt_map_upsert_add_str_val_impl(map, key, &iv, &dv, add_on_insert, take_receiver);
}

static JytValue *jyt_map_upsert_add_f64_str_impl(
    JytValue *map, const JytStr *key, double init_val, double delta_val,
    int64_t add_on_insert, int take_receiver) {
  JytValue iv = {0}; iv.kind = JYT_FLOAT; iv.as.float_value = init_val;
  JytValue dv = {0}; dv.kind = JYT_FLOAT; dv.as.float_value = delta_val;
  return jyt_map_upsert_add_str_val_impl(map, key, &iv, &dv, add_on_insert, take_receiver);
}

JytValue *jyt_map_upsert_add_i64_str_take_receiver(JytValue *map, const JytStr *key, int64_t init_val, int64_t delta_val, int64_t add_on_insert) {
  return jyt_map_upsert_add_i64_str_impl(map, key, init_val, delta_val, add_on_insert, 1);
}
JytValue *jyt_map_upsert_add_i64_str(JytValue *map, const JytStr *key, int64_t init_val, int64_t delta_val, int64_t add_on_insert) {
  return jyt_map_upsert_add_i64_str_impl(map, key, init_val, delta_val, add_on_insert, 0);
}
JytValue *jyt_map_upsert_add_i64_val_take_receiver(JytValue *map, JytValue *key, int64_t init_val, int64_t delta_val, int64_t add_on_insert) {
  JytValue iv = {0}; iv.kind = JYT_INT; iv.as.int_value = (long)init_val;
  JytValue dv = {0}; dv.kind = JYT_INT; dv.as.int_value = (long)delta_val;
  return jyt_map_upsert_add_val_impl(map, key, &iv, &dv, add_on_insert, 1);
}
JytValue *jyt_map_upsert_add_i64_val(JytValue *map, JytValue *key, int64_t init_val, int64_t delta_val, int64_t add_on_insert) {
  JytValue iv = {0}; iv.kind = JYT_INT; iv.as.int_value = (long)init_val;
  JytValue dv = {0}; dv.kind = JYT_INT; dv.as.int_value = (long)delta_val;
  return jyt_map_upsert_add_val_impl(map, key, &iv, &dv, add_on_insert, 0);
}
JytValue *jyt_map_upsert_add_f64_str_take_receiver(JytValue *map, const JytStr *key, double init_val, double delta_val, int64_t add_on_insert) {
  return jyt_map_upsert_add_f64_str_impl(map, key, init_val, delta_val, add_on_insert, 1);
}
JytValue *jyt_map_upsert_add_f64_str(JytValue *map, const JytStr *key, double init_val, double delta_val, int64_t add_on_insert) {
  return jyt_map_upsert_add_f64_str_impl(map, key, init_val, delta_val, add_on_insert, 0);
}
JytValue *jyt_map_upsert_add_f64_val_take_receiver(JytValue *map, JytValue *key, double init_val, double delta_val, int64_t add_on_insert) {
  JytValue iv = {0}; iv.kind = JYT_FLOAT; iv.as.float_value = init_val;
  JytValue dv = {0}; dv.kind = JYT_FLOAT; dv.as.float_value = delta_val;
  return jyt_map_upsert_add_val_impl(map, key, &iv, &dv, add_on_insert, 1);
}
JytValue *jyt_map_upsert_add_f64_val(JytValue *map, JytValue *key, double init_val, double delta_val, int64_t add_on_insert) {
  JytValue iv = {0}; iv.kind = JYT_FLOAT; iv.as.float_value = init_val;
  JytValue dv = {0}; dv.kind = JYT_FLOAT; dv.as.float_value = delta_val;
  return jyt_map_upsert_add_val_impl(map, key, &iv, &dv, add_on_insert, 0);
}


JytValue *jyt_llvm_shape_value(JytValue *arg0) {
  JytValue v0 = arg0 ? jyt_value_clone(*arg0) : jyt_nil();
  return jyt_llvm_box_value(jyt_shape_value(v0));
}

JytValue *jyt_llvm_shape_id_value(JytValue *arg0) {
  JytValue v0 = arg0 ? jyt_value_clone(*arg0) : jyt_nil();
  return jyt_llvm_box_value(jyt_shape_id_value(v0));
}

/* ============================================================================
 * Container Core Constructors, Result, Isolation, Allocations & Ops Registration
 * ============================================================================ */

static const char *const jyt_result_keys[5] = {"kind", "ok", "value", "error", "code"};

JYT_RT_INTERNAL JytValue jyt_result_make(int ok, JytValue value, JytValue error, JytValue code) {
  JytJsonObject *out = jyt_json_shaped_new_uninit(jyt_result_keys, 5);
  JytValue *values = jyt_json_shaped_values(out);
  values[0] = jyt_string_from_backing(JYT_PERMANENT_RESULT, 0, JYT_PERMANENT_RESULT->length, 0);
  values[1] = jyt_bool(ok);
  values[2] = jyt_value_for_storage(value);
  values[3] = jyt_value_for_storage(error);
  values[4] = jyt_value_for_storage(code);
  return jyt_json_value_take(out);
}

JYT_RT_INTERNAL JytValue jyt_result_ok_take(JytValue value) {
  return jyt_result_make(1, value, jyt_string_from_str_owned(jyt_str_empty()), jyt_string_from_backing(JYT_PERMANENT_OK, 0, JYT_PERMANENT_OK->length, 0));
}

JYT_RT_INTERNAL JytValue jyt_result_error_with_value_take(const char *code, const char *message, JytValue value) {
  return jyt_result_make(0, value, jyt_string(message ? message : ""), jyt_string(code ? code : "error"));
}

JYT_RT_INTERNAL JytValue jyt_result_error_cstr(const char *code, const char *message) {
  return jyt_result_error_with_value_take(code, message, jyt_nil());
}

JYT_RT_INTERNAL JytJsonObject *jyt_json_object_new(void) {
  jyt_rt_containers_ensure_ops();
  JytJsonObject *object = (JytJsonObject *)jyt_region_carve_object(sizeof(JytJsonObject));
  unsigned char in_region = object ? JYT_JSON_OBJ_REGION_HEADER : 0u;
  if (!object) {
    object = (JytJsonObject *)jyt_small_take(sizeof(JytJsonObject));
    jyt_alloc_note_xmalloc(sizeof(JytJsonObject));
  }
  object->refs = 1;
  object->entries = NULL;
  object->count = 0;
  object->capacity = 0;
  object->shape_id = jyt_empty_object_shape_id();
  object->index = NULL;
  object->keys_borrowed = 0;
  object->in_region = in_region;
  return object;
}

JYT_RT_INTERNAL void jyt_json_object_promote_borrowed_keys(JytJsonObject *object) {
  if (!object || !object->keys_borrowed) return;
  for (size_t i = 0; i < object->count; i++) object->entries[i].key = jyt_json_key_copy_range(object->entries[i].key, strlen(object->entries[i].key));
  object->keys_borrowed = 0;
}

_Static_assert(sizeof(JytJsonObject) % 16 != 0, "inline entries are told apart by address; see jyt_json_object_entries_inline");
JYT_RT_INTERNAL int jyt_json_object_entries_inline(const JytJsonObject *object) {
  return object->entries == (const JytJsonPair *)(const void *)(object + 1);
}

JYT_RT_INTERNAL void jyt_json_object_unshape(JytJsonObject *object) {
  if (!object) return;
  if (jyt_json_object_is_flat(object)) {
    uint32_t count = object->count;
    unsigned char in_region = (object->capacity & JYT_JSON_SHAPED_REGION_FLAG) ? JYT_JSON_OBJ_REGION_HEADER : 0u;
    const JytFlatRecordDesc *desc = jyt_json_flat_desc(object);
    size_t bytes = ((size_t)count + 1u) * sizeof(JytJsonPair);
    JytJsonPair *entries = in_region ? (JytJsonPair *)jyt_region_carve_aux_for(object, bytes) : NULL;
    if (entries) in_region |= JYT_JSON_OBJ_REGION_ENTRIES;
    else entries = (JytJsonPair *)jyt_xmalloc(bytes);
    for (uint32_t i = 0; i < count; i++) {
      entries[i].key = (char *)desc->keys[i];
      JytValue tmp;
      JytValue *sv = jyt_json_flat_slot_value_into(object, i, &tmp);
      entries[i].value = *sv;
      entries[i].value.box_refs = 0;
    }
    object->entries = entries;
    object->capacity = count + 1u;
    object->index = NULL;
    object->keys_borrowed = 1;
    object->in_region = in_region;
    return;
  }
  if (!jyt_json_object_is_shaped(object)) return;
  uint32_t count = object->count;
  unsigned char in_region = (object->capacity & JYT_JSON_SHAPED_REGION_FLAG) ? JYT_JSON_OBJ_REGION_HEADER : 0u;
  const char *const *keys = jyt_json_shaped_keys(object);
  JytValue *values = jyt_json_shaped_values(object);
  size_t bytes = ((size_t)count + 1u) * sizeof(JytJsonPair);
  JytJsonPair *entries = in_region ? (JytJsonPair *)jyt_region_carve_aux_for(object, bytes) : NULL;
  if (entries) in_region |= JYT_JSON_OBJ_REGION_ENTRIES;
  else entries = (JytJsonPair *)jyt_xmalloc(bytes);
  for (uint32_t i = 0; i < count; i++) {
    entries[i].key = (char *)keys[i];
    entries[i].value = values[i];
  }
  object->entries = entries;
  object->capacity = count + 1u;
  object->index = NULL;
  object->keys_borrowed = 1;
  object->in_region = in_region;
}

JYT_RT_INTERNAL JytJsonPair *jyt_json_object_grow_entries(JytJsonObject *object, size_t capacity) {
  size_t bytes = capacity * sizeof(JytJsonPair);
  if (object->in_region & JYT_JSON_OBJ_REGION_HEADER) {
    JytJsonPair *carved = (JytJsonPair *)jyt_region_carve_aux_for(object, bytes);
    if (carved) {
      if (object->count && object->entries) memcpy(carved, object->entries, object->count * sizeof(JytJsonPair));
      if (object->entries && !jyt_json_object_entries_inline(object) && !(object->in_region & JYT_JSON_OBJ_REGION_ENTRIES)) {
        free(object->entries);
      }
      object->in_region |= JYT_JSON_OBJ_REGION_ENTRIES;
      return carved;
    }
  }
  if (!jyt_json_object_entries_inline(object) && !(object->in_region & JYT_JSON_OBJ_REGION_ENTRIES)) {
    return (JytJsonPair *)jyt_xrealloc(object->entries, bytes);
  }
  JytJsonPair *grown = (JytJsonPair *)jyt_xmalloc(bytes);
  if (object->count && object->entries) memcpy(grown, object->entries, object->count * sizeof(JytJsonPair));
  object->in_region &= (unsigned char)~JYT_JSON_OBJ_REGION_ENTRIES;
  return grown;
}

#define JYT_JSON_OBJECT_MIN_CAPACITY 4

JYT_RT_INTERNAL void jyt_json_object_reserve(JytJsonObject *object, size_t needed) {
  JYT_RC_ASSERT_LIVE("json_object", "jyt_json_object_reserve", object);
  jyt_json_object_unshape(object);
  if (object->capacity >= needed) return;
  size_t next = object->capacity ? object->capacity : JYT_JSON_OBJECT_MIN_CAPACITY;
  while (next < needed) next *= 2;
  if (next > JYT_JSON_OBJECT_MAX_CAPACITY) next = JYT_JSON_OBJECT_MAX_CAPACITY;
  if (needed > JYT_JSON_OBJECT_MAX_CAPACITY) { fprintf(stderr, "hey: a record cannot hold more than %zu keys\n", JYT_JSON_OBJECT_MAX_CAPACITY); abort(); }
  JytJsonPair *grown = jyt_json_object_grow_entries(object, next);
  object->entries = grown;
  object->capacity = next;
}

/* L-ACT-36 Gap B: Zero-Copy Atomic-RC Freeze-on-Share.
 * Checks whether a value graph can be safely frozen in place for cross-actor sharing.
 * Containers holding capturing callables (thread-affine first_reader_tid) or actor-governed
 * IO handles fall back to jyt_value_copy_isolated so those invariants remain strictly enforced. */
static int jyt_value_can_freeze_shared(JytValue value) {
  switch (value.kind) {
  case JYT_INT:
  case JYT_FLOAT:
  case JYT_BOOL:
  case JYT_NIL:
  case JYT_ACTOR:
  case JYT_STRING:
  case JYT_BYTES:
  case JYT_BIGINT:
  case JYT_SECRET:
  case JYT_TENSOR:
  case JYT_NATIVE_HANDLE:
  case JYT_STOP:
    return 1;
  case JYT_IO_HANDLE:
    return !(value.as.io_handle_value && jyt_io_kind_is_actor_governed(value.as.io_handle_value->io_kind));
  case JYT_CALLABLE:
  case JYT_ACTOR_DEFINITION: {
    JytCallable *c = value.as.callable_value;
    if (!c) return 1;
    JytValue env = c->environment;
    return env.kind == JYT_NIL || (env.kind == JYT_ARRAY && env.as.array_value && env.as.array_value->count == 0);
  }
  case JYT_ARRAY: {
    JytJsonArray *arr = value.as.array_value;
    if (!arr) return 1;
    size_t refs = __atomic_load_n(&arr->refs, __ATOMIC_ACQUIRE);
    if (refs >= JYT_IMMORTAL_REFS_SZ || (refs & JYT_RC_SHARED_ATOMIC_BIT_SZ)) return 1;
    JytArrayRepr frz_repr = jyt_json_array_repr(arr);
    if (frz_repr == JYT_ARRAY_REPR_BOXED && arr->storage.items) {
      for (size_t i = 0; i < arr->count; i++) {
        if (!jyt_value_can_freeze_shared(arr->storage.items[i])) return 0;
      }
    } else if (frz_repr == JYT_ARRAY_REPR_RECORD && arr->storage.rec_buf && arr->storage.rec_buf->has_managed) {
      const JytRecordArrayBuf *buf = arr->storage.rec_buf;
      unsigned char *base = jyt_record_array_data(buf);
      if (buf->desc) {
        const JytFlatRecordDesc *desc = buf->desc;
        for (size_t i = 0; i < arr->count; i++) {
          unsigned char *row = base + i * (size_t)buf->elem_bytes;
          for (uint32_t k = 0; k < buf->field_count; k++) {
            if (desc->slot_kinds[k] == JYT_FLAT_SLOT_VALUE) {
              JytValue *sv = (JytValue *)(void *)(row + desc->offsets[k] - JYT_JSON_SHAPED_VALUES_OFFSET);
              if (!jyt_value_can_freeze_shared(*sv)) return 0;
            }
          }
        }
      } else {
        JytValue *vals = (JytValue *)(void *)base;
        size_t total = arr->count * (size_t)buf->field_count;
        for (size_t i = 0; i < total; i++) {
          if (!jyt_value_can_freeze_shared(vals[i])) return 0;
        }
      }
    }
    return 1;
  }
  case JYT_JSON: {
    JytJsonObject *obj = value.as.json_value;
    if (!obj) return 1;
    uint32_t refs = __atomic_load_n(&obj->refs, __ATOMIC_ACQUIRE);
    if (refs >= JYT_IMMORTAL_REFS32 || (refs & JYT_RC_SHARED_ATOMIC_BIT32)) return 1;
    if (jyt_json_object_is_flat(obj)) {
      const JytFlatRecordDesc *desc = jyt_json_flat_desc(obj);
      if ((desc->flags & 1u) != 0u) {
        for (uint32_t i = 0; i < obj->count; i++) {
          if (desc->slot_kinds[i] == JYT_FLAT_SLOT_VALUE) {
            JytValue *sv = (JytValue *)(void *)((unsigned char *)obj + desc->offsets[i]);
            if (!jyt_value_can_freeze_shared(*sv)) return 0;
          }
        }
      }
    } else if (jyt_json_object_is_shaped(obj)) {
      JytValue *vals = jyt_json_shaped_values(obj);
      for (uint32_t i = 0; i < obj->count; i++) {
        if (!jyt_value_can_freeze_shared(vals[i])) return 0;
      }
    } else {
      for (uint32_t i = 0; i < obj->count; i++) {
        if (!jyt_value_can_freeze_shared(obj->entries[i].value)) return 0;
      }
    }
    return 1;
  }
  default:
    return 0;
  }
}

/* Freeze/evacuate a child slot of a container being frozen for cross-actor sharing.
 * Caller has suspended JytRegion allocations (jyt_region_suspend_begin). Consumes `child`. */
static JytValue jyt_value_freeze_shared_value(JytValue child, int regions_open) {
  if (child.kind == JYT_STRING) {
    if (jyt_value_str_is_owned_sds(&child)) {
      JytStringBacking *backing = jyt_sds_header(jyt_string_value_data(&child));
      if (regions_open && jyt_string_backing_in_region(backing)) {
        JytValue promoted = jyt_string_from_range(jyt_string_value_data(&child), jyt_string_value_length(&child));
        jyt_value_release(child);
        if (jyt_value_str_is_owned_sds(&promoted)) {
          jyt_string_backing_mark_shared(jyt_sds_header(jyt_string_value_data(&promoted)));
        }
        return jyt_value_for_storage(promoted);
      }
      jyt_string_backing_mark_shared(backing);
    }
    return jyt_value_for_storage(child);
  }
  if (child.kind == JYT_ARRAY && child.as.array_value) {
    JytJsonArray *arr = child.as.array_value;
    size_t refs = __atomic_load_n(&arr->refs, __ATOMIC_ACQUIRE);
    if (refs >= JYT_IMMORTAL_REFS_SZ || (refs & JYT_RC_SHARED_ATOMIC_BIT_SZ)) {
      return jyt_value_for_storage(child);
    }
    if (jyt_json_array_in_region(arr) || jyt_json_array_storage_in_region(arr)) {
      JytValue promoted = jyt_value_copy_isolated(child);
      jyt_value_release(child);
      return jyt_value_freeze_shared_value(promoted, regions_open);
    }
    JytArrayRepr fsv_repr = jyt_json_array_repr(arr);
    if (fsv_repr == JYT_ARRAY_REPR_BOXED && arr->storage.items) {
      for (size_t i = 0; i < arr->count; i++) {
        arr->storage.items[i] = jyt_value_freeze_shared_value(arr->storage.items[i], regions_open);
      }
    } else if (fsv_repr == JYT_ARRAY_REPR_RECORD && arr->storage.rec_buf && arr->storage.rec_buf->has_managed) {
      const JytRecordArrayBuf *buf = arr->storage.rec_buf;
      unsigned char *base = jyt_record_array_data(buf);
      if (buf->desc) {
        const JytFlatRecordDesc *desc = buf->desc;
        for (size_t i = 0; i < arr->count; i++) {
          unsigned char *row = base + i * (size_t)buf->elem_bytes;
          for (uint32_t k = 0; k < buf->field_count; k++) {
            if (desc->slot_kinds[k] == JYT_FLAT_SLOT_VALUE) {
              JytValue *sv = (JytValue *)(void *)(row + desc->offsets[k] - JYT_JSON_SHAPED_VALUES_OFFSET);
              *sv = jyt_value_freeze_shared_value(*sv, regions_open);
            }
          }
        }
      } else {
        JytValue *vals = (JytValue *)(void *)base;
        size_t total = arr->count * (size_t)buf->field_count;
        for (size_t i = 0; i < total; i++) {
          vals[i] = jyt_value_freeze_shared_value(vals[i], regions_open);
        }
      }
    }
    __atomic_fetch_or(&arr->refs, JYT_RC_SHARED_ATOMIC_BIT_SZ, __ATOMIC_RELEASE);
    return jyt_value_for_storage(child);
  }
  if (child.kind == JYT_JSON && child.as.json_value) {
    JytJsonObject *obj = child.as.json_value;
    uint32_t refs = __atomic_load_n(&obj->refs, __ATOMIC_ACQUIRE);
    if (refs >= JYT_IMMORTAL_REFS32 || (refs & JYT_RC_SHARED_ATOMIC_BIT32)) {
      return jyt_value_for_storage(child);
    }
    int shaped = jyt_json_object_is_shaped(obj);
    int flat = jyt_json_object_is_flat(obj);
    int in_reg = (shaped || flat) ? ((obj->capacity & JYT_JSON_SHAPED_REGION_FLAG) != 0)
                                  : (obj->in_region != 0);
    if (in_reg) {
      JytValue promoted = jyt_value_copy_isolated(child);
      jyt_value_release(child);
      return jyt_value_freeze_shared_value(promoted, regions_open);
    }
    if (flat) {
      const JytFlatRecordDesc *desc = jyt_json_flat_desc(obj);
      if (!obj->shape_id) {
        obj->shape_id = jyt_shaped_keys_shape_id(desc->keys, obj->count);
      }
      if ((desc->flags & 1u) != 0u) {
        for (uint32_t i = 0; i < obj->count; i++) {
          if (desc->slot_kinds[i] == JYT_FLAT_SLOT_VALUE) {
            JytValue *sv = (JytValue *)(void *)((unsigned char *)obj + desc->offsets[i]);
            *sv = jyt_value_freeze_shared_value(*sv, regions_open);
          }
        }
      }
    } else if (shaped) {
      if (!obj->shape_id) {
        obj->shape_id = jyt_shaped_keys_shape_id(jyt_json_shaped_keys(obj), obj->count);
      }
      JytValue *vals = jyt_json_shaped_values(obj);
      for (uint32_t i = 0; i < obj->count; i++) {
        vals[i] = jyt_value_freeze_shared_value(vals[i], regions_open);
      }
    } else {
      for (uint32_t i = 0; i < obj->count; i++) {
        if (!obj->keys_borrowed && obj->entries[i].key) {
          if (regions_open && jyt_string_backing_in_region(jyt_sds_header(obj->entries[i].key))) {
            char *old_key = obj->entries[i].key;
            obj->entries[i].key = jyt_sds_new(old_key, jyt_sds_length(old_key));
            jyt_sds_release(old_key);
          }
          jyt_string_backing_mark_shared(jyt_sds_header(obj->entries[i].key));
        }
        obj->entries[i].value = jyt_value_freeze_shared_value(obj->entries[i].value, regions_open);
      }
      /* Soundness Invariant #3: pre-seal ALL read-side lazy caches before publish. */
      if (!obj->shape_id) jyt_json_object_refresh_shape(obj);
      if (!obj->index && obj->count >= JYT_JSON_INDEX_THRESHOLD) jyt_json_index_build(obj);
    }
    __atomic_fetch_or(&obj->refs, JYT_RC_SHARED_ATOMIC_BIT32, __ATOMIC_RELEASE);
    return jyt_value_for_storage(child);
  }
  return jyt_value_for_storage(child);
}

static inline JytValue jyt_value_isolate_owned_child(JytValue child) {
  if (child.kind == JYT_IO_HANDLE) {
    if (child.as.io_handle_value) {
      atomic_store_explicit(&child.as.io_handle_value->shared_cross_thread, 1, memory_order_release);
      if (jyt_io_kind_is_actor_governed(child.as.io_handle_value->io_kind)) {
        jyt_alloc_stats_add(&jyt_alloc_stats.io_governed_clones, 1);
      }
    }
    return jyt_value_for_storage(child);
  }
  return jyt_value_isolate_owned(child);
}

/* Fixed-point magnitudes for parse_fixed accumulate unsigned and are checked
 * against the signed 64-bit range of their sign, so the negative end keeps its one extra value. */
#define JYT_FIXED_MAGNITUDE_LIMIT ((unsigned long)LONG_MAX + 1UL)

JYT_RT_INTERNAL int jyt_fixed_digit_push(unsigned long *value, unsigned long digit) {
  if (*value > (JYT_FIXED_MAGNITUDE_LIMIT - digit) / 10) return 0;
  *value = *value * 10 + digit;
  return 1;
}

/* *out = sign * (whole * factor + fraction) when that fits in 64 bits; FRACTION is below FACTOR. */
JYT_RT_INTERNAL int jyt_fixed_compose(unsigned long whole, unsigned long factor, unsigned long fraction, int negative, long *out) {
  unsigned long limit = negative ? JYT_FIXED_MAGNITUDE_LIMIT : (unsigned long)LONG_MAX;
  if (whole > (limit - fraction) / factor) return 0;
  unsigned long magnitude = whole * factor + fraction;
  *out = !negative ? (long)magnitude : magnitude == JYT_FIXED_MAGNITUDE_LIMIT ? LONG_MIN : -(long)magnitude;
  return 1;
}

JYT_RT_INTERNAL long jyt_object_field_int(JytValue object, const char *key, long fallback) {
  JytValue field = jyt_json_get_key_borrowed(&object, key);
  long out = fallback;
  if (field.kind == JYT_INT) out = field.as.int_value;
  jyt_value_release(field);
  return out;
}

JYT_RT_INTERNAL JytValue jyt_value_isolate_owned(JytValue value) {
  /* Immediate scalars and actor handles carry no mutable heap backing and need zero isolation work. */
  if (__builtin_expect(value.kind == JYT_INT || value.kind == JYT_FLOAT ||
                       value.kind == JYT_BOOL || value.kind == JYT_NIL ||
                       value.kind == JYT_ACTOR, 1)) {
    return value;
  }
  if (value.kind == JYT_IO_HANDLE) {
    return jyt_rt_io_handle_cross_actor_fn ? jyt_rt_io_handle_cross_actor_fn(value) : value;
  }
  if (value.kind == JYT_STRING) {
    if (jyt_value_str_is_owned_sds(&value)) {
      JytStringBacking *backing = jyt_sds_header(jyt_string_value_data(&value));
      if (__builtin_expect(__atomic_load_n(&jyt_regions_ever_opened, __ATOMIC_RELAXED), 0) &&
          jyt_string_backing_in_region(backing)) {
        JytValue isolated = jyt_value_copy_isolated(value);
        jyt_value_release(value);
        return isolated;
      }
      jyt_string_backing_mark_shared(backing);
    }
    return jyt_value_for_storage(value);
  }
  if (value.kind == JYT_ARRAY && value.as.array_value) {
    JytJsonArray *array = value.as.array_value;
    size_t refs = __atomic_load_n(&array->refs, __ATOMIC_ACQUIRE);
    /* Fast path 0: already frozen shared-atomic or immortal -> O(1) zero-copy handoff. */
    if (refs >= JYT_IMMORTAL_REFS_SZ || (refs & JYT_RC_SHARED_ATOMIC_BIT_SZ)) {
      return jyt_value_for_storage(value);
    }
    int in_reg = jyt_json_array_in_region(array) || jyt_json_array_storage_in_region(array);
    int can_move = jyt_rc_count_is_unique(refs) && !in_reg;
    int can_freeze = !can_move && !in_reg;
#ifdef JYT_RUNTIME_TEST_HOOKS
    if (jyt_violate_cow_uniqueness_enabled) { can_move = 0; can_freeze = 0; }
#endif
    if (can_move) {
      JytArrayRepr repr = jyt_json_array_repr(array);
      if (repr == JYT_ARRAY_REPR_BOXED && array->storage.items) {
        for (size_t i = 0; i < array->count; i++) {
          array->storage.items[i] = jyt_value_isolate_owned_child(array->storage.items[i]);
        }
      } else if (repr == JYT_ARRAY_REPR_RECORD && array->storage.rec_buf && array->storage.rec_buf->has_managed) {
        const JytRecordArrayBuf *buf = array->storage.rec_buf;
        unsigned char *base = jyt_record_array_data(buf);
        if (buf->desc) {
          const JytFlatRecordDesc *desc = buf->desc;
          for (size_t i = 0; i < array->count; i++) {
            unsigned char *row = base + i * (size_t)buf->elem_bytes;
            for (uint32_t k = 0; k < buf->field_count; k++) {
              if (desc->slot_kinds[k] == JYT_FLAT_SLOT_VALUE) {
                JytValue *sv = (JytValue *)(void *)(row + desc->offsets[k] - JYT_JSON_SHAPED_VALUES_OFFSET);
                *sv = jyt_value_isolate_owned_child(*sv);
              }
            }
          }
        } else {
          JytValue *vals = (JytValue *)(void *)base;
          size_t total = array->count * (size_t)buf->field_count;
          for (size_t i = 0; i < total; i++) {
            vals[i] = jyt_value_isolate_owned_child(vals[i]);
          }
        }
      }
      return jyt_value_for_storage(value);
    }
    if (can_freeze && jyt_value_can_freeze_shared(value)) {
      int regions_open = __atomic_load_n(&jyt_regions_ever_opened, __ATOMIC_RELAXED);
      JytRegionSuspend susp = jyt_region_suspend_begin();
      JytValue frozen = jyt_value_freeze_shared_value(value, regions_open);
      jyt_region_suspend_end(susp);
      return frozen;
    }
  }
  if (value.kind == JYT_JSON && value.as.json_value) {
    JytJsonObject *object = value.as.json_value;
    uint32_t refs = __atomic_load_n(&object->refs, __ATOMIC_ACQUIRE);
    /* Fast path 0: already frozen shared-atomic or immortal -> O(1) zero-copy handoff. */
    if (refs >= JYT_IMMORTAL_REFS32 || (refs & JYT_RC_SHARED_ATOMIC_BIT32)) {
      return jyt_value_for_storage(value);
    }
    int shaped = jyt_json_object_is_shaped(object);
    int flat = jyt_json_object_is_flat(object);
    int in_reg = (shaped || flat) ? ((object->capacity & JYT_JSON_SHAPED_REGION_FLAG) != 0)
                                  : (object->in_region != 0);
    int can_move = jyt_rc_count_is_unique((size_t)refs) && !in_reg;
    int can_freeze = !can_move && !in_reg;
#ifdef JYT_RUNTIME_TEST_HOOKS
    if (jyt_violate_cow_uniqueness_enabled) { can_move = 0; can_freeze = 0; }
#endif
    if (can_move) {
      if (flat) {
        const JytFlatRecordDesc *desc = jyt_json_flat_desc(object);
        if ((desc->flags & 1u) != 0u) {
          for (uint32_t i = 0; i < object->count; i++) {
            if (desc->slot_kinds[i] == JYT_FLAT_SLOT_VALUE) {
              JytValue *sv = (JytValue *)(void *)((unsigned char *)object + desc->offsets[i]);
              *sv = jyt_value_isolate_owned_child(*sv);
            }
          }
        }
      } else if (shaped) {
        JytValue *values = jyt_json_shaped_values(object);
        for (uint32_t i = 0; i < object->count; i++) {
          values[i] = jyt_value_isolate_owned_child(values[i]);
        }
      } else {
        int regions_open = __atomic_load_n(&jyt_regions_ever_opened, __ATOMIC_RELAXED);
        for (uint32_t i = 0; i < object->count; i++) {
          if (!object->keys_borrowed && object->entries[i].key) {
            if (regions_open && jyt_string_backing_in_region(jyt_sds_header(object->entries[i].key))) {
              char *old_key = object->entries[i].key;
              JytRegionSuspend susp = jyt_region_suspend_begin();
              object->entries[i].key = jyt_sds_new(old_key, jyt_sds_length(old_key));
              jyt_region_suspend_end(susp);
              jyt_sds_release(old_key);
            }
            jyt_string_backing_mark_shared(jyt_sds_header(object->entries[i].key));
          }
          object->entries[i].value = jyt_value_isolate_owned_child(object->entries[i].value);
        }
      }
      return jyt_value_for_storage(value);
    }
    if (can_freeze && jyt_value_can_freeze_shared(value)) {
      int regions_open = __atomic_load_n(&jyt_regions_ever_opened, __ATOMIC_RELAXED);
      JytRegionSuspend susp = jyt_region_suspend_begin();
      JytValue frozen = jyt_value_freeze_shared_value(value, regions_open);
      jyt_region_suspend_end(susp);
      return frozen;
    }
  }
  if ((value.kind != JYT_JSON || !value.as.json_value) &&
      (value.kind != JYT_ARRAY || !value.as.array_value) &&
      (value.kind != JYT_CALLABLE || !value.as.callable_value) &&
      (value.kind != JYT_ACTOR_DEFINITION || !value.as.callable_value)) return jyt_value_for_storage(value);
  JytValue isolated = jyt_value_copy_isolated(value);
  jyt_value_release(value);
  return isolated;
}

JytValue jyt_argv_value(void) {
  JytJsonArray *array = jyt_json_array_new();
  pthread_mutex_lock(&jyt_argv_mutex);
  for (int i = 0; i < jyt_argc_snapshot; i++) jyt_json_array_append_take(array, jyt_string(jyt_argv_snapshot[i] ? jyt_argv_snapshot[i] : ""));
  pthread_mutex_unlock(&jyt_argv_mutex);
  return jyt_json_array_value_take(array);
}

JytValue *jyt_llvm_argv_value(void) {
  return jyt_llvm_box_value(jyt_argv_value());
}

JytValue jyt_allocations_value(void) {
#define JYT_STAT_SNAP(f) jyt_int((long)atomic_load_explicit(&jyt_alloc_stats.f, memory_order_relaxed))
#define JYT_SHARD_SNAP(f) jyt_int((long)jyt_alloc_shard_total(f))
  unsigned long long backings_made = jyt_alloc_shard_total(JYT_SHARD_STRING_BACKINGS_MADE);
  unsigned long long backings_retired = jyt_alloc_shard_total(JYT_SHARD_STRING_BACKINGS_RETIRED);
  JytJsonObject *object = jyt_json_object_new();
  jyt_json_object_set_take(object, "xmalloc_calls", JYT_SHARD_SNAP(JYT_SHARD_XMALLOC_CALLS));
  jyt_json_object_set_take(object, "xmalloc_bytes", JYT_SHARD_SNAP(JYT_SHARD_XMALLOC_BYTES));
  jyt_json_object_set_take(object, "strdup_calls", JYT_SHARD_SNAP(JYT_SHARD_STRDUP_CALLS));
  jyt_json_object_set_take(object, "strdup_bytes", JYT_SHARD_SNAP(JYT_SHARD_STRDUP_BYTES));
  jyt_json_object_set_take(object, "string_values", JYT_SHARD_SNAP(JYT_SHARD_STRING_VALUES));
  jyt_json_object_set_take(object, "bytes_values", JYT_SHARD_SNAP(JYT_SHARD_BYTES_VALUES));
  jyt_json_object_set_take(object, "json_objects", JYT_STAT_SNAP(json_objects));
  jyt_json_object_set_take(object, "json_pairs", JYT_STAT_SNAP(json_pairs));
  jyt_json_object_set_take(object, "json_arrays", JYT_STAT_SNAP(json_arrays));
  jyt_json_object_set_take(object, "array_appends", JYT_SHARD_SNAP(JYT_SHARD_ARRAY_APPENDS));
  jyt_json_object_set_take(object, "clones", JYT_SHARD_SNAP(JYT_SHARD_CLONES));
  jyt_json_object_set_take(object, "json_index_builds", JYT_SHARD_SNAP(JYT_SHARD_JSON_INDEX_BUILDS));
  jyt_json_object_set_take(object, "json_index_copies", JYT_SHARD_SNAP(JYT_SHARD_JSON_INDEX_COPIES));
  jyt_json_object_set_take(object, "releases", JYT_SHARD_SNAP(JYT_SHARD_RELEASES));
  jyt_json_object_set_take(object, "string_grows", JYT_SHARD_SNAP(JYT_SHARD_STRING_GROWS));
  jyt_json_object_set_take(object, "json_gets", JYT_SHARD_SNAP(JYT_SHARD_JSON_GETS));
  jyt_json_object_set_take(object, "json_puts", JYT_SHARD_SNAP(JYT_SHARD_JSON_PUTS));
  jyt_json_object_set_take(object, "json_get_key_fast", JYT_SHARD_SNAP(JYT_SHARD_JSON_GET_KEY_FAST));
  jyt_json_object_set_take(object, "json_put_key_fast", JYT_SHARD_SNAP(JYT_SHARD_JSON_PUT_KEY_FAST));
  jyt_json_object_set_take(object, "json_has_key_fast", JYT_SHARD_SNAP(JYT_SHARD_JSON_HAS_KEY_FAST));
  jyt_json_object_set_take(object, "json_delete_key_fast", JYT_SHARD_SNAP(JYT_SHARD_JSON_DELETE_KEY_FAST));
#ifdef JYT_RUNTIME_TEST_HOOKS
  jyt_json_object_set_take(object, "json_write_inplace", JYT_SHARD_SNAP(JYT_SHARD_JSON_WRITE_INPLACE));
  jyt_json_object_set_take(object, "json_write_cow_copy", JYT_SHARD_SNAP(JYT_SHARD_JSON_WRITE_COW_COPY));
  jyt_json_object_set_take(object, "scalar_copies", JYT_SHARD_SNAP(JYT_SHARD_SCALAR_COPIES));
  jyt_json_object_set_take(object, "retains", JYT_SHARD_SNAP(JYT_SHARD_RETAINS));
  jyt_json_object_set_take(object, "deep_copies", JYT_SHARD_SNAP(JYT_SHARD_DEEP_COPIES));
  jyt_json_object_set_take(object, "deep_copy_bytes", JYT_SHARD_SNAP(JYT_SHARD_DEEP_COPY_BYTES));
#endif
  {
    struct rusage usage;
    long peak = 0;
    if (getrusage(RUSAGE_SELF, &usage) == 0) {
#ifdef __APPLE__
      peak = (long)usage.ru_maxrss;
#else
      peak = (long)usage.ru_maxrss * 1024L;
#endif
    }
    jyt_json_object_set_take(object, "peak_rss_bytes", jyt_int(peak));
  }
  {
    unsigned long long message_allocs = jyt_alloc_shard_total(JYT_SHARD_MESSAGE_ALLOCS);
    unsigned long long message_reuses = jyt_alloc_shard_total(JYT_SHARD_MESSAGE_REUSES);
    unsigned long long message_returns = jyt_alloc_shard_total(JYT_SHARD_MESSAGE_RETURNS);
    unsigned long long handed_out = message_allocs + message_reuses;
    long outstanding = handed_out > message_returns ? (long)(handed_out - message_returns) : 0;
    unsigned long long peak = atomic_load_explicit(&jyt_alloc_stats.message_peak_outstanding, memory_order_relaxed);
    if ((unsigned long long)outstanding > peak) peak = (unsigned long long)outstanding;
    jyt_json_object_set_take(object, "message_allocs", jyt_int((long)message_allocs));
    jyt_json_object_set_take(object, "message_reuses", jyt_int((long)message_reuses));
    jyt_json_object_set_take(object, "message_returns", jyt_int((long)message_returns));
    jyt_json_object_set_take(object, "message_outstanding", jyt_int(outstanding));
    jyt_json_object_set_take(object, "message_peak_outstanding", jyt_int((long)peak));
  }
  jyt_json_object_set_take(object, "send_clones", JYT_SHARD_SNAP(JYT_SHARD_SEND_CLONES));
  jyt_json_object_set_take(object, "send_moves", JYT_SHARD_SNAP(JYT_SHARD_SEND_MOVES));
  {
    unsigned long long boxes_made = jyt_alloc_shard_total(JYT_SHARD_BOXES_MADE);
    unsigned long long boxes_retired = jyt_alloc_shard_total(JYT_SHARD_BOXES_RETIRED);
    jyt_json_object_set_take(object, "boxes_made", jyt_int((long)boxes_made));
    jyt_json_object_set_take(object, "boxes_retired", jyt_int((long)boxes_retired));
    jyt_json_object_set_take(object, "boxes_live", jyt_int(boxes_made > boxes_retired ? (long)(boxes_made - boxes_retired) : 0));
  }
  {
    jyt_json_object_set_take(object, "string_backings_made", jyt_int((long)backings_made));
    jyt_json_object_set_take(object, "string_backings_retired", jyt_int((long)backings_retired));
    jyt_json_object_set_take(object, "string_backings_live", jyt_int(backings_made > backings_retired ? (long)(backings_made - backings_retired) : 0));
    jyt_json_object_set_take(object, "string_releases_owned", JYT_SHARD_SNAP(JYT_SHARD_STRING_RELEASES_OWNED));
    jyt_json_object_set_take(object, "string_releases_unowned", JYT_SHARD_SNAP(JYT_SHARD_STRING_RELEASES_UNOWNED));
  }
  jyt_json_object_set_take(object, "io_transfer_arms", JYT_STAT_SNAP(io_transfer_arms));
  jyt_json_object_set_take(object, "io_transfer_takes", JYT_STAT_SNAP(io_transfer_takes));
  jyt_json_object_set_take(object, "io_transfer_poisons", JYT_STAT_SNAP(io_transfer_poisons));
  jyt_json_object_set_take(object, "io_handle_closes", JYT_STAT_SNAP(io_handle_closes));
  jyt_json_object_set_take(object, "io_governed_clones", JYT_STAT_SNAP(io_governed_clones));
  jyt_json_object_set_take(object, "shape_interns", JYT_STAT_SNAP(shape_interns));
  jyt_json_object_set_take(object, "shape_reuses", JYT_STAT_SNAP(shape_reuses));
  jyt_json_object_set_take(object, "node_borrow_begins", JYT_STAT_SNAP(node_borrow_begins));
  jyt_json_object_set_take(object, "node_borrow_ends", JYT_STAT_SNAP(node_borrow_ends));
  jyt_json_object_set_take(object, "node_borrow_promotions", JYT_STAT_SNAP(node_borrow_promotions));
  jyt_json_object_set_take(object, "shape_queries", JYT_STAT_SNAP(shape_queries));
#undef JYT_SHARD_SNAP
#undef JYT_STAT_SNAP
  return jyt_json_value_take(object);
}

static JytValue jyt_rt_containers_promote_region_value(JytValue value) {
  if (value.kind == JYT_JSON && value.as.json_value) {
    JytJsonObject *src = value.as.json_value;
    if (jyt_json_object_is_flat(src)) {
      const JytFlatRecordDesc *desc = jyt_json_flat_desc(src);
      size_t bytes = (size_t)desc->total_bytes;
      JytJsonObject *dst = (JytJsonObject *)jyt_small_take(bytes);
      jyt_alloc_note_xmalloc(bytes);
      memcpy(dst, src, bytes);
      dst->refs = 1u;
      dst->capacity = src->count | JYT_JSON_FLAT_FLAG;
      if ((desc->flags & 1u) != 0u) {
        for (uint32_t i = 0; i < src->count; i++) {
          if (desc->slot_kinds[i] == JYT_FLAT_SLOT_VALUE) {
            JytValue *sv = (JytValue *)(void *)((unsigned char *)src + desc->offsets[i]);
            JytValue *dv = (JytValue *)(void *)((unsigned char *)dst + desc->offsets[i]);
            *dv = jyt_value_for_storage(jyt_region_promote_value_suspended(*sv));
          }
        }
      }
      return jyt_json_value_take(dst);
    }
    if (jyt_json_object_is_shaped(src)) {
      JytJsonObject *dst = jyt_json_shaped_new(jyt_json_shaped_keys(src), src->count);
      JytValue *svals = jyt_json_shaped_values(src);
      JytValue *dvals = jyt_json_shaped_values(dst);
      for (uint32_t i = 0; i < src->count; i++) {
        dvals[i] = jyt_value_for_storage(jyt_region_promote_value_suspended(svals[i]));
      }
      return jyt_json_value_take(dst);
    }
    JytJsonObject *dst = jyt_json_object_new();
    if (src->count > 0) {
      jyt_json_object_reserve_exact(dst, src->count);
      int borrow_keys = src->keys_borrowed;
      for (uint32_t i = 0; i < src->count; i++) {
        const char *k = jyt_json_key_at(src, i);
        size_t klen = jyt_json_key_length_at(src, i);
        if (borrow_keys) {
          dst->entries[i].key = (char *)k;
        } else if (k && !jyt_string_backing_in_region(jyt_sds_header(k))) {
          jyt_sds_retain(k);
          dst->entries[i].key = (char *)k;
        } else {
          dst->entries[i].key = jyt_sds_new(k ? k : "", klen);
        }
        dst->entries[i].value = jyt_value_for_storage(jyt_region_promote_value_suspended(*jyt_json_value_at(src, i)));
      }
      dst->keys_borrowed = (unsigned char)borrow_keys;
      dst->count = src->count;
      dst->shape_id = src->shape_id;
      if (src->index) jyt_json_index_copy_into(dst, src->index);
    }
    return jyt_json_value_take(dst);
  }
  if (value.kind == JYT_ARRAY && value.as.array_value) {
    JytJsonArray *src = value.as.array_value;
    JytJsonArray *dst = jyt_json_array_new();
    if (src->count == 0) return jyt_json_array_value_take(dst);
    JytArrayRepr repr = jyt_json_array_repr(src);
    if (repr == JYT_ARRAY_REPR_I64 || repr == JYT_ARRAY_REPR_F64 || repr == JYT_ARRAY_REPR_BOOL) {
      size_t elem_sz = jyt_json_array_elem_size(repr);
      jyt_json_array_resize_storage(dst, src->count, repr);
      memcpy(dst->storage.raw_data, src->storage.raw_data, src->count * elem_sz);
      dst->count = src->count;
      return jyt_json_array_value_take(dst);
    }
    if (repr == JYT_ARRAY_REPR_RECORD && src->storage.rec_buf) {
      const JytRecordArrayBuf *sbuf = src->storage.rec_buf;
      jyt_record_array_alloc_buf(dst, src->count, sbuf->desc, sbuf->keys,
                                 sbuf->shape_id, sbuf->layout_id,
                                 sbuf->field_count, sbuf->elem_bytes, sbuf->has_managed);
      unsigned char *dbase = jyt_record_array_data(dst->storage.rec_buf);
      memcpy(dbase, jyt_record_array_data(sbuf), src->count * (size_t)sbuf->elem_bytes);
      if (sbuf->has_managed) {
        if (sbuf->desc) {
          const JytFlatRecordDesc *desc = sbuf->desc;
          for (size_t i = 0; i < src->count; i++) {
            unsigned char *row = dbase + i * (size_t)sbuf->elem_bytes;
            for (uint32_t k = 0; k < sbuf->field_count; k++) {
              if (desc->slot_kinds[k] == JYT_FLAT_SLOT_VALUE) {
                JytValue *dv = (JytValue *)(void *)(row + desc->offsets[k] - JYT_JSON_SHAPED_VALUES_OFFSET);
                *dv = jyt_value_for_storage(jyt_region_promote_value_suspended(*dv));
              }
            }
          }
        } else {
          JytValue *vals = (JytValue *)(void *)dbase;
          size_t total = src->count * (size_t)sbuf->field_count;
          for (size_t i = 0; i < total; i++) {
            vals[i] = jyt_value_for_storage(jyt_region_promote_value_suspended(vals[i]));
          }
        }
      }
      dst->count = src->count;
      return jyt_json_array_value_take(dst);
    }
    jyt_json_array_resize_storage(dst, src->count, JYT_ARRAY_REPR_BOXED);
    for (size_t i = 0; i < src->count; i++) {
      jyt_json_array_append_take(dst, jyt_region_promote_value_suspended(src->storage.items[i]));
    }
    return jyt_json_array_value_take(dst);
  }
  if ((value.kind == JYT_CALLABLE || value.kind == JYT_ACTOR_DEFINITION) && value.as.callable_value) {
    return jyt_value_copy_isolated(value);
  }
  return jyt_value_clone(value);
}

JYT_RT_INTERNAL char *jyt_web_owned_string_key(JytValue object, const char *key) {
  if (object.kind != JYT_JSON) return NULL;
  const JytValue *value = jyt_json_find_value(object.as.json_value, key);
  return (value && value->kind == JYT_STRING) ? jyt_value_to_owned_cstr(*value) : NULL;
}

JYT_RT_INTERNAL long jyt_web_int_key_or(JytValue object, const char *key, long fallback) {
  if (object.kind != JYT_JSON) return fallback;
  JytValue value = jyt_json_get_key_borrowed(&object, key);
  long out = value.kind == JYT_INT ? value.as.int_value : fallback;
  jyt_value_release(value);
  return out;
}

JYT_RT_INTERNAL const JytValue *jyt_web_borrow_key_ref(JytValue object, const char *key) {
  return object.kind == JYT_JSON && object.as.json_value
    ? jyt_json_find_value(object.as.json_value, key) : NULL;
}

JYT_RT_INTERNAL const char *jyt_web_borrow_string_key(JytValue object, const char *key,
                                             char scratch[13], int *valid) {
  const JytValue *value = jyt_web_borrow_key_ref(object, key);
  *valid = 1;
  if (!value || value->kind != JYT_STRING) return NULL;
  char *heap = NULL;
  const char *text = jyt_string_value_cstr(value, scratch, 13, &heap);
  if (heap) { free(heap); abort(); }
  *valid = text != NULL;
  return text;
}

JYT_RT_INTERNAL const char *jyt_web_report_string_key(JytValue object, const char *key,
                                             char scratch[13], int *valid) {
  const JytValue *value = jyt_web_borrow_key_ref(object, key);
  if (value && value->kind == JYT_STRING &&
      !jyt_cstr_range_valid(jyt_string_value_data(value), jyt_string_value_length(value))) {
    *valid = 0;
    return NULL;
  }
  return jyt_web_borrow_string_key(object, key, scratch, valid);
}

JYT_RT_INTERNAL JytValue jyt_json_put_key_sds(JytValue collection, const char *key, JytValue value) {
  if (collection.kind == JYT_JSON && collection.as.json_value) {
    jyt_alloc_count(JYT_SHARD_JSON_PUT_KEY_FAST);
    collection = jyt_rc_cow_unshare_object(collection);
    jyt_json_object_set_take_sds(collection.as.json_value, key, value);
    return collection;
  }
  return jyt_json_put_key(collection, key ? key : "", value);
}

JYT_RT_INTERNAL JytValue jyt_json_put_key_owned_static(JytValue collection, const char *key, JytValue value) {
  if (collection.kind == JYT_JSON && collection.as.json_value) {
    jyt_alloc_count(JYT_SHARD_JSON_PUT_KEY_FAST);
    collection = jyt_rc_cow_unshare_object(collection);
    jyt_json_object_set_take_static(collection.as.json_value, key ? key : "", value);
    return collection;
  }
  return jyt_json_put_key(collection, key, value);
}

JYT_RT_INTERNAL JytValue jyt_json_put_owned(JytValue collection, JytValue key, JytValue value) {
  if (collection.kind == JYT_ARRAY && collection.as.array_value && key.kind == JYT_INT &&
      key.as.int_value >= 0 && (size_t)key.as.int_value < collection.as.array_value->count) {
    void *owned_slots[] = {&collection, &key, &value};
    JytFrameCleanup owned_frame;
    jyt_frame_cleanup_push(&owned_frame, owned_slots, "VVV", 3);
    jyt_alloc_count(JYT_SHARD_JSON_PUTS);
    collection = jyt_rc_cow_unshare_array(collection);
    JytValue field = value;
    value = jyt_nil();
    jyt_json_array_set_take(collection.as.array_value, (size_t)key.as.int_value, field);
    JytValue result = collection;
    collection = jyt_nil();
    jyt_value_release(key);
    key = jyt_nil();
    jyt_frame_cleanup_pop(&owned_frame);
    return result;
  }
  return jyt_json_put(collection, key, value);
}

static JytValue jyt_value_copy_isolated_heap(JytValue value) {
  if (value.kind == JYT_STRING) {
    if (jyt_value_str_is_owned_sds(&value)) {
      JytStringBacking *backing = jyt_sds_header(jyt_string_value_data(&value));
      if (jyt_string_backing_in_region(backing)) {
        JytValue promoted = jyt_string_from_range(jyt_string_value_data(&value), jyt_string_value_length(&value));
        if (jyt_value_str_is_owned_sds(&promoted)) {
          jyt_string_backing_mark_shared(jyt_sds_header(jyt_string_value_data(&promoted)));
        }
        return promoted;
      }
      jyt_string_backing_mark_shared(backing);
    }
    return jyt_value_clone(value);
  }
  if (value.kind == JYT_JSON && value.as.json_value) {
    JytJsonObject *source = value.as.json_value;
    if (jyt_json_object_is_flat(source)) {
      const JytFlatRecordDesc *desc = jyt_json_flat_desc(source);
      size_t bytes = (size_t)desc->total_bytes;
      JytJsonObject *copy = (JytJsonObject *)jyt_small_take(bytes);
      jyt_alloc_note_xmalloc(bytes);
      memcpy(copy, source, bytes);
      copy->refs = 1u;
      copy->capacity = source->count | JYT_JSON_FLAT_FLAG;
      if ((desc->flags & 1u) != 0u) {
        for (uint32_t i = 0; i < source->count; i++) {
          if (desc->slot_kinds[i] == JYT_FLAT_SLOT_VALUE) {
            JytValue *sv = (JytValue *)(void *)((unsigned char *)source + desc->offsets[i]);
            JytValue *dv = (JytValue *)(void *)((unsigned char *)copy + desc->offsets[i]);
            *dv = jyt_value_for_storage(jyt_value_copy_isolated(*sv));
          }
        }
      }
      return jyt_json_value_take(copy);
    }
    JytJsonObject *copy = jyt_json_object_new();
    jyt_json_object_reserve_exact(copy, source->count + 1);
    for (uint32_t i = 0; i < source->count; i++) {
      copy->entries[i].key = jyt_json_key_copy_range(jyt_json_key_at(source, i), jyt_json_key_length_at(source, i));
      if (copy->entries[i].key) {
        jyt_string_backing_mark_shared(jyt_sds_header(copy->entries[i].key));
      }
      JytValue tmp_v;
      copy->entries[i].value = jyt_value_copy_isolated(*jyt_json_value_at_into(source, i, &tmp_v));
    }
    copy->count = source->count;
    copy->shape_id = source->shape_id;
    return jyt_json_value_take(copy);
  }
  if (value.kind == JYT_ARRAY && value.as.array_value) {
    JytJsonArray *source = value.as.array_value;
    JytJsonArray *copy = jyt_json_array_new();
    if (!source->count) return jyt_json_array_value_take(copy);
    JytArrayRepr repr = jyt_json_array_repr(source);
    if (repr == JYT_ARRAY_REPR_I64 || repr == JYT_ARRAY_REPR_F64 || repr == JYT_ARRAY_REPR_BOOL) {
      size_t elem_sz = jyt_json_array_elem_size(repr);
      jyt_json_array_resize_storage(copy, source->count, repr);
      memcpy(copy->storage.raw_data, source->storage.raw_data, source->count * elem_sz);
      copy->count = source->count;
      return jyt_json_array_value_take(copy);
    }
    if (repr == JYT_ARRAY_REPR_RECORD && source->storage.rec_buf) {
      const JytRecordArrayBuf *sbuf = source->storage.rec_buf;
      jyt_record_array_alloc_buf(copy, source->count, sbuf->desc, sbuf->keys,
                                 sbuf->shape_id, sbuf->layout_id,
                                 sbuf->field_count, sbuf->elem_bytes, sbuf->has_managed);
      unsigned char *dbase = jyt_record_array_data(copy->storage.rec_buf);
      memcpy(dbase, jyt_record_array_data(sbuf), source->count * (size_t)sbuf->elem_bytes);
      if (sbuf->has_managed) {
        if (sbuf->desc) {
          const JytFlatRecordDesc *desc = sbuf->desc;
          for (size_t i = 0; i < source->count; i++) {
            unsigned char *row = dbase + i * (size_t)sbuf->elem_bytes;
            for (uint32_t k = 0; k < sbuf->field_count; k++) {
              if (desc->slot_kinds[k] == JYT_FLAT_SLOT_VALUE) {
                JytValue *dv = (JytValue *)(void *)(row + desc->offsets[k] - JYT_JSON_SHAPED_VALUES_OFFSET);
                *dv = jyt_value_for_storage(jyt_value_copy_isolated(*dv));
              }
            }
          }
        } else {
          JytValue *vals = (JytValue *)(void *)dbase;
          size_t total = source->count * (size_t)sbuf->field_count;
          for (size_t i = 0; i < total; i++) {
            vals[i] = jyt_value_for_storage(jyt_value_copy_isolated(vals[i]));
          }
        }
      }
      copy->count = source->count;
      return jyt_json_array_value_take(copy);
    }
    jyt_json_array_resize_storage(copy, source->count, JYT_ARRAY_REPR_BOXED);
    for (size_t i = 0; i < source->count; i++)
      jyt_json_array_append_take(copy, jyt_value_copy_isolated(source->storage.items[i]));
    return jyt_json_array_value_take(copy);
  }
  if ((value.kind == JYT_CALLABLE || value.kind == JYT_ACTOR_DEFINITION) && value.as.callable_value) {
    JytCallable *source = value.as.callable_value;
    JytValue environment = source->environment;
    if (environment.kind == JYT_NIL || (environment.kind == JYT_ARRAY && environment.as.array_value &&
                                        environment.as.array_value->count == 0))
      return jyt_value_clone(value);
    JytValue copy = jyt_callable_make(value.kind, source->name, source->arity, jyt_value_copy_isolated(environment),
                                      source->source, source->source_path, source->source_line);
    copy.as.callable_value->entry = source->entry;
    copy.as.callable_value->actor_step = source->actor_step;
    copy.as.callable_value->actor_state_count = source->actor_state_count;
    copy.as.callable_value->binding = source->binding;
    copy.as.callable_value->worker = source->worker;
    return copy;
  }
  if (value.kind == JYT_IO_HANDLE && value.as.io_handle_value) {
    atomic_store_explicit(&value.as.io_handle_value->shared_cross_thread, 1, memory_order_release);
  }
  return jyt_value_clone(value);
}

JYT_RT_INTERNAL JytValue jyt_value_copy_isolated(JytValue value) {
  JytRegionSuspend susp = jyt_region_suspend_begin();
  JytValue isolated = jyt_value_copy_isolated_heap(value);
  jyt_region_suspend_end(susp);
  return isolated;
}

static const JytRtContainerOps jyt_rt_containers_ops_table = {
  jyt_json_object_release,
  jyt_json_array_release,
  jyt_json_object_clone,
  jyt_json_array_clone,
  jyt_json_owned_text,
  jyt_allocations_value,
  jyt_rt_containers_promote_region_value,
  jyt_value_prepare_global_share
};

static pthread_mutex_t jyt_opt_profile_mutex = PTHREAD_MUTEX_INITIALIZER;
static JytOptThreadSketch *jyt_opt_live_head = NULL;
static JytOptThreadSketch *jyt_opt_merged_accum = NULL;
static JytOptThreadSketch *jyt_opt_fallback_sketch = NULL;
static size_t jyt_opt_threads_merged = 0;
static uint64_t jyt_opt_start_ns = 0;
static char *jyt_opt_profile_out_path = NULL;
static atomic_int jyt_opt_reported = ATOMIC_VAR_INIT(0);
static atomic_uint_fast64_t jyt_opt_seed_seq = ATOMIC_VAR_INIT(1);

static uint64_t jyt_opt_monotonic_ns(void) {
#if !defined(_WIN32)
  struct timespec ts;
  if (clock_gettime(CLOCK_MONOTONIC, &ts) == 0) {
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
  }
#endif
  return 0;
}

static void jyt_box_pool_attach_opt_sketch(void *pool) {
  if (!jyt_opt_profile_enabled || !pool || jyt_box_pool_is_ended_opaque(pool)) return;
  JytOptThreadSketch **sk_slot = jyt_box_pool_opt_sketch_slot(pool);
  if (*sk_slot) return;
  JytOptThreadSketch *sk = (JytOptThreadSketch *)calloc(1, sizeof(*sk));
  if (!sk) return;
  uint64_t seq = atomic_fetch_add_explicit(&jyt_opt_seed_seq, 1, memory_order_relaxed);
  uint64_t seed = 0x9e3779b97f4a7c15ULL ^ (seq * 0xbf58476d1ce4e5b9ULL) ^ (uintptr_t)pool;
  jyt_opt_thread_sketch_init(sk, seed);
#if defined(__APPLE__)
  {
    pthread_t self = pthread_self();
    uintptr_t stack_sz = (uintptr_t)pthread_get_stacksize_np(self);
    uintptr_t stack_hi = (uintptr_t)pthread_get_stackaddr_np(self);
    if (stack_hi > stack_sz) {
      sk->stack_low = stack_hi - stack_sz;
      sk->stack_high = stack_hi;
    }
  }
#endif
  sk->owner_pool = pool;
  pthread_mutex_lock(&jyt_opt_profile_mutex);
  sk->next = jyt_opt_live_head;
  if (jyt_opt_live_head) jyt_opt_live_head->prev = sk;
  jyt_opt_live_head = sk;
  pthread_mutex_unlock(&jyt_opt_profile_mutex);
  *jyt_box_pool_countdown_slot(pool) = sk->initial_box_countdown;
  *sk_slot = sk;
}

static void jyt_box_pool_detach_opt_sketch(void *pool) {
  if (!pool || jyt_box_pool_is_ended_opaque(pool)) return;
  JytOptThreadSketch **sk_slot = jyt_box_pool_opt_sketch_slot(pool);
  if (!*sk_slot) return;
  pthread_mutex_lock(&jyt_opt_profile_mutex);
  JytOptThreadSketch *sk = *sk_slot;
  if (sk) {
    *sk_slot = NULL;
    *jyt_box_pool_countdown_slot(pool) = INT64_MAX;
    sk->owner_pool = NULL;
    if (sk->prev) sk->prev->next = sk->next;
    else if (jyt_opt_live_head == sk) jyt_opt_live_head = sk->next;
    if (sk->next) sk->next->prev = sk->prev;
    if (jyt_opt_merged_accum) {
      jyt_opt_thread_sketch_merge(jyt_opt_merged_accum, sk);
      jyt_opt_threads_merged++;
    }
    free(sk);
  }
  pthread_mutex_unlock(&jyt_opt_profile_mutex);
}

static void jyt_opt_atexit_handler(void) {
  if (__builtin_expect(jyt_opt_profile_enabled, 0)) {
    jyt_opt_profile_report_once(0);
  }
}

static void jyt_opt_profile_shutdown_hook(void) {
  if (__builtin_expect(jyt_opt_profile_enabled, 0)) {
    jyt_opt_profile_report_once(1);
  }
}

__attribute__((noinline)) JYT_RT_INTERNAL void jyt_opt_note_box_sample_slow(
    JytOptThreadSketch *sk, int64_t *countdown_ptr, uintptr_t caller_pc) {
  if (!countdown_ptr) return;
  if (!sk) {
    *countdown_ptr = INT64_MAX;
    return;
  }
  *countdown_ptr = next_poisson_countdown(&sk->rng_state, JYT_OPT_BOX_SAMPLE_RATE_EVENTS);
  uint64_t est = jyt_opt_unbiased_estimate_u64(1u, JYT_OPT_BOX_SAMPLE_RATE_EVENTS);
  uintptr_t via_pc = 0;
  uintptr_t site_pc = jyt_opt_resolve_caller_pc(sk, caller_pc, &via_pc);
  jyt_opt_ss_observe(&sk->box_sites, site_pc, via_pc, est, 1u);
}

static const JytRtOptProfileOps jyt_rt_opt_profile_ops_table = {
  jyt_box_pool_attach_opt_sketch,
  jyt_box_pool_detach_opt_sketch,
  jyt_opt_note_box_sample_slow
};

JYT_RT_INTERNAL void jyt_opt_profile_init_from_env(void) {
  const char *opt_env = getenv("JYT_OPT_PROFILE");
  int want = (opt_env && opt_env[0] != '\0' && strcmp(opt_env, "0") != 0) ? 1 : 0;
  if (!want) return;
  static int atexit_registered = 0;
  jyt_rt_opt_profile_ops = &jyt_rt_opt_profile_ops_table;
  pthread_mutex_lock(&jyt_opt_profile_mutex);
  if (!jyt_opt_merged_accum) {
    jyt_opt_merged_accum = (JytOptThreadSketch *)calloc(1, sizeof(*jyt_opt_merged_accum));
    if (jyt_opt_merged_accum) jyt_opt_thread_sketch_init(jyt_opt_merged_accum, 0x517cc1b727220a95ULL);
  }
  if (jyt_opt_start_ns == 0) jyt_opt_start_ns = jyt_opt_monotonic_ns();
  if (!jyt_opt_profile_out_path) {
    const char *out_env = getenv("JYT_OPT_PROFILE_OUT");
    if (out_env && out_env[0] != '\0') jyt_opt_profile_out_path = strdup(out_env);
  }
  atomic_store_explicit(&jyt_opt_reported, 0, memory_order_relaxed);
  jyt_opt_profile_enabled = 1;
  pthread_mutex_unlock(&jyt_opt_profile_mutex);
  jyt_rt_register_shutdown_hook(jyt_opt_profile_shutdown_hook, 62);
  void *main_pool = jyt_box_pool_current_opaque(1);
  if (main_pool) jyt_box_pool_attach_opt_sketch(main_pool);
  if (!atexit_registered) {
    atexit_registered = 1;
    atexit(jyt_opt_atexit_handler);
  }
}

__attribute__((noinline)) JYT_RT_INTERNAL void jyt_opt_note_cow_copy(
    size_t copied_bytes, uintptr_t caller_pc) {
  if (!jyt_opt_profile_enabled || copied_bytes == 0) return;
  void *pool = jyt_box_pool_current_opaque(1);
  if (pool && !jyt_box_pool_is_ended_opaque(pool)) {
    JytOptThreadSketch **sk_slot = jyt_box_pool_opt_sketch_slot(pool);
    if (!*sk_slot) jyt_box_pool_attach_opt_sketch(pool);
    JytOptThreadSketch *sk = *sk_slot;
    if (sk) {
      sk->cow_bytes_countdown -= (int64_t)copied_bytes;
      if (__builtin_expect(sk->cow_bytes_countdown <= 0, 0)) {
        sk->cow_bytes_countdown = next_poisson_countdown(&sk->rng_state, JYT_OPT_COW_SAMPLE_RATE_BYTES);
        uint64_t est = jyt_opt_unbiased_estimate_u64((uint64_t)copied_bytes, JYT_OPT_COW_SAMPLE_RATE_BYTES);
        uintptr_t via_pc = 0;
        uintptr_t site_pc = jyt_opt_resolve_caller_pc(sk, caller_pc, &via_pc);
        jyt_opt_ss_observe(&sk->cow_sites, site_pc, via_pc, est, 1u);
        (void)jyt_ddsketch_observe(&sk->cow_copy_bytes_dist, (double)copied_bytes);
      }
      return;
    }
  }
  pthread_mutex_lock(&jyt_opt_profile_mutex);
  if (!jyt_opt_fallback_sketch) {
    jyt_opt_fallback_sketch = (JytOptThreadSketch *)calloc(1, sizeof(*jyt_opt_fallback_sketch));
    if (jyt_opt_fallback_sketch) jyt_opt_thread_sketch_init(jyt_opt_fallback_sketch, 0x9e3779b97f4a7c15ULL);
  }
  if (jyt_opt_fallback_sketch) {
    JytOptThreadSketch *sk = jyt_opt_fallback_sketch;
    sk->cow_bytes_countdown -= (int64_t)copied_bytes;
    if (sk->cow_bytes_countdown <= 0) {
      sk->cow_bytes_countdown = next_poisson_countdown(&sk->rng_state, JYT_OPT_COW_SAMPLE_RATE_BYTES);
      uint64_t est = jyt_opt_unbiased_estimate_u64((uint64_t)copied_bytes, JYT_OPT_COW_SAMPLE_RATE_BYTES);
      uintptr_t via_pc = 0;
      uintptr_t site_pc = jyt_opt_resolve_caller_pc(sk, caller_pc, &via_pc);
      jyt_opt_ss_observe(&sk->cow_sites, site_pc, via_pc, est, 1u);
      (void)jyt_ddsketch_observe(&sk->cow_copy_bytes_dist, (double)copied_bytes);
    }
  }
  pthread_mutex_unlock(&jyt_opt_profile_mutex);
}

__attribute__((noinline)) JYT_RT_INTERNAL void jyt_opt_note_ic_miss(
    uintptr_t ic_addr, uintptr_t caller_pc, uint32_t shape_id,
    const char *field_key, size_t field_key_len) {
  if (!jyt_opt_profile_enabled || ic_addr == 0) return;
  void *pool = jyt_box_pool_current_opaque(1);
  if (pool && !jyt_box_pool_is_ended_opaque(pool)) {
    JytOptThreadSketch **sk_slot = jyt_box_pool_opt_sketch_slot(pool);
    if (!*sk_slot) jyt_box_pool_attach_opt_sketch(pool);
    if (*sk_slot) {
      jyt_opt_ic_observe(&(*sk_slot)->ic_miss_sites, ic_addr, caller_pc,
                         shape_id, field_key, field_key_len);
      return;
    }
  }
  pthread_mutex_lock(&jyt_opt_profile_mutex);
  if (!jyt_opt_fallback_sketch) {
    jyt_opt_fallback_sketch = (JytOptThreadSketch *)calloc(1, sizeof(*jyt_opt_fallback_sketch));
    if (jyt_opt_fallback_sketch) jyt_opt_thread_sketch_init(jyt_opt_fallback_sketch, 0x9e3779b97f4a7c15ULL);
  }
  if (jyt_opt_fallback_sketch) {
    jyt_opt_ic_observe(&jyt_opt_fallback_sketch->ic_miss_sites, ic_addr, caller_pc,
                       shape_id, field_key, field_key_len);
  }
  pthread_mutex_unlock(&jyt_opt_profile_mutex);
}

JYT_RT_INTERNAL void jyt_opt_profile_report_once(int free_live) {
  if (!jyt_opt_profile_enabled) return;
  int expected = 0;
  if (!atomic_compare_exchange_strong(&jyt_opt_reported, &expected, 1)) {
    if (free_live) {
      pthread_mutex_lock(&jyt_opt_profile_mutex);
      jyt_opt_profile_enabled = 0;
      while (jyt_opt_live_head) {
        JytOptThreadSketch *sk = jyt_opt_live_head;
        jyt_opt_live_head = sk->next;
        if (sk->owner_pool) {
          *jyt_box_pool_opt_sketch_slot(sk->owner_pool) = NULL;
          *jyt_box_pool_countdown_slot(sk->owner_pool) = INT64_MAX;
        }
        free(sk);
      }
      free(jyt_opt_fallback_sketch);
      jyt_opt_fallback_sketch = NULL;
      free(jyt_opt_merged_accum);
      jyt_opt_merged_accum = NULL;
      free(jyt_opt_profile_out_path);
      jyt_opt_profile_out_path = NULL;
      jyt_opt_threads_merged = 0;
      pthread_mutex_unlock(&jyt_opt_profile_mutex);
    }
    return;
  }
  jyt_stdout_flush_before_diagnostic();
  uint64_t end_ns = jyt_opt_monotonic_ns();
  pthread_mutex_lock(&jyt_opt_profile_mutex);
  jyt_opt_profile_enabled = 0;
  JytOptThreadSketch *report_sk = jyt_opt_merged_accum;
  size_t thread_total = jyt_opt_threads_merged;
  if (report_sk) {
    JytOptThreadSketch *cur = jyt_opt_live_head;
    while (cur) {
      JytOptThreadSketch *next = cur->next;
      jyt_opt_thread_sketch_merge(report_sk, cur);
      thread_total++;
      if (free_live) {
        if (cur->owner_pool) {
          *jyt_box_pool_opt_sketch_slot(cur->owner_pool) = NULL;
          *jyt_box_pool_countdown_slot(cur->owner_pool) = INT64_MAX;
        }
        free(cur);
      }
      cur = next;
    }
    if (free_live) jyt_opt_live_head = NULL;
    if (jyt_opt_fallback_sketch) {
      jyt_opt_thread_sketch_merge(report_sk, jyt_opt_fallback_sketch);
      thread_total++;
      if (free_live) {
        free(jyt_opt_fallback_sketch);
        jyt_opt_fallback_sketch = NULL;
      }
    }
  }
  uint64_t elapsed_ns = (end_ns >= jyt_opt_start_ns) ? (end_ns - jyt_opt_start_ns) : 0;
  const char *out_path = jyt_opt_profile_out_path;
  FILE *out_fp = stderr;
  int close_fp = 0;
  if (out_path && out_path[0] != '\0') {
    FILE *opened = fopen(out_path, "w");
    if (opened) {
      out_fp = opened;
      close_fp = 1;
    }
  }
  if (report_sk) {
    jyt_opt_write_report(out_fp, report_sk, thread_total ? thread_total : 1u, elapsed_ns, 10u);
  }
  if (close_fp) fclose(out_fp);
  if (free_live) {
    free(jyt_opt_merged_accum);
    jyt_opt_merged_accum = NULL;
    free(jyt_opt_profile_out_path);
    jyt_opt_profile_out_path = NULL;
    jyt_opt_threads_merged = 0;
  }
  pthread_mutex_unlock(&jyt_opt_profile_mutex);
}

static inline int jyt_hrb1_read_u32(const uint8_t *buf, size_t len, size_t *pos, uint32_t *out) {
  if (len - *pos < 4u) return 0;
  size_t i = *pos;
  *pos = i + 4u;
  *out = (uint32_t)buf[i] | ((uint32_t)buf[i + 1u] << 8) | ((uint32_t)buf[i + 2u] << 16) | ((uint32_t)buf[i + 3u] << 24);
  return 1;
}

static inline int jyt_hrb1_read_u64(const uint8_t *buf, size_t len, size_t *pos, uint64_t *out) {
  if (len - *pos < 8u) return 0;
  size_t i = *pos;
  *pos = i + 8u;
  *out = (uint64_t)buf[i] | ((uint64_t)buf[i + 1u] << 8) | ((uint64_t)buf[i + 2u] << 16) | ((uint64_t)buf[i + 3u] << 24) |
         ((uint64_t)buf[i + 4u] << 32) | ((uint64_t)buf[i + 5u] << 40) | ((uint64_t)buf[i + 6u] << 48) | ((uint64_t)buf[i + 7u] << 56);
  return 1;
}

/* Single-pass generic HRB1 row-batch materializer: interns column SDS keys ONCE per query,
 * pre-sizes every row object to exact unique column capacity (zero map resizing, zero per-row
 * key allocation, shared hash index template for wide tables), and pre-sizes the output arrays. */
JYT_RT_INTERNAL JytValue jyt_row_batch_materialize_hrb1(const uint8_t *buf, size_t len, char *error, size_t error_len) {
  static const char *const batch_keys[2] = {"columns", "rows"};
  if (error && error_len) error[0] = '\0';
  if (!buf || len < 12u ||
      buf[0] != (uint8_t)JYT_NATIVE_ROW_BATCH_MAGIC_0 ||
      buf[1] != (uint8_t)JYT_NATIVE_ROW_BATCH_MAGIC_1 ||
      buf[2] != (uint8_t)JYT_NATIVE_ROW_BATCH_MAGIC_2 ||
      buf[3] != (uint8_t)JYT_NATIVE_ROW_BATCH_MAGIC_3) {
    if (error && error_len) snprintf(error, error_len, "row batch buffer missing HRB1 header");
    return jyt_nil();
  }
  size_t pos = 4u;
  uint32_t col_count = 0u, row_count = 0u;
  (void)jyt_hrb1_read_u32(buf, len, &pos, &col_count);
  (void)jyt_hrb1_read_u32(buf, len, &pos, &row_count);
  if ((size_t)col_count > JYT_JSON_OBJECT_MAX_CAPACITY) {
    if (error && error_len) snprintf(error, error_len, "row batch column count exceeds record capacity");
    return jyt_nil();
  }
  /* Sanity bound: every row needs at least col_count 1-byte cell tags; reject truncated headers before allocating. */
  if (col_count > 0u && (size_t)row_count > (len - pos) / (size_t)col_count) {
    if (error && error_len) snprintf(error, error_len, "row batch truncated before cell payload");
    return jyt_nil();
  }
  if (col_count == 0u && row_count > 10000000u) {
    if (error && error_len) snprintf(error, error_len, "row batch empty-column row count exceeds bound");
    return jyt_nil();
  }

  char *stack_col_keys[32];
  char *stack_unique_keys[32];
  uint32_t stack_col_slot[32];
  char **col_keys = col_count <= 32u ? stack_col_keys : (char **)jyt_xmalloc((size_t)col_count * sizeof(char *));
  char **unique_keys = col_count <= 32u ? stack_unique_keys : (char **)jyt_xmalloc((size_t)col_count * sizeof(char *));
  uint32_t *col_slot = col_count <= 32u ? stack_col_slot : (uint32_t *)jyt_xmalloc((size_t)col_count * sizeof(uint32_t));
  uint32_t parsed_cols = 0u;
  uint32_t unique_cols = 0u;
  int has_dups = 0;

  for (uint32_t c = 0u; c < col_count; c++) {
    uint32_t nlen = 0u;
    if (!jyt_hrb1_read_u32(buf, len, &pos, &nlen) || len - pos < (size_t)nlen) {
      if (error && error_len) snprintf(error, error_len, "row batch truncated in column name %u", c);
      goto fail_cols;
    }
    const char *name = (const char *)(buf + pos);
    pos += (size_t)nlen;
    if (nlen > 0u && memchr(name, '\0', (size_t)nlen) != NULL) {
      if (error && error_len) snprintf(error, error_len, "row batch column name %u contains NUL", c);
      goto fail_cols;
    }
    uint32_t found = unique_cols;
    for (uint32_t u = 0u; u < unique_cols; u++) {
      if (jyt_sds_length(unique_keys[u]) == (size_t)nlen &&
          (nlen == 0u || memcmp(unique_keys[u], name, (size_t)nlen) == 0)) {
        found = u;
        break;
      }
    }
    if (found < unique_cols) {
      has_dups = 1;
      jyt_sds_retain(unique_keys[found]);
      col_keys[c] = unique_keys[found];
      col_slot[c] = found;
    } else {
      char *sds = jyt_sds_new(name, (size_t)nlen);
      col_keys[c] = sds;
      unique_keys[unique_cols] = sds;
      col_slot[c] = unique_cols;
      unique_cols++;
    }
    parsed_cols = c + 1u;
  }

  if (col_count > 0u && (size_t)row_count > (len - pos) / (size_t)col_count) {
    if (error && error_len) snprintf(error, error_len, "row batch truncated in row data");
    goto fail_cols;
  }

  JytJsonArray *cols_arr = jyt_json_array_new();
  if (col_count > 0u) {
    jyt_json_array_resize_storage(cols_arr, (size_t)col_count, JYT_ARRAY_REPR_BOXED);
    for (uint32_t c = 0u; c < col_count; c++) {
      cols_arr->storage.items[c] = jyt_sds_value(col_keys[c]);
    }
    cols_arr->count = (size_t)col_count;
  }

  JytJsonArray *rows_arr = jyt_json_array_new();
  if (row_count > 0u) {
    jyt_json_array_resize_storage(rows_arr, (size_t)row_count, JYT_ARRAY_REPR_BOXED);
  }
  const JytJsonHashIndex *template_index = NULL;

  for (uint32_t r = 0u; r < row_count; r++) {
    JytJsonObject *row = jyt_json_object_new();
    if (unique_cols > 0u) {
      jyt_json_object_reserve_exact(row, (size_t)unique_cols);
      row->keys_borrowed = 0;
      row->shape_id = 0;
      if (has_dups) {
        for (uint32_t u = 0u; u < unique_cols; u++) {
          jyt_sds_retain(unique_keys[u]);
          row->entries[u].key = unique_keys[u];
          row->entries[u].value = jyt_nil();
        }
        row->count = unique_cols;
      }
    }
    for (uint32_t c = 0u; c < col_count; c++) {
      if (len - pos < 1u) {
        if (!has_dups) row->count = c;
        jyt_json_object_release(row);
        if (error && error_len) snprintf(error, error_len, "row batch truncated at row %u col %u", r, c);
        goto fail_rows;
      }
      uint8_t tag = buf[pos++];
      JytValue cell = jyt_nil();
      switch (tag) {
        case JYT_NATIVE_ROW_CELL_NULL:
          break;
        case JYT_NATIVE_ROW_CELL_BOOL:
          if (len - pos < 1u) goto cell_trunc;
          cell = jyt_bool(buf[pos++] != 0u);
          break;
        case JYT_NATIVE_ROW_CELL_I64: {
          uint64_t raw = 0u;
          if (!jyt_hrb1_read_u64(buf, len, &pos, &raw)) goto cell_trunc;
          int64_t iv = (int64_t)raw;
          if (iv < (int64_t)LONG_MIN || iv > (int64_t)LONG_MAX) {
            if (!has_dups) row->count = c;
            jyt_json_object_release(row);
            if (error && error_len) snprintf(error, error_len, "row batch i64 out of range at row %u col %u", r, c);
            goto fail_rows;
          }
          cell = jyt_int((long)iv);
          break;
        }
        case JYT_NATIVE_ROW_CELL_F64: {
          uint64_t raw = 0u;
          if (!jyt_hrb1_read_u64(buf, len, &pos, &raw)) goto cell_trunc;
          double fv = 0.0;
          memcpy(&fv, &raw, sizeof(fv));
          cell = jyt_float(fv);
          break;
        }
        case JYT_NATIVE_ROW_CELL_TEXT: {
          uint32_t slen = 0u;
          if (!jyt_hrb1_read_u32(buf, len, &pos, &slen) || len - pos < (size_t)slen) goto cell_trunc;
          cell = jyt_string_from_range((const char *)(buf + pos), (size_t)slen);
          pos += (size_t)slen;
          break;
        }
        case JYT_NATIVE_ROW_CELL_BYTES: {
          uint32_t blen = 0u;
          if (!jyt_hrb1_read_u32(buf, len, &pos, &blen) || len - pos < (size_t)blen) goto cell_trunc;
          cell = jyt_bytes_from_parts(buf + pos, (size_t)blen);
          pos += (size_t)blen;
          break;
        }
        default:
          if (!has_dups) row->count = c;
          jyt_json_object_release(row);
          if (error && error_len) snprintf(error, error_len, "row batch unknown cell tag %u at row %u col %u", (unsigned)tag, r, c);
          goto fail_rows;
      }
      if (!has_dups) {
        jyt_sds_retain(unique_keys[c]);
        row->entries[c].key = unique_keys[c];
        row->entries[c].value = cell;
      } else {
        uint32_t slot = col_slot[c];
        JytValue prev = row->entries[slot].value;
        row->entries[slot].value = cell;
        jyt_value_release(prev);
      }
      continue;
    cell_trunc:
      if (!has_dups) row->count = c;
      jyt_json_object_release(row);
      if (error && error_len) snprintf(error, error_len, "row batch truncated cell payload at row %u col %u", r, c);
      goto fail_rows;
    }
    if (!has_dups) row->count = unique_cols;
    if (unique_cols >= JYT_JSON_INDEX_THRESHOLD) {
      if (!template_index) {
        jyt_json_index_build(row);
        template_index = row->index;
      } else {
        jyt_json_index_copy_into(row, template_index);
      }
    }
    rows_arr->storage.items[r] = jyt_json_value_take(row);
    rows_arr->count = (size_t)(r + 1u);
  }

  for (uint32_t c = 0u; c < parsed_cols; c++) jyt_sds_release(col_keys[c]);
  if (col_keys != stack_col_keys) { free(col_keys); free(unique_keys); free(col_slot); }

  JytJsonObject *out = jyt_json_shaped_new_uninit(batch_keys, 2u);
  JytValue *outf = jyt_json_shaped_values(out);
  outf[0] = jyt_json_array_value_take(cols_arr);
  outf[1] = jyt_json_array_value_take(rows_arr);
  return jyt_json_value_take(out);

fail_rows:
  jyt_json_array_release(rows_arr);
  jyt_json_array_release(cols_arr);
fail_cols:
  for (uint32_t c = 0u; c < parsed_cols; c++) jyt_sds_release(col_keys[c]);
  if (col_keys != stack_col_keys) { free(col_keys); free(unique_keys); free(col_slot); }
  return jyt_nil();
}

static pthread_once_t jyt_rt_containers_ops_once = PTHREAD_ONCE_INIT;
static void jyt_rt_containers_ops_init(void) {
  jyt_rt_container_ops = &jyt_rt_containers_ops_table;
  jyt_rt_register_shutdown_hook(jyt_mir_drain_const_aggregates, 60);
  jyt_rt_register_shutdown_hook(jyt_shape_registry_shutdown, 70);
  jyt_opt_profile_init_from_env();
}
void jyt_fail_diagnostic(JytValue diagnostic) {
  JytValue level = jyt_json_get_key_borrowed(&diagnostic, "level");
  JytValue message = jyt_json_get_key_borrowed(&diagnostic, "message");
  JytValue span = jyt_json_get_key_borrowed(&diagnostic, "span");
  JytValue file = span.kind == JYT_JSON ? jyt_json_get_key_borrowed(&span, "file") : jyt_nil();
  long line = span.kind == JYT_JSON ? jyt_object_field_int(span, "start_line", 0) : 0;
  long column = span.kind == JYT_JSON ? jyt_object_field_int(span, "start_column", 0) : 0;
  JytBuffer assembled; jyt_buffer_init(&assembled);
  const char *lvl = level.kind == JYT_STRING && jyt_string_value_data(&level) ? jyt_string_value_data(&level) : "error";
  jyt_buffer_append_slice(&assembled, lvl, level.kind == JYT_STRING && jyt_string_value_data(&level) ? jyt_string_value_length(&level) : sizeof("error") - 1);
  jyt_buffer_append(&assembled, ": ");
  JytValue effective_message = message.kind == JYT_STRING && jyt_string_value_data(&message) ? jyt_value_clone(message) : jyt_string("runtime error");
  JytBuffer located = jyt_fail_at_message(effective_message,
    file.kind == JYT_STRING && jyt_string_value_data(&file) ? jyt_string_value_data(&file) : NULL,
    file.kind == JYT_STRING && jyt_string_value_data(&file) ? jyt_string_value_length(&file) : 0, line, column, NULL, 0);
  jyt_buffer_append_slice(&assembled, located.data, located.length); free(located.data); jyt_value_release(effective_message);
  jyt_value_release(file); jyt_value_release(level); jyt_value_release(message); jyt_value_release(span); jyt_value_release(diagnostic);
  jyt_runtime_error_take_range(JYT_FAILURE_USER, assembled.data, assembled.length);
}

#if defined(__GNUC__) || defined(__clang__)
__attribute__((constructor))
#endif
static void jyt_rt_containers_ensure_ops(void) {
  if (__builtin_expect(jyt_rt_container_ops != NULL, 1)) return;
  pthread_once(&jyt_rt_containers_ops_once, jyt_rt_containers_ops_init);
}
