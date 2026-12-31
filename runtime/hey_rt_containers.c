// SPDX-License-Identifier: Apache-2.0
#include "hey_rt_internal.h"

static void hey_rt_containers_ensure_ops(void);

typedef struct HeyShapeEntry {
  char *name;
  unsigned long id;
  size_t name_len;
  unsigned long hash;
  struct HeyShapeEntry *next;
} HeyShapeEntry;

/* Shape interning: append-only list, lock-free probe index; NULL slot = absent (inserts serialized, slots never cleared); saturation falls back to the locked scan */
#define HEY_SHAPE_TABLE_CAP 16384u  /* power of two */

static pthread_mutex_t hey_shape_mutex = PTHREAD_MUTEX_INITIALIZER;
static HeyShapeEntry *hey_shape_registry = NULL;
static unsigned long hey_next_shape_id = 1;
static _Atomic(_Atomic(HeyShapeEntry *) *) hey_shape_table = NULL;

static _Atomic(HeyShapeEntry *) *hey_shape_table_ensure(void) {
  _Atomic(HeyShapeEntry *) *table = atomic_load_explicit(&hey_shape_table, memory_order_acquire);
  if (__builtin_expect(table != NULL, 1)) return table;
  _Atomic(HeyShapeEntry *) *fresh = (_Atomic(HeyShapeEntry *) *)calloc(HEY_SHAPE_TABLE_CAP, sizeof(_Atomic(HeyShapeEntry *)));
  if (!fresh) return NULL;
  _Atomic(HeyShapeEntry *) *expected = NULL;
  if (atomic_compare_exchange_strong_explicit(&hey_shape_table, &expected, fresh, memory_order_acq_rel, memory_order_acquire)) {
    return fresh;
  }
  free(fresh);
  return expected;
}

static unsigned long hey_shape_hash(const char *s, size_t *len_out) {
  /* FNV-1a over the name; also returns the length, used to size the copy and to length-gate the memcmp */
  unsigned long h = 1469598103934665603UL;
  size_t n = 0;
  for (; s[n]; n++) { h ^= (unsigned char)s[n]; h *= 1099511628211UL; }
  if (len_out) *len_out = n;
  return h;
}

static unsigned long hey_shape_table_lookup(const char *name, unsigned long hash, size_t len) {
  _Atomic(HeyShapeEntry *) *table = atomic_load_explicit(&hey_shape_table, memory_order_acquire);
  if (!table) return 0;
  unsigned mask = HEY_SHAPE_TABLE_CAP - 1u;
  unsigned start = (unsigned)hash & mask;
  for (unsigned probe = 0; probe < HEY_SHAPE_TABLE_CAP; probe++) {
    unsigned slot = (start + probe) & mask;
    HeyShapeEntry *entry = atomic_load_explicit(&table[slot], memory_order_acquire);
    if (!entry) return 0;  /* empty slot on probe path => not present */
    if (entry->hash == hash && entry->name_len == len && memcmp(entry->name, name, len) == 0) return entry->id;
  }
  return 0;  /* table saturated without a match (bounded shapes => unreachable) */
}

/* Interned shape names by id, filled under hey_shape_mutex when an id is minted. Records keep only the
 * id (option A), so this is how a record's shape name is answered. Names are never freed while the
 * program runs. */
static const char **hey_shape_names_by_id = NULL;
static size_t hey_shape_names_capacity = 0;

static void hey_shape_names_record(unsigned long id, const char *name) {
  if (id >= hey_shape_names_capacity) {
    size_t next = hey_shape_names_capacity ? hey_shape_names_capacity * 2 : 64;
    while (next <= id) next *= 2;
    const char **grown = (const char **)realloc(hey_shape_names_by_id, next * sizeof(const char *));
    if (!grown) { fprintf(stderr, "hey: out of memory\n"); abort(); }
    for (size_t i = hey_shape_names_capacity; i < next; i++) grown[i] = NULL;
    hey_shape_names_by_id = grown;
    hey_shape_names_capacity = next;
  }
  hey_shape_names_by_id[id] = name;
}

static const char *hey_shape_registry_name(unsigned long id) {
  if (!id) return NULL;
  pthread_mutex_lock(&hey_shape_mutex);
  const char *name = id < hey_shape_names_capacity ? hey_shape_names_by_id[id] : NULL;
  pthread_mutex_unlock(&hey_shape_mutex);
  return name;
}

static unsigned long hey_shape_intern_inner(const char *name, int count_stats) {
  const char *safe = name ? name : "";
  size_t len = 0;
  unsigned long hash = hey_shape_hash(safe, &len);

  /* Fast path: fully lock-free read */
  unsigned long id = hey_shape_table_lookup(safe, hash, len);
  if (id) {
    if (count_stats) hey_alloc_stats_add(&hey_alloc_stats.shape_reuses, 1);
    return id;
  }

  /* Slow path: a genuinely-new shape (or a rare table-full overflow key) */
  hey_rt_containers_ensure_ops();
  pthread_mutex_lock(&hey_shape_mutex);
  /* Re-check the authoritative list: another thread may have published between our lock-free miss and the lock */
  for (HeyShapeEntry *entry = hey_shape_registry; entry; entry = entry->next) {
    if (entry->hash == hash && entry->name_len == len && memcmp(entry->name, safe, len) == 0) {
      unsigned long found = entry->id;
      pthread_mutex_unlock(&hey_shape_mutex);
      if (count_stats) hey_alloc_stats_add(&hey_alloc_stats.shape_reuses, 1);
      return found;
    }
  }
  HeyShapeEntry *entry = (HeyShapeEntry *)malloc(sizeof(HeyShapeEntry));
  if (!entry) { fprintf(stderr, "hey: out of memory\n"); abort(); }
  entry->name = (char *)malloc(len + 1);
  if (!entry->name) { fprintf(stderr, "hey: out of memory\n"); abort(); }
  memcpy(entry->name, safe, len);
  entry->name[len] = '\0';
  entry->name_len = len;
  entry->hash = hash;
  entry->id = hey_next_shape_id++;
  hey_shape_names_record(entry->id, entry->name);
  entry->next = hey_shape_registry;
  hey_shape_registry = entry;
  id = entry->id;
  /* Publish at the first empty probe slot; the release store pairs with readers' acquire so they also see entry->{name,id,hash,len} */
  {
    _Atomic(HeyShapeEntry *) *table = hey_shape_table_ensure();
    if (table) {
      unsigned mask = HEY_SHAPE_TABLE_CAP - 1u;
      unsigned start = (unsigned)hash & mask;
      for (unsigned probe = 0; probe < HEY_SHAPE_TABLE_CAP; probe++) {
        unsigned slot = (start + probe) & mask;
        if (atomic_load_explicit(&table[slot], memory_order_relaxed) == NULL) {
          atomic_store_explicit(&table[slot], entry, memory_order_release);
          break;
        }
      }
    }
    /* Saturated table: the entry still lives in the authoritative list, so reads stay correct via the locked re-check (just not lock-free) */
  }
  pthread_mutex_unlock(&hey_shape_mutex);
  if (count_stats) hey_alloc_stats_add(&hey_alloc_stats.shape_interns, 1);
  return id;
}

static unsigned long hey_shape_intern(const char *name) {
  return hey_shape_intern_inner(name, 1);
}

/* Lock-free transition caches for monotonic uint32_t record shape_ids:
 * 1) (parent_shape_id, static_key_ptr) -> child_shape_id
 * 2) (shaped_keys_ptr, count)          -> shape_id
 * Canonical IDs are minted via hey_shape_intern_inner so identical key sequences across
 * separate compilation units always receive the exact same shape_id and match shape(v). */
#define HEY_SHAPE_MAX_CACHED_ID 0x3fffffffu
#define HEY_SHAPE_PTR_TRANS_CAP 16384u
#define HEY_SHAPED_KEYS_CAP     1024u

typedef struct {
  _Atomic uintptr_t key_ptr;
  _Atomic uint64_t ids; /* (parent_id << 32) | child_id; 0 while unpublished */
} HeyShapePtrTransSlot;

typedef struct {
  _Atomic uintptr_t keys_ptr;
  _Atomic uint64_t count_and_id; /* (count << 32) | shape_id; 0 while unpublished */
} HeyShapedKeysSlot;

static _Atomic uint32_t hey_cached_empty_shape_id = 0;
static _Atomic(HeyShapePtrTransSlot *) hey_shape_ptr_trans_table = NULL;
static _Atomic(HeyShapedKeysSlot *) hey_shaped_keys_table = NULL;

static HeyShapePtrTransSlot *hey_shape_ptr_trans_ensure(void) {
  HeyShapePtrTransSlot *table = atomic_load_explicit(&hey_shape_ptr_trans_table, memory_order_acquire);
  if (__builtin_expect(table != NULL, 1)) return table;
  HeyShapePtrTransSlot *fresh = (HeyShapePtrTransSlot *)calloc(HEY_SHAPE_PTR_TRANS_CAP, sizeof(HeyShapePtrTransSlot));
  if (!fresh) return NULL;
  HeyShapePtrTransSlot *expected = NULL;
  if (atomic_compare_exchange_strong_explicit(&hey_shape_ptr_trans_table, &expected, fresh, memory_order_acq_rel, memory_order_acquire)) {
    return fresh;
  }
  free(fresh);
  return expected;
}

static HeyShapedKeysSlot *hey_shaped_keys_ensure(void) {
  HeyShapedKeysSlot *table = atomic_load_explicit(&hey_shaped_keys_table, memory_order_acquire);
  if (__builtin_expect(table != NULL, 1)) return table;
  HeyShapedKeysSlot *fresh = (HeyShapedKeysSlot *)calloc(HEY_SHAPED_KEYS_CAP, sizeof(HeyShapedKeysSlot));
  if (!fresh) return NULL;
  HeyShapedKeysSlot *expected = NULL;
  if (atomic_compare_exchange_strong_explicit(&hey_shaped_keys_table, &expected, fresh, memory_order_acq_rel, memory_order_acquire)) {
    return fresh;
  }
  free(fresh);
  return expected;
}

HEY_RT_INTERNAL uint32_t hey_empty_object_shape_id(void) {
  uint32_t id = atomic_load_explicit(&hey_cached_empty_shape_id, memory_order_relaxed);
  if (__builtin_expect(id != 0, 1)) return id;
  unsigned long minted = hey_shape_intern_inner("{}", 0);
  id = (minted > 0 && minted <= HEY_SHAPE_MAX_CACHED_ID) ? (uint32_t)minted : 0u;
  atomic_store_explicit(&hey_cached_empty_shape_id, id, memory_order_relaxed);
  return id;
}

static inline unsigned hey_shape_ptr_trans_hash(uint32_t parent_id, const char *key) {
  uintptr_t k = (uintptr_t)key;
  uint64_t mix = ((uint64_t)parent_id * 0x9e3779b97f4a7c15ULL) ^ ((uint64_t)k >> 3) ^ ((uint64_t)k * 0xbf58476d1ce4e5b9ULL);
  return (unsigned)(mix ^ (mix >> 32));
}

static inline uint32_t hey_shape_ptr_trans_lookup(uint32_t parent_id, const char *key) {
  HeyShapePtrTransSlot *table = atomic_load_explicit(&hey_shape_ptr_trans_table, memory_order_acquire);
  if (__builtin_expect(!table, 0)) return 0;
  unsigned mask = HEY_SHAPE_PTR_TRANS_CAP - 1u;
  unsigned start = hey_shape_ptr_trans_hash(parent_id, key) & mask;
  uintptr_t want_key = (uintptr_t)key;
  for (unsigned probe = 0; probe < 8u; probe++) {
    HeyShapePtrTransSlot *slot = &table[(start + probe) & mask];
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

__attribute__((noinline)) static uint32_t hey_shape_transition_slow(uint32_t parent_id, const char *key, size_t key_len, int is_static_ptr) {
  if (!parent_id || parent_id > HEY_SHAPE_MAX_CACHED_ID || !key) return 0;
  if (key_len > 0 && memchr(key, '\0', key_len) != NULL) return 0;
  const char *parent_name = hey_shape_registry_name(parent_id);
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
  unsigned long minted = hey_shape_intern_inner(buf, 0);
  free(buf);
  if (!minted || minted > HEY_SHAPE_MAX_CACHED_ID) return 0;
  uint32_t child_id = (uint32_t)minted;

  if (is_static_ptr) {
    HeyShapePtrTransSlot *table = hey_shape_ptr_trans_ensure();
    if (table) {
      unsigned mask = HEY_SHAPE_PTR_TRANS_CAP - 1u;
      unsigned start = hey_shape_ptr_trans_hash(parent_id, key) & mask;
      uintptr_t want_key = (uintptr_t)key;
      uint64_t packed = ((uint64_t)parent_id << 32) | (uint64_t)child_id;
      for (unsigned probe = 0; probe < 8u; probe++) {
        HeyShapePtrTransSlot *slot = &table[(start + probe) & mask];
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

static inline uint32_t hey_shape_transition_range(uint32_t parent_id, const char *key, size_t key_len, int is_static_ptr) {
  if (!parent_id || !key) return 0;
  if (is_static_ptr) {
    uint32_t hit = hey_shape_ptr_trans_lookup(parent_id, key);
    if (__builtin_expect(hit != 0, 1)) return hit;
  }
  return hey_shape_transition_slow(parent_id, key, key_len, is_static_ptr);
}

__attribute__((noinline)) static uint32_t hey_shaped_keys_shape_id_slow(const char *const *keys, uint32_t count) {
  HeyShapedKeysSlot *table = hey_shaped_keys_ensure();
  unsigned mask = HEY_SHAPED_KEYS_CAP - 1u;
  uintptr_t kptr = (uintptr_t)keys;
  unsigned start = (unsigned)(((uint64_t)kptr >> 3) ^ ((uint64_t)count * 0x9e3779b9u)) & mask;
  if (table) {
    for (unsigned probe = 1u; probe < 8u; probe++) {
      HeyShapedKeysSlot *slot = &table[(start + probe) & mask];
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
  uint32_t id = hey_empty_object_shape_id();
  for (uint32_t i = 0; i < count && id != 0; i++) {
    const char *k = keys[i] ? keys[i] : "";
    id = hey_shape_transition_range(id, k, strlen(k), 1);
  }
  if (!id) return 0;
  if (table) {
    uint64_t packed = ((uint64_t)count << 32) | (uint64_t)id;
    for (unsigned probe = 0; probe < 8u; probe++) {
      HeyShapedKeysSlot *slot = &table[(start + probe) & mask];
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

static inline uint32_t hey_shaped_keys_shape_id(const char *const *keys, uint32_t count) {
  if (__builtin_expect(!keys || count == 0, 0)) return hey_empty_object_shape_id();
  HeyShapedKeysSlot *table = atomic_load_explicit(&hey_shaped_keys_table, memory_order_acquire);
  if (__builtin_expect(table != NULL, 1)) {
    unsigned mask = HEY_SHAPED_KEYS_CAP - 1u;
    uintptr_t kptr = (uintptr_t)keys;
    unsigned start = (unsigned)(((uint64_t)kptr >> 3) ^ ((uint64_t)count * 0x9e3779b9u)) & mask;
    HeyShapedKeysSlot *slot = &table[start];
    uint64_t packed = atomic_load_explicit(&slot->count_and_id, memory_order_acquire);
    if (__builtin_expect(packed != 0 && (uint32_t)(packed >> 32) == count &&
                         atomic_load_explicit(&slot->keys_ptr, memory_order_relaxed) == kptr, 1)) {
      return (uint32_t)packed;
    }
  }
  return hey_shaped_keys_shape_id_slow(keys, count);
}

HEY_RT_INTERNAL void hey_shape_registry_shutdown(void) {
  pthread_mutex_lock(&hey_shape_mutex);
  _Atomic(HeyShapeEntry *) *st = atomic_exchange_explicit(&hey_shape_table, NULL, memory_order_acq_rel);
  free(st);
  HeyShapePtrTransSlot *pt = atomic_exchange_explicit(&hey_shape_ptr_trans_table, NULL, memory_order_acq_rel);
  free(pt);
  HeyShapedKeysSlot *kt = atomic_exchange_explicit(&hey_shaped_keys_table, NULL, memory_order_acq_rel);
  free(kt);
  atomic_store_explicit(&hey_cached_empty_shape_id, 0, memory_order_relaxed);
  HeyShapeEntry *entry = hey_shape_registry;
  while (entry) {
    HeyShapeEntry *next = entry->next;
    free(entry->name);
    free(entry);
    entry = next;
  }
  hey_shape_registry = NULL;
  free(hey_shape_names_by_id);
  hey_shape_names_by_id = NULL;
  hey_shape_names_capacity = 0;
  hey_next_shape_id = 1;
  pthread_mutex_unlock(&hey_shape_mutex);
}

/* Shape names escape separators, backslashes and control bytes, so the intern
 * identity covers complete keys without confusing one key with several. Plain
 * identifier shapes retain their existing human-readable names. */
static char *hey_json_object_shape_name(HeyJsonObject *object) {
  size_t needed = 3;
  HEY_JSON_FOREACH_KV(entry_key, entry_value, object) {
    (void)entry_key; (void)entry_value;
    size_t length = hey_json_key_length_at(object, entry_key__i);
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
  HEY_JSON_FOREACH_KV(entry_key, entry_value, object) {
    (void)entry_value;
    if (!first) out[offset++] = ',';
    first = 0;
    size_t length = hey_json_key_length_at(object, entry_key__i);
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

static const char *hey_shape_registry_name(unsigned long id);

static void hey_json_object_refresh_shape(HeyJsonObject *object) {
  if (!object) return;
  /* Only the id is kept; the name lives once, in the intern registry (hey_shape_registry_name). */
  char *name = hey_json_object_shape_name(object);
  object->shape_id = (uint32_t)hey_shape_intern(name);
  free(name);
}

/* Lazy shape derivation: invalidate (shape_id = 0) rather than refresh; ids start at 1, so 0 is an unambiguous uncomputed sentinel */
static void hey_json_object_invalidate_shape(HeyJsonObject *object) {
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
 * Deletes never mutate in place: hey_json_delete[_key] rebuild a fresh object by
 * re-appending every surviving key in order, so the index never has to handle
 * removal or slot compaction -- entries only ever grow or update-in-place. That
 * makes the entry positions stored in the index permanently stable. */

/* Switch threshold. Below this a map stays a linear association list. Chosen at
 * 16: linear strcmp over a contiguous <16-entry array beats hashing (no
 * allocation, one cache line or two, and the common 2-6 key object never pays
 * for an index); at 16+ the O(n) per-op search is what turns map build/lookup
 * quadratic, so that is where hashing starts to win. */
#define HEY_JSON_INDEX_THRESHOLD 16u

struct HeyJsonHashIndex {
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

static inline uint64_t hey_wy_mix(uint64_t a, uint64_t b) {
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

static inline uint64_t hey_json_key_hash_raw(const char *key, size_t length) {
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
    return hey_wy_mix(a ^ 0xa0761d6478bd642fULL, b ^ (uint64_t)length ^ 0xe7037ed1a0b428dbULL);
  }
  uint64_t seed = 0xa0761d6478bd642fULL ^ (uint64_t)length;
  size_t i = length;
  while (i > 16u) {
    uint64_t w0 = 0, w1 = 0;
    memcpy(&w0, p, 8);
    memcpy(&w1, p + 8, 8);
    seed = hey_wy_mix(w0 ^ seed, w1 ^ 0xe7037ed1a0b428dbULL);
    p += 16;
    i -= 16;
  }
  memcpy(&a, p + i - 16u, 8);
  memcpy(&b, p + i - 8u, 8);
  return hey_wy_mix(a ^ seed, b ^ 0x8ebc6af09c88c6e3ULL);
}

static inline uint32_t hey_json_key_hash30(const char *key, size_t length) {
  uint64_t h = hey_json_key_hash_raw(key, length);
  return ((uint32_t)h ^ (uint32_t)(h >> 32)) & 0x3fffffffu;
}

static inline uint64_t hey_json_hash_expand(uint32_t h30) {
  return hey_wy_mix((uint64_t)h30 ^ 0xa0761d6478bd642fULL, 0xe7037ed1a0b428dbULL);
}

static inline uint64_t hey_json_key_hash(const char *key, size_t length) {
  return hey_json_hash_expand(hey_json_key_hash30(key, length));
}

static inline uint64_t hey_json_key_hash_sds(const char *sds, size_t length) {
  if (__builtin_expect(sds != NULL && ((uintptr_t)sds & 15u) == 0u && !hey_raw_string_is_shared_short(sds), 1)) {
    HeyStringBacking *hdr = (HeyStringBacking *)(void *)sds - 1;
    if (__builtin_expect(hdr->base == sds && hdr->length == length, 1)) {
      uint32_t h30 = 0;
      if (hey_string_backing_cached_hash(hdr, &h30)) return hey_json_hash_expand(h30);
      h30 = hey_json_key_hash30(sds, length);
      hey_string_backing_store_hash(hdr, h30);
      return hey_json_hash_expand(h30);
    }
  }
  return hey_json_key_hash(sds, length);
}

static inline uint64_t hey_json_key_hash_str(const HeyStr *s, const char *kdata, size_t klen) {
  if (!hey_str_is_short(s) && hey_str_class(s) == HEY_STR_OWNED) {
    return hey_json_key_hash_sds(kdata, klen);
  }
  return hey_json_key_hash(kdata, klen);
}

static void hey_json_index_free_for(HeyJsonObject *object, HeyJsonHashIndex *index) {
  if (!index) return;
  if (object && (object->in_region & HEY_JSON_OBJ_REGION_INDEX)) {
    object->in_region &= (unsigned char)~HEY_JSON_OBJ_REGION_INDEX;
    return;
  }
  free(index->slots);
  free(index);
}

#define HEY_JSON_SLOT_TAG(hash) ((hash) & 0xffffffff00000000ULL)
#define HEY_JSON_SLOT_ENTRY(slot) ((size_t)((slot) & 0xffffffffULL))

/* Place entry `entry_index` (key known ABSENT) into `slots` by linear probing: the low hash bits pick the
 * position, the high bits are kept in the slot as its tag. */
static void hey_json_index_place(HeyJsonHashIndex *index, HeyJsonObject *object, size_t entry_index) {
  HeyJsonPair *entries = object->entries;
  size_t klen = hey_json_key_length_at(object, (uint32_t)entry_index);
  uint64_t hash = object->keys_borrowed ? hey_json_key_hash(entries[entry_index].key, klen)
                                        : hey_json_key_hash_sds(entries[entry_index].key, klen);
  size_t pos = (size_t)hash & index->mask;
  while (index->slots[pos] != 0) pos = (pos + 1) & index->mask;
  index->slots[pos] = HEY_JSON_SLOT_TAG(hash) | (uint64_t)(entry_index + 1);
}

/* Allocate slots sized so `count` entries fit under a ~0.7 load factor, then
 * fill from `entries[0..count)` in order. capacity is the next power of two
 * >= count / 0.7, and never below 32. */
static int hey_json_index_alloc(HeyJsonHashIndex *index, HeyJsonObject *object, size_t count, int use_region) {
  HeyJsonPair *entries = object->entries;
  size_t want = (count * 10u) / 7u + 1u;
  size_t cap = 32u;
  while (cap < want) cap <<= 1u;
  uint64_t *slots = NULL;
  if (use_region) {
    slots = (uint64_t *)hey_region_carve_aux_for(object, cap * sizeof(uint64_t));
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
    if (entries[i].key) { hey_json_index_place(index, object, i); index->used++; }
  }
  return 1;
}

/* Build the index for `object` from its current entries. No-op if one already
 * exists, or for exact nodes (which never reach this). On allocation failure the
 * index stays NULL and callers transparently fall back to the linear scan. */
static void hey_json_index_build(HeyJsonObject *object) {
  if (object->index || object->count == 0) return;
  if (object->in_region & HEY_JSON_OBJ_REGION_HEADER) {
    HeyJsonHashIndex *ridx = (HeyJsonHashIndex *)hey_region_carve_aux_for(object, sizeof(HeyJsonHashIndex));
    if (ridx) {
      memset(ridx, 0, sizeof(HeyJsonHashIndex));
      if (hey_json_index_alloc(ridx, object, object->count, 1)) {
        object->index = ridx;
        object->in_region |= HEY_JSON_OBJ_REGION_INDEX;
        if (hey_alloc_stats_enabled) hey_alloc_shard_bump(hey_alloc_shard_local(), HEY_SHARD_JSON_INDEX_BUILDS, 1);
        return;
      }
    }
  }
  HeyJsonHashIndex *index = (HeyJsonHashIndex *)calloc(1, sizeof(HeyJsonHashIndex));
  if (!index) return;
  if (!hey_json_index_alloc(index, object, object->count, 0)) { free(index); return; }
  object->index = index;
  object->in_region &= (unsigned char)~HEY_JSON_OBJ_REGION_INDEX;
  if (hey_alloc_stats_enabled) hey_alloc_shard_bump(hey_alloc_shard_local(), HEY_SHARD_JSON_INDEX_BUILDS, 1);
}

/* Gives COPY an index equal to SOURCE_INDEX, for a copy whose entries sit at the same positions as the
 * source's. On allocation failure the copy keeps no index and lookups build one when needed. */
HEY_RT_INTERNAL void hey_json_index_copy_into(HeyJsonObject *copy, const HeyJsonHashIndex *source_index) {
  size_t slot_bytes = source_index->capacity * sizeof(uint64_t);
  if (copy->in_region & HEY_JSON_OBJ_REGION_HEADER) {
    HeyJsonHashIndex *ridx = (HeyJsonHashIndex *)hey_region_carve_aux_for(copy, sizeof(HeyJsonHashIndex));
    uint64_t *rslots = ridx ? (uint64_t *)hey_region_carve_aux_for(copy, slot_bytes) : NULL;
    if (ridx && rslots) {
      memset(ridx, 0, sizeof(HeyJsonHashIndex));
      memcpy(rslots, source_index->slots, slot_bytes);
      ridx->capacity = source_index->capacity;
      ridx->mask = source_index->mask;
      ridx->used = source_index->used;
      ridx->slots = rslots;
      copy->index = ridx;
      copy->in_region |= HEY_JSON_OBJ_REGION_INDEX;
      if (hey_alloc_stats_enabled) hey_alloc_shard_bump(hey_alloc_shard_local(), HEY_SHARD_JSON_INDEX_COPIES, 1);
      return;
    }
  }
  HeyJsonHashIndex *index = (HeyJsonHashIndex *)calloc(1, sizeof(HeyJsonHashIndex));
  if (!index) return;
  uint64_t *slots = (uint64_t *)malloc(slot_bytes);
  if (!slots) { free(index); return; }
  memcpy(slots, source_index->slots, slot_bytes);
  index->capacity = source_index->capacity;
  index->mask = source_index->mask;
  index->used = source_index->used;
  index->slots = slots;
  copy->index = index;
  copy->in_region &= (unsigned char)~HEY_JSON_OBJ_REGION_INDEX;
  if (hey_alloc_stats_enabled) hey_alloc_shard_bump(hey_alloc_shard_local(), HEY_SHARD_JSON_INDEX_COPIES, 1);
}

/* Grow + rehash so a fresh append keeps load factor under ~0.7. */
static int hey_json_index_grow(HeyJsonObject *object) {
  HeyJsonHashIndex *index = object->index;
  size_t new_cap = index->capacity << 1u;
  uint64_t *slots = NULL;
  if (object->in_region & HEY_JSON_OBJ_REGION_INDEX) {
    slots = (uint64_t *)hey_region_carve_aux_for(object, new_cap * sizeof(uint64_t));
    if (slots) memset(slots, 0, new_cap * sizeof(uint64_t));
    else return 0; /* caller rebuilds on heap via hey_json_index_free_for + next lookup */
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
    if (object->entries[i].key) { hey_json_index_place(index, object, i); index->used++; }
  }
  return 1;
}

/* Record a newly appended entry (at entries[entry_index]) in the index. */
static void hey_json_index_add(HeyJsonObject *object, size_t entry_index) {
  HeyJsonHashIndex *index = object->index;
  if (!index) return;
  if ((index->used + 1u) * 10u >= index->capacity * 7u) {
    if (!hey_json_index_grow(object)) { hey_json_index_free_for(object, index); object->index = NULL; return; }
  }
  hey_json_index_place(index, object, entry_index);
  index->used++;
}

/* O(1) hashed lookup. Returns the entry pointer or NULL. */
static HeyJsonPair *hey_json_index_lookup(HeyJsonObject *object, const char *key, size_t length) {
  HeyJsonHashIndex *index = object->index;
  size_t last = __atomic_load_n(&index->last_hit, __ATOMIC_RELAXED);
  if (last && last <= object->count) {
    HeyJsonPair *pair = &object->entries[last - 1u];
    if (pair->key && hey_json_key_equal_range(pair->key, hey_json_pair_key_length(object, pair), key, length)) return pair;
  }
  uint64_t hash = hey_json_key_hash(key, length);
  uint64_t tag = HEY_JSON_SLOT_TAG(hash);
  size_t pos = (size_t)hash & index->mask;
  for (;;) {
    uint64_t slot = index->slots[pos];
    if (slot == 0) return NULL;
    if ((slot & 0xffffffff00000000ULL) == tag) {
      size_t entry = HEY_JSON_SLOT_ENTRY(slot);
      HeyJsonPair *pair = &object->entries[entry - 1u];
      if (pair->key && hey_json_key_equal_range(pair->key, hey_json_pair_key_length(object, pair), key, length)) {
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
 * says so (hey_json_object_in_region, hey_json_array_in_region, hey_string_backing_in_region). Everything
 * allocated later for such an object (grown entries, a hash index, an adopted buffer) comes from malloc and
 * is freed as usual. Reference counting is unchanged: the one difference is that an object whose count
 * reaches zero calls hey_region_object_died where it would have called free on its header block.
 *
 * WHY THIS IS ALWAYS SAFE: region->held counts the objects carved from the region that are still alive,
 * plus one for the open scope. hey_region_pop gives up the scope's hold, hey_region_object_died gives up an
 * object's hold, and the region's chunks are returned only when held reaches zero. Reference counting
 * already guarantees an object dies only after its last reference is gone, so no reference into a chunk can
 * exist when the chunk is reused. MIR's region facts only choose WHERE regions are pushed; a wrong fact can
 * keep a region alive longer (counted in hey_region_stat_outlived), never make memory unsafe.
 *
 * Carving happens only on the thread whose active region it is, and only while it is active, so a region's
 * chunk list is never touched by two threads. Objects may die on any thread: held is atomic, and an object
 * finds its region through the chunk it lies in (chunks are aligned to HEY_REGION_CHUNK_BYTES and every
 * header block starts inside the first HEY_REGION_CHUNK_BYTES of its chunk). */

/* Exact sizing, for every path that KNOWS the final size at the call and therefore does not want
 * the doubling rule. This comment said "used only by clone" until 2026-09-25 and that was false in
 * a load-bearing way: hey_llvm_json_object_literal_seed_value calls it with a COMPILED OBJECT
 * LITERAL's exact key count, so a compiled record never takes hey_json_object_reserve's ladder at
 * all. Reading the false version is what let the small-object inline-entries commit describe the
 * old cost as "HEY_JSON_OBJECT_MIN_CAPACITY rounded up to 4 pairs even for a 2-key record" -- true
 * of the interpreter, wrong for every compiled program, and it inverts the conclusion. The callers,
 * all of which pass a known size: the LLVM literal seed, hey_json_object_clone (count + 1),
 * hey_value_copy_isolated (count + 1), and hey_json_delete.
 */
HEY_RT_INTERNAL void hey_json_object_reserve_exact(HeyJsonObject *object, size_t needed) {
  HEY_RC_ASSERT_LIVE("json_object", "hey_json_object_reserve_exact", object);
  hey_json_object_unshape(object);
  if (object->capacity >= needed) return;
  if (needed > HEY_JSON_OBJECT_MAX_CAPACITY) { fprintf(stderr, "hey: a record cannot hold more than %zu keys\n", HEY_JSON_OBJECT_MAX_CAPACITY); abort(); }
  HeyJsonPair *grown = hey_json_object_grow_entries(object, needed);
  object->entries = grown;
  object->capacity = needed;
}

static _Thread_local HeyValue hey_flat_tls_scratch[8];
static _Thread_local unsigned int hey_flat_tls_scratch_idx = 0;

HEY_RT_INTERNAL HeyValue *hey_flat_tls_scratch_next(void) {
  unsigned int idx = hey_flat_tls_scratch_idx++ & 7u;
  return &hey_flat_tls_scratch[idx];
}

static _Atomic uint32_t hey_flat_layout_id_counter = 1u;

static inline void hey_flat_desc_ensure_ids(HeyFlatRecordDesc *desc) {
  if (__builtin_expect(__atomic_load_n(&desc->layout_id, __ATOMIC_ACQUIRE) != 0u &&
                       __atomic_load_n(&desc->shape_id, __ATOMIC_ACQUIRE) != 0u, 1)) {
    return;
  }
  uint32_t sid = __atomic_load_n(&desc->shape_id, __ATOMIC_ACQUIRE);
  if (sid == 0u) {
    sid = hey_shaped_keys_shape_id(desc->keys, desc->count);
    __atomic_store_n(&desc->shape_id, sid, __ATOMIC_RELEASE);
  }
  uint32_t lid = __atomic_load_n(&desc->layout_id, __ATOMIC_ACQUIRE);
  if (lid == 0u) {
    uint32_t fresh = atomic_fetch_add_explicit(&hey_flat_layout_id_counter, 1u, memory_order_relaxed);
    uint32_t expected = 0u;
    (void)__atomic_compare_exchange_n(&desc->layout_id, &expected, fresh, 0, __ATOMIC_RELEASE, __ATOMIC_ACQUIRE);
  }
}

static HeyJsonObject *hey_json_flat_clone(HeyJsonObject *object) {
  const HeyFlatRecordDesc *desc = hey_json_flat_desc(object);
  size_t bytes = (size_t)desc->total_bytes;
  HeyJsonObject *copy = (HeyJsonObject *)hey_region_carve_object(bytes);
  uint32_t region_flag = copy ? HEY_JSON_SHAPED_REGION_FLAG : 0u;
  if (!copy) {
    copy = (HeyJsonObject *)hey_small_take(bytes);
    hey_alloc_note_xmalloc(bytes);
  }
  memcpy(copy, object, bytes);
  copy->refs = 1u;
  copy->capacity = (uint32_t)object->count | HEY_JSON_FLAT_FLAG | region_flag;
  if ((desc->flags & 1u) != 0u) {
    for (uint32_t i = 0; i < object->count; i++) {
      if (desc->slot_kinds[i] == HEY_FLAT_SLOT_VALUE) {
        HeyValue *dst_v = (HeyValue *)(void *)((unsigned char *)copy + desc->offsets[i]);
        *dst_v = hey_value_for_storage(hey_value_clone(*dst_v));
      }
    }
  }
  return copy;
}

HEY_RT_INTERNAL HeyJsonPair *hey_json_find_pair_range(HeyJsonObject *object, const char *key, size_t length) {
  if (!object || !key) return NULL;
  uint32_t refs = __atomic_load_n(&object->refs, __ATOMIC_ACQUIRE);
  int shared_or_immortal = (refs >= HEY_IMMORTAL_REFS32) || ((refs & HEY_RC_SHARED_ATOMIC_BIT32) != 0u);
  /* Readers use hey_json_find_value; only a writer, which needs the pair, reaches here with a shaped/flat record. */
  if (shared_or_immortal) {
    if (__builtin_expect(hey_json_object_is_shaped(object) || hey_json_object_is_flat(object), 0)) {
      hey_runtime_error("internal: hey_json_find_pair_range called on shared shaped record");
      return NULL;
    }
  } else {
    hey_json_object_unshape(object);
  }
  /* Perf-B: past the threshold, use (building if needed) the O(1) hash index so
   * neither get() nor set_take()'s duplicate check stays O(n). Shared-atomic/immortal maps
   * pre-seal their index before publish, so readers never mutate object->index. */
  if (!object->index && object->count >= HEY_JSON_INDEX_THRESHOLD && !shared_or_immortal) hey_json_index_build(object);
  if (object->index) return hey_json_index_lookup(object, key, length);
  HEY_JSON_FOREACH(pair, object) {
    /* Compiled keys are mergeable constants, so a read usually passes the very pointer the literal stored. */
    if (pair->key && hey_json_key_equal_range(pair->key, hey_json_pair_key_length(object, pair), key, length)) return pair;
  }
  return NULL;
}

static void hey_json_object_set_take_keyed(HeyJsonObject *object, const char *key, size_t length, HeyValue value, int borrow) {
  value = hey_value_for_storage(value);
  /* I5 (a): the receiver must be live at an in-place store and the stored child must not be the receiver (I5 acyclicity, O(1)) */
  HEY_RC_ASSERT_LIVE("json_object", "hey_json_object_set_take", object);
  hey_rc_assert_acyclic(object, value, "hey_json_object_set_take");
  if (hey_json_object_is_flat(object)) {
    int slot = hey_json_flat_find_slot_range(object, key, length);
    if (slot >= 0 && hey_json_flat_slot_try_write(object, (uint32_t)slot, value)) {
      return;
    }
    hey_json_object_unshape(object);
  }
  HeyValue *existing = hey_json_find_value_range(object, key, length);
  if (existing) {
    /* DUPLICATE KEY: overwrite in place so the key keeps its ORIGINAL insertion position -- observable on the JSON round-trip, and pinned */
    HeyValue old = *existing;
    *existing = value;
    hey_value_release(old);
    return;
  }
  void *field_slots[] = {&value};
  HeyFrameCleanup field_frame;
  hey_frame_cleanup_push(&field_frame, field_slots, "V", 1);
  uint32_t prev_shape = object->shape_id;
  hey_json_object_unshape(object);
  /* BORROW: 0 copies the key, 1 borrows a static key (only while every key is borrowed and NUL-free), 2 retains an SDS key. */
  if (borrow == 1 && ((object->count && !object->keys_borrowed) || (length > 0 && memchr(key, '\0', length) != NULL))) borrow = 0;
  if (borrow != 1) hey_json_object_promote_borrowed_keys(object);
  hey_json_object_reserve(object, object->count + 1);
  HeyJsonPair *pair = &object->entries[object->count++];
  if (borrow == 2) hey_sds_retain(key);
  pair->key = borrow ? (char *)key : hey_json_key_copy_range(key, length);
  object->keys_borrowed = (unsigned char)(borrow == 1);
  pair->value = value;
  value = hey_nil(); /* The collection now owns the field. */
  /* Perf-B: keep the index in step with the append. If it already exists, add
   * the one new slot (O(1) amortized); otherwise build it once we've crossed the
   * threshold. reserve() may have realloc'd entries, but the index stores
   * positions, not pointers, so it stays valid. */
  if (object->index) hey_json_index_add(object, object->count - 1);
  else if (object->count >= HEY_JSON_INDEX_THRESHOLD) hey_json_index_build(object);
  /* Deterministic shape transition for static borrowed keys; dynamic mutations fall back to dictionary mode (shape_id = 0). */
  if (borrow == 1 && prev_shape != 0) {
    object->shape_id = hey_shape_transition_range(prev_shape, key, length, 1);
  } else {
    hey_json_object_invalidate_shape(object);
  }
  hey_frame_cleanup_pop(&field_frame);
}

HEY_RT_INTERNAL void hey_json_object_set_take(HeyJsonObject *object, const char *key, HeyValue value) {
  hey_json_object_set_take_keyed(object, key, strlen(key), value, 0);
}

HEY_RT_INTERNAL void hey_json_object_set_take_range(HeyJsonObject *object, const char *key, size_t length, HeyValue value) {
  hey_json_object_set_take_keyed(object, key, length, value, 0);
}

HEY_RT_INTERNAL void hey_json_object_set_take_static(HeyJsonObject *object, const char *key, HeyValue value) {
  hey_json_object_set_take_keyed(object, key, strlen(key), value, 1);
}

/* KEY is an SDS String from compiled code: the map shares it by refcount; NULL is the empty String. */
HEY_RT_INTERNAL void hey_json_object_set_take_sds(HeyJsonObject *object, const char *key, HeyValue value) {
  if (!key) key = hey_short_string_text[0];
  hey_json_object_set_take_keyed(object, key, hey_sds_length(key), value, 2);
}

/* Copy one value from a live source map without recopying its immutable key.
 * Source and destination own separate field credits; static schema/shape keys
 * remain borrowed, while ordinary counted SDS keys acquire a reference. The
 * caller keeps SOURCE alive through the store. No values are deep-shared. */
static void hey_json_object_copy_entry(HeyJsonObject *destination,
                                      HeyJsonObject *source, uint32_t index) {
  const char *key = hey_json_key_at(source, index);
  HeyValue tmp;
  HeyValue value = hey_value_clone(*hey_json_value_at_into(source, index, &tmp));
  if (hey_json_object_is_shaped(source) || hey_json_object_is_flat(source) || source->keys_borrowed)
    hey_json_object_set_take_static(destination, key, value);
  else
    hey_json_object_set_take_sds(destination, key, value);
}

typedef struct HeyContainerDropQueue {
  int active;
  HeyValue *items;
  size_t len;
  size_t cap;
  HeyValue inline_buf[64];
} HeyContainerDropQueue;

static _Thread_local HeyContainerDropQueue hey_container_drop_q = {0};

static inline void hey_container_drop_child(HeyValue v) {
  if (v.kind == HEY_INT || v.kind == HEY_BOOL || v.kind == HEY_NIL || v.kind == HEY_FLOAT) return;
  if ((v.kind == HEY_JSON || v.kind == HEY_ARRAY) && hey_container_drop_q.active) {
    if (hey_container_drop_q.len == hey_container_drop_q.cap) {
      size_t next_cap = hey_container_drop_q.cap ? hey_container_drop_q.cap * 2u : 128u;
      HeyValue *next_items = NULL;
      if (hey_container_drop_q.items == hey_container_drop_q.inline_buf) {
        next_items = (HeyValue *)malloc(next_cap * sizeof(HeyValue));
        if (next_items) memcpy(next_items, hey_container_drop_q.inline_buf, hey_container_drop_q.len * sizeof(HeyValue));
      } else {
        next_items = (HeyValue *)realloc(hey_container_drop_q.items, next_cap * sizeof(HeyValue));
      }
      if (!next_items) hey_runtime_fail(HEY_FAILURE_NATIVE, "out of memory while releasing deep container");
      hey_container_drop_q.items = next_items;
      hey_container_drop_q.cap = next_cap;
    }
    hey_container_drop_q.items[hey_container_drop_q.len++] = v;
    return;
  }
  hey_value_release(v);
}

static void hey_json_object_destroy_shallow(HeyJsonObject *object);
static void hey_json_array_destroy_shallow(HeyJsonArray *array);

static inline int hey_json_object_dec_ref(HeyJsonObject *object) {
  if (!object) return 0;
  /* I5 (a): CHOKEPOINT 3/6 -- death. A shared release is normal under copy-on-write; the LIVE assert
   * catches a release of a header that is already dead. */
  HEY_RC_ASSERT_LIVE("json_object", "hey_json_object_release", object);
  uint32_t refs = __atomic_load_n(&object->refs, __ATOMIC_ACQUIRE);
  if (refs >= HEY_IMMORTAL_REFS32) return 0;
  if (refs & HEY_RC_SHARED_ATOMIC_BIT32) {
    uint32_t prev = __atomic_fetch_sub(&object->refs, 1u, __ATOMIC_ACQ_REL);
    if ((prev & ~HEY_RC_SHARED_ATOMIC_BIT32) > 1u) return 0;
  } else {
    while (refs > 1u) {
      if (__atomic_compare_exchange_n(&object->refs, &refs, refs - 1u, 1, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return 0;
    }
  }
  return 1;
}

static inline int hey_json_array_dec_ref(HeyJsonArray *array) {
  if (!array) return 0;
  /* I5 (a): CHOKEPOINT 6/6 -- death. See hey_json_object_release */
  HEY_RC_ASSERT_LIVE("json_array", "hey_json_array_release", array);
  size_t refs = __atomic_load_n(&array->refs, __ATOMIC_ACQUIRE);
  if (refs >= HEY_IMMORTAL_REFS_SZ) return 0;
  if (refs & HEY_RC_SHARED_ATOMIC_BIT_SZ) {
    size_t prev = __atomic_fetch_sub(&array->refs, 1u, __ATOMIC_ACQ_REL);
    if ((prev & ~HEY_RC_SHARED_ATOMIC_BIT_SZ) > 1u) return 0;
  } else {
    while (refs > 1u) {
      if (__atomic_compare_exchange_n(&array->refs, &refs, refs - 1u, 1, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return 0;
    }
  }
  return 1;
}

static void hey_container_drop_drain(void) {
  while (hey_container_drop_q.len > 0) {
    HeyValue next = hey_container_drop_q.items[--hey_container_drop_q.len];
    if (next.kind == HEY_JSON) {
      if (hey_json_object_dec_ref(next.as.json_value)) hey_json_object_destroy_shallow(next.as.json_value);
    } else if (next.kind == HEY_ARRAY) {
      if (hey_json_array_dec_ref(next.as.array_value)) hey_json_array_destroy_shallow(next.as.array_value);
    } else {
      hey_value_release(next);
    }
  }
  if (hey_container_drop_q.items != hey_container_drop_q.inline_buf) free(hey_container_drop_q.items);
  hey_container_drop_q.items = NULL;
  hey_container_drop_q.len = 0;
  hey_container_drop_q.cap = 0;
  hey_container_drop_q.active = 0;
}

static void hey_json_object_destroy_shallow(HeyJsonObject *object) {
  int shaped = hey_json_object_is_shaped(object);
  int flat = hey_json_object_is_flat(object);
  if (flat) {
    const HeyFlatRecordDesc *desc = hey_json_flat_desc(object);
    if ((desc->flags & 1u) != 0u) {
      for (uint32_t i = 0; i < object->count; i++) {
        if (desc->slot_kinds[i] == HEY_FLAT_SLOT_VALUE) {
          HeyValue *sv = (HeyValue *)(void *)((unsigned char *)object + desc->offsets[i]);
          hey_container_drop_child(*sv);
        }
      }
    }
    if (object->capacity & HEY_JSON_SHAPED_REGION_FLAG) hey_region_object_died(object);
    else hey_small_give(object, (size_t)desc->total_bytes);
    return;
  }
  if (shaped) {
    /* OPTION C2: the keys are compiled constants and the values live in the same block. */
    HeyValue *values = hey_json_shaped_values(object);
    for (uint32_t i = 0; i < object->count; i++) hey_container_drop_child(values[i]);
    if (object->capacity & HEY_JSON_SHAPED_REGION_FLAG) hey_region_object_died(object);
    else hey_small_give(object, HEY_JSON_SHAPED_VALUES_OFFSET + (size_t)object->count * sizeof(HeyValue));
    return;
  }
  for (size_t i = 0; i < object->count; i++) {
    if (!object->keys_borrowed) hey_sds_release(object->entries[i].key);
    hey_container_drop_child(object->entries[i].value);
  }
  if (!hey_json_object_entries_inline(object) && !(object->in_region & HEY_JSON_OBJ_REGION_ENTRIES)) free(object->entries);
  hey_json_index_free_for(object, object->index);  /* Perf-B: side table, NULL for small maps */
  /* A record unshaped in place keeps its larger shaped block, which still fits the general header class. */
  if (object->in_region & HEY_JSON_OBJ_REGION_HEADER) hey_region_object_died(object);
  else hey_small_give(object, sizeof(HeyJsonObject));
}

HEY_RT_INTERNAL void hey_json_object_release(HeyJsonObject *object) {
  if (!hey_json_object_dec_ref(object)) return;
  if (hey_container_drop_q.active) {
    hey_json_object_destroy_shallow(object);
    return;
  }
  hey_container_drop_q.active = 1;
  hey_container_drop_q.items = hey_container_drop_q.inline_buf;
  hey_container_drop_q.len = 0;
  hey_container_drop_q.cap = 64u;
  hey_json_object_destroy_shallow(object);
  hey_container_drop_drain();
}

HEY_RT_INTERNAL HeyJsonObject *hey_json_object_clone(HeyJsonObject *object) {
  /* I5 (a): CHOKEPOINT 2/6 -- copy; the copy's refs comes from _new and the SOURCE is untouched, because clone is still a DEEP copy */
  HEY_RC_ASSERT_LIVE("json_object", "hey_json_object_clone (source)", object);
  if (object && hey_json_object_is_flat(object)) {
    const HeyFlatRecordDesc *desc = hey_json_flat_desc(object);
    if (__builtin_expect(hey_opt_profile_enabled, 0)) {
      hey_opt_note_cow_copy((size_t)desc->total_bytes, (uintptr_t)__builtin_return_address(0));
    }
#ifdef HEY_RUNTIME_TEST_HOOKS
    if (hey_alloc_stats_enabled) {
      hey_alloc_count(HEY_SHARD_DEEP_COPIES);
      hey_alloc_shard_bump(hey_alloc_shard_local(), HEY_SHARD_DEEP_COPY_BYTES, desc->total_bytes);
    }
#endif
    return hey_json_flat_clone(object);
  }
  HeyJsonObject *copy = hey_json_object_new();
  if (!object || object->count == 0) return copy;
  if (__builtin_expect(hey_opt_profile_enabled, 0)) {
    hey_opt_note_cow_copy(sizeof(HeyJsonObject) + (size_t)object->count * sizeof(copy->entries[0]),
                          (uintptr_t)__builtin_return_address(0));
  }
#ifdef HEY_RUNTIME_TEST_HOOKS
  if (hey_alloc_stats_enabled) {
    hey_alloc_count(HEY_SHARD_DEEP_COPIES);
    hey_alloc_shard_bump(hey_alloc_shard_local(), HEY_SHARD_DEEP_COPY_BYTES, object->count * sizeof(copy->entries[0]));
  }
#endif
  /* BULK COPY sized EXACTLY count+1, not by the doubling rule: a clone is the first half of a put, so the whole put is one allocation */
  hey_json_object_reserve_exact(copy, object->count + 1);
  /* Map keys are immutable SDS Strings: COW copies entries, not their bytes.
   * Static keys have no SDS header and retain their borrowed representation. */
  int shaped_source = hey_json_object_is_shaped(object);
  int borrow_keys = shaped_source || object->keys_borrowed;
  for (uint32_t i = 0; i < object->count; i++) {
    const char *key = hey_json_key_at(object, i);
    if (!borrow_keys) hey_sds_retain(key);
    copy->entries[i].key = (char *)key;
    copy->entries[i].value = hey_value_clone(*hey_json_value_at(object, i));
  }
  copy->keys_borrowed = (unsigned char)borrow_keys;
  copy->count = object->count;
  /* Same key sequence => same shape: carry the source's cached shape; shape_id 0 stays the uncomputed sentinel */
  copy->shape_id = object->shape_id;
  /* Every entry sits at its source position, so the source's hash index is valid for the copy as it stands:
   * copy the slots instead of letting the next lookup hash every key again (BOTTLENECKS row 13). A shaped
   * source has no index: its first value occupies that field. */
  if (!shaped_source && object->index) hey_json_index_copy_into(copy, object->index);
  return copy;
}

HEY_RT_INTERNAL HeyValue hey_json_value_take(HeyJsonObject *object) {
  HeyValue value = {0};
  value.kind = HEY_JSON;
  value.as.json_value = object;
  return value;
}

HEY_RT_INTERNAL HeyValue hey_json_array_value_take(HeyJsonArray *array) {
  HeyValue value = {0};
  value.kind = HEY_ARRAY;
  value.as.array_value = array;
  return value;
}


HEY_RT_INTERNAL HeyJsonObject *hey_json_shaped_new_uninit(const char *const *keys, uint32_t count);

/* =========================================================================
 * Track B (Pos 991.3): HEY_ARRAY_REPR_RECORD -- Contiguous AoS Record Arrays
 *
 * Homogeneous arrays of flat or shaped records store fields contiguously in a
 * single HeyRecordArrayBuf allocation (48-byte 16B-aligned header followed by
 * cap * elem_bytes payload). Pure-primitive records copy/drop in O(1) memcpy /
 * free with zero per-element HeyJsonObject heap allocations; records containing
 * managed HeyValue fields retain/release those slots cleanly under Perceus COW.
 * Inserting any incompatible shape or non-record widens once to BOXED.
 * ========================================================================= */
static inline unsigned char *hey_record_array_data(const HeyRecordArrayBuf *buf) {
  return (unsigned char *)(void *)(buf + 1);
}

static size_t hey_record_array_total_bytes(size_t cap, uint32_t elem_bytes) {
  if (elem_bytes > 0u && cap > (SIZE_MAX - sizeof(HeyRecordArrayBuf)) / (size_t)elem_bytes) {
    fprintf(stderr, "hey: out of memory\n");
    abort();
  }
  return sizeof(HeyRecordArrayBuf) + cap * (size_t)elem_bytes;
}

static void hey_record_array_alloc_buf(HeyJsonArray *array, size_t cap,
                                       const HeyFlatRecordDesc *desc,
                                       const char *const *keys,
                                       uint32_t shape_id, uint32_t layout_id,
                                       uint32_t field_count, uint32_t elem_bytes,
                                       uint32_t has_managed) {
  size_t total = hey_record_array_total_bytes(cap, elem_bytes);
  int old_inline = hey_json_array_values_inline(array);
  int old_reg_storage = hey_json_array_storage_in_region(array);
  void *old_raw = array->storage.raw_data;
  size_t new_storage_flag = 0;
  HeyRecordArrayBuf *buf = NULL;
  if (hey_json_array_in_region(array)) {
    buf = (HeyRecordArrayBuf *)hey_region_carve_aux_for(array, total);
    if (buf) new_storage_flag = HEY_JSON_ARRAY_STORAGE_REGION_FLAG;
  }
  if (!buf) {
    buf = (HeyRecordArrayBuf *)malloc(total);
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
  array->capacity = cap | (array->capacity & HEY_JSON_ARRAY_REGION_FLAG) |
                    new_storage_flag | hey_json_array_repr_bits(HEY_ARRAY_REPR_RECORD);
}

static void hey_record_array_grow(HeyJsonArray *array, size_t next_cap) {
  HeyRecordArrayBuf *old_buf = array->storage.rec_buf;
  uint32_t elem_bytes = old_buf->elem_bytes;
  size_t total = hey_record_array_total_bytes(next_cap, elem_bytes);
  size_t copy_bytes = sizeof(HeyRecordArrayBuf) + array->count * (size_t)elem_bytes;
  int old_inline = hey_json_array_values_inline(array);
  int old_reg_storage = hey_json_array_storage_in_region(array);
  if (hey_json_array_in_region(array)) {
    HeyRecordArrayBuf *carved = (HeyRecordArrayBuf *)hey_region_carve_aux_for(array, total);
    if (carved) {
      memcpy(carved, old_buf, copy_bytes);
      if (!old_inline && !old_reg_storage) free(old_buf);
      array->storage.rec_buf = carved;
      array->capacity = next_cap | HEY_JSON_ARRAY_REGION_FLAG | HEY_JSON_ARRAY_STORAGE_REGION_FLAG |
                        hey_json_array_repr_bits(HEY_ARRAY_REPR_RECORD);
      return;
    }
  }
  HeyRecordArrayBuf *buf;
  if (old_inline || old_reg_storage) {
    buf = (HeyRecordArrayBuf *)malloc(total);
    if (buf) memcpy(buf, old_buf, copy_bytes);
  } else {
    buf = (HeyRecordArrayBuf *)realloc(old_buf, total);
  }
  if (!buf) { fprintf(stderr, "hey: out of memory\n"); abort(); }
  array->storage.rec_buf = buf;
  array->capacity = next_cap | (array->capacity & HEY_JSON_ARRAY_REGION_FLAG) |
                    hey_json_array_repr_bits(HEY_ARRAY_REPR_RECORD);
}

static inline void hey_record_array_zero_managed_slot(const HeyRecordArrayBuf *buf, unsigned char *slot) {
  if (!buf->has_managed) return;
  if (buf->desc) {
    const HeyFlatRecordDesc *desc = buf->desc;
    for (uint32_t k = 0; k < buf->field_count; k++) {
      if (desc->slot_kinds[k] == HEY_FLAT_SLOT_VALUE) {
        HeyValue *sv = (HeyValue *)(void *)(slot + desc->offsets[k] - HEY_JSON_SHAPED_VALUES_OFFSET);
        *sv = hey_nil();
      }
    }
  } else {
    HeyValue *vals = (HeyValue *)(void *)slot;
    for (uint32_t k = 0; k < buf->field_count; k++) vals[k] = hey_nil();
  }
}

static inline void hey_record_array_release_slot(const HeyRecordArrayBuf *buf, size_t index) {
  if (!buf->has_managed) return;
  unsigned char *slot = hey_record_array_data(buf) + index * (size_t)buf->elem_bytes;
  if (buf->desc) {
    const HeyFlatRecordDesc *desc = buf->desc;
    for (uint32_t k = 0; k < buf->field_count; k++) {
      if (desc->slot_kinds[k] == HEY_FLAT_SLOT_VALUE) {
        HeyValue *sv = (HeyValue *)(void *)(slot + desc->offsets[k] - HEY_JSON_SHAPED_VALUES_OFFSET);
        hey_container_drop_child(*sv);
      }
    }
  } else {
    HeyValue *vals = (HeyValue *)(void *)slot;
    for (uint32_t k = 0; k < buf->field_count; k++) hey_container_drop_child(vals[k]);
  }
}

static void hey_record_array_retain_range(const HeyRecordArrayBuf *buf, size_t start, size_t count) {
  if (!buf->has_managed || count == 0) return;
  unsigned char *base = hey_record_array_data(buf) + start * (size_t)buf->elem_bytes;
  if (buf->desc) {
    const HeyFlatRecordDesc *desc = buf->desc;
    for (size_t i = 0; i < count; i++) {
      unsigned char *slot = base + i * (size_t)buf->elem_bytes;
      for (uint32_t k = 0; k < buf->field_count; k++) {
        if (desc->slot_kinds[k] == HEY_FLAT_SLOT_VALUE) {
          HeyValue *sv = (HeyValue *)(void *)(slot + desc->offsets[k] - HEY_JSON_SHAPED_VALUES_OFFSET);
          *sv = hey_value_for_storage(hey_value_clone(*sv));
        }
      }
    }
  } else {
    HeyValue *vals = (HeyValue *)(void *)base;
    size_t total = count * (size_t)buf->field_count;
    for (size_t i = 0; i < total; i++) {
      vals[i] = hey_value_for_storage(hey_value_clone(vals[i]));
    }
  }
}

static inline int hey_record_array_obj_compatible(const HeyRecordArrayBuf *buf, const HeyJsonObject *obj) {
  if (!buf || !obj) return 0;
  if (buf->desc) {
    if (!hey_json_object_is_flat(obj)) return 0;
    const HeyFlatRecordDesc *odesc = hey_json_flat_desc(obj);
    if (__builtin_expect(odesc == buf->desc, 1)) return 1;
    if (buf->layout_id != 0u && odesc &&
        __atomic_load_n(&odesc->layout_id, __ATOMIC_RELAXED) == buf->layout_id) {
      return 1;
    }
    return 0;
  }
  return hey_json_object_is_shaped(obj) &&
         obj->count == buf->field_count &&
         obj->shape_id != 0u &&
         obj->shape_id == buf->shape_id;
}

static inline void hey_record_array_write_from_obj(const HeyRecordArrayBuf *buf,
                                                   unsigned char *slot,
                                                   HeyJsonObject *obj,
                                                   int consume_obj) {
  uint32_t refs = __atomic_load_n(&obj->refs, __ATOMIC_ACQUIRE);
  int move_fields = consume_obj && (refs == 1u);
  if (buf->desc) {
    memcpy(slot, (const unsigned char *)obj + HEY_JSON_SHAPED_VALUES_OFFSET, buf->elem_bytes);
    if (!move_fields && buf->has_managed) {
      const HeyFlatRecordDesc *desc = buf->desc;
      for (uint32_t k = 0; k < buf->field_count; k++) {
        if (desc->slot_kinds[k] == HEY_FLAT_SLOT_VALUE) {
          HeyValue *sv = (HeyValue *)(void *)(slot + desc->offsets[k] - HEY_JSON_SHAPED_VALUES_OFFSET);
          *sv = hey_value_for_storage(hey_value_clone(*sv));
        }
      }
    }
    if (consume_obj) {
      if (move_fields) {
        if (obj->capacity & HEY_JSON_SHAPED_REGION_FLAG) hey_region_object_died(obj);
        else hey_small_give(obj, (size_t)buf->desc->total_bytes);
      } else {
        hey_json_object_release(obj);
      }
    }
    return;
  }
  HeyValue *dst = (HeyValue *)(void *)slot;
  HeyValue *src = hey_json_shaped_values(obj);
  if (move_fields) {
    memcpy(dst, src, (size_t)buf->field_count * sizeof(HeyValue));
    if (obj->capacity & HEY_JSON_SHAPED_REGION_FLAG) hey_region_object_died(obj);
    else hey_small_give(obj, HEY_JSON_SHAPED_VALUES_OFFSET + (size_t)obj->count * sizeof(HeyValue));
  } else {
    for (uint32_t k = 0; k < buf->field_count; k++) {
      dst[k] = hey_value_for_storage(hey_value_clone(src[k]));
    }
    if (consume_obj) hey_json_object_release(obj);
  }
}

static HeyJsonObject *hey_json_shaped_new_uninit_for_array(const char *const *keys, uint32_t count, const HeyJsonArray *owner_array);

static HeyJsonObject *hey_record_array_materialize_obj(const HeyRecordArrayBuf *buf, size_t index, int move_fields, const HeyJsonArray *owner_array) {
  const unsigned char *src = hey_record_array_data(buf) + index * (size_t)buf->elem_bytes;
  if (buf->desc) {
    const HeyFlatRecordDesc *desc = buf->desc;
    size_t bytes = (size_t)desc->total_bytes;
    HeyJsonObject *obj = NULL;
    uint32_t region_flag = 0u;
    if (owner_array) {
      /* P0-B2: when widening an existing array, never carve elements from an unrelated inner @region. */
      if (hey_json_array_in_region(owner_array)) {
        obj = (HeyJsonObject *)hey_region_carve_aux_for(owner_array, bytes);
        if (obj) region_flag = HEY_JSON_SHAPED_REGION_FLAG;
      }
    } else {
      obj = (HeyJsonObject *)hey_region_carve_object(bytes);
      if (obj) region_flag = HEY_JSON_SHAPED_REGION_FLAG;
    }
    if (!obj) {
      obj = (HeyJsonObject *)hey_small_take(bytes);
      hey_alloc_note_xmalloc(bytes);
    }
    obj->refs = 1u;
    obj->count = buf->field_count;
    obj->capacity = buf->field_count | HEY_JSON_FLAT_FLAG | region_flag;
    obj->shape_id = buf->shape_id;
    obj->entries = (HeyJsonPair *)(void *)desc;
    memcpy((unsigned char *)obj + HEY_JSON_SHAPED_VALUES_OFFSET, src, buf->elem_bytes);
    if (!move_fields && buf->has_managed) {
      for (uint32_t k = 0; k < buf->field_count; k++) {
        if (desc->slot_kinds[k] == HEY_FLAT_SLOT_VALUE) {
          HeyValue *sv = (HeyValue *)(void *)((unsigned char *)obj + desc->offsets[k]);
          *sv = hey_value_for_storage(hey_value_clone(*sv));
        }
      }
    }
    return obj;
  }
  HeyJsonObject *obj = owner_array
      ? hey_json_shaped_new_uninit_for_array(buf->keys, buf->field_count, owner_array)
      : hey_json_shaped_new_uninit(buf->keys, buf->field_count);
  obj->shape_id = buf->shape_id;
  HeyValue *dst = hey_json_shaped_values(obj);
  const HeyValue *svals = (const HeyValue *)(const void *)src;
  if (move_fields) {
    memcpy(dst, svals, (size_t)buf->field_count * sizeof(HeyValue));
  } else {
    for (uint32_t k = 0; k < buf->field_count; k++) {
      dst[k] = hey_value_for_storage(hey_value_clone(svals[k]));
    }
  }
  return obj;
}

HEY_RT_INTERNAL HeyValue hey_json_array_materialize_record_elem(const HeyJsonArray *array, size_t index) {
  if (!array || hey_json_array_repr(array) != HEY_ARRAY_REPR_RECORD || !array->storage.rec_buf) {
    return hey_nil();
  }
  return hey_json_value_take(hey_record_array_materialize_obj(array->storage.rec_buf, index, 0, NULL));
}

static inline int hey_record_array_buf_compatible(const HeyRecordArrayBuf *a, const HeyRecordArrayBuf *b) {
  if (!a || !b) return 0;
  if (a->desc || b->desc) {
    if (!a->desc || !b->desc) return 0;
    return a->desc == b->desc || (a->layout_id != 0u && a->layout_id == b->layout_id);
  }
  return a->field_count == b->field_count && a->shape_id != 0u && a->shape_id == b->shape_id;
}

/* The one place an array's element storage changes size inside a given representation. Inline values are copied
 * out to malloc (the inline flag is cleared); the region flag is kept. */
HEY_RT_INTERNAL void hey_json_array_resize_storage(HeyJsonArray *array, size_t next, HeyArrayRepr repr) {
  size_t elem_sz = hey_json_array_elem_size(repr);
  size_t bytes = next * elem_sz;
  int old_inline = hey_json_array_values_inline(array);
  int old_reg_storage = hey_json_array_storage_in_region(array);
  if (hey_json_array_in_region(array)) {
    void *carved = hey_region_carve_aux_for(array, bytes);
    if (carved) {
      if (array->count && array->storage.raw_data) memcpy(carved, array->storage.raw_data, array->count * elem_sz);
      if (array->storage.raw_data && !old_inline && !old_reg_storage) free(array->storage.raw_data);
      array->storage.raw_data = carved;
      array->capacity = next | HEY_JSON_ARRAY_REGION_FLAG | HEY_JSON_ARRAY_STORAGE_REGION_FLAG | hey_json_array_repr_bits(repr);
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
  array->capacity = next | (array->capacity & HEY_JSON_ARRAY_REGION_FLAG) | hey_json_array_repr_bits(repr);
}

/* Transparent one-way widening to HEY_ARRAY_REPR_BOXED when a heterogeneous element is stored or a caller
 * requires addressable HeyValue slots (e.g. generic qsort / merge-sort). Shared or immortal arrays must never
 * mutate storage in place (P0-B1). */
static void hey_json_array_ensure_boxed(HeyJsonArray *array) {
  if (!array) return;
  HeyArrayRepr repr = hey_json_array_repr(array);
  if (repr == HEY_ARRAY_REPR_BOXED && array->storage.items) return;
  size_t refs = __atomic_load_n(&array->refs, __ATOMIC_ACQUIRE);
  if (refs >= HEY_IMMORTAL_REFS_SZ || (refs & HEY_RC_SHARED_ATOMIC_BIT_SZ) != 0u) {
    fprintf(stderr, "hey: internal error: cannot widen shared or immortal array in place\n");
    abort();
  }
  size_t count = array->count;
  size_t cap = hey_json_array_capacity(array);
  size_t next_cap = cap >= count ? (cap ? cap : (count ? count : 4)) : count;
  size_t bytes = next_cap * sizeof(HeyValue);
  size_t new_storage_flag = 0;
  HeyValue *items = NULL;
  if (hey_json_array_in_region(array)) {
    items = (HeyValue *)hey_region_carve_aux_for(array, bytes);
    if (items) new_storage_flag = HEY_JSON_ARRAY_STORAGE_REGION_FLAG;
  }
  if (!items) {
    items = (HeyValue *)malloc(bytes);
    if (!items) { fprintf(stderr, "hey: out of memory\n"); abort(); }
  }
  if (repr == HEY_ARRAY_REPR_I64) {
    const int64_t *src = array->storage.i64_items;
    for (size_t i = 0; i < count; i++) items[i] = hey_i64_to_value(src[i]);
  } else if (repr == HEY_ARRAY_REPR_F64) {
    const double *src = array->storage.f64_items;
    for (size_t i = 0; i < count; i++) items[i] = hey_f64_to_value_unchecked(src[i]);
  } else if (repr == HEY_ARRAY_REPR_BOOL) {
    const uint8_t *src = array->storage.bool_items;
    for (size_t i = 0; i < count; i++) items[i] = hey_bool(src[i] != 0);
  } else if (repr == HEY_ARRAY_REPR_RECORD && array->storage.rec_buf) {
    const HeyRecordArrayBuf *buf = array->storage.rec_buf;
    for (size_t i = 0; i < count; i++) {
      items[i] = hey_json_value_take(hey_record_array_materialize_obj(buf, i, 1, array));
    }
  }
  if (!hey_json_array_values_inline(array) && !hey_json_array_storage_in_region(array)) free(array->storage.raw_data);
  array->storage.items = items;
  array->capacity = next_cap | (array->capacity & HEY_JSON_ARRAY_REGION_FLAG) | new_storage_flag | hey_json_array_repr_bits(HEY_ARRAY_REPR_BOXED);
}

HEY_RT_INTERNAL HeyJsonArray *hey_json_array_new(void) {
  hey_rt_containers_ensure_ops();
  HeyJsonArray *array = (HeyJsonArray *)hey_region_carve_object(sizeof(HeyJsonArray));
  size_t region_flag = array ? HEY_JSON_ARRAY_REGION_FLAG : 0;
  if (!array) {
    array = (HeyJsonArray *)hey_small_take(sizeof(HeyJsonArray));
    hey_alloc_note_xmalloc(sizeof(HeyJsonArray));
  }
  array->refs = 1; /* I5 (a): CHOKEPOINT 4/6 -- birth. One allocation site */
  array->count = 0;
  array->capacity = region_flag;
  array->storage.raw_data = NULL;
  return array;
}

static void hey_json_array_append_i64(HeyJsonArray *array, int64_t value) {
  HEY_RC_ASSERT_LIVE("json_array", "hey_json_array_append_i64", array);
  HeyArrayRepr repr = hey_json_array_repr(array);
  if (__builtin_expect(repr == HEY_ARRAY_REPR_I64, 1)) {
    size_t cap = hey_json_array_capacity(array);
    if (__builtin_expect(array->count == cap || !array->storage.raw_data, 0)) {
      hey_json_array_resize_storage(array, array->storage.raw_data ? (cap ? cap * 2 : 4) : (cap ? cap : 4), HEY_ARRAY_REPR_I64);
    }
    array->storage.i64_items[array->count++] = value;
    hey_alloc_count(HEY_SHARD_ARRAY_APPENDS);
    return;
  }
  if (repr == HEY_ARRAY_REPR_EMPTY) {
    size_t cap = hey_json_array_capacity(array);
    if (hey_json_array_values_inline(array) && array->storage.raw_data && cap > 0) {
      array->capacity = (array->capacity & ~HEY_JSON_ARRAY_REPR_MASK) | hey_json_array_repr_bits(HEY_ARRAY_REPR_I64);
    } else {
      hey_json_array_resize_storage(array, cap ? cap : 4, HEY_ARRAY_REPR_I64);
    }
    array->storage.i64_items[array->count++] = value;
    hey_alloc_count(HEY_SHARD_ARRAY_APPENDS);
    return;
  }
  hey_json_array_ensure_boxed(array);
  size_t cap = hey_json_array_capacity(array);
  if (array->count == cap) {
    hey_json_array_resize_storage(array, cap ? cap * 2 : 4, HEY_ARRAY_REPR_BOXED);
  }
  array->storage.items[array->count++] = hey_i64_to_value(value);
  hey_alloc_count(HEY_SHARD_ARRAY_APPENDS);
}

static void hey_json_array_append_f64_finite(HeyJsonArray *array, double value) {
  HEY_RC_ASSERT_LIVE("json_array", "hey_json_array_append_f64", array);
  HeyArrayRepr repr = hey_json_array_repr(array);
  if (__builtin_expect(repr == HEY_ARRAY_REPR_F64, 1)) {
    size_t cap = hey_json_array_capacity(array);
    if (__builtin_expect(array->count == cap || !array->storage.raw_data, 0)) {
      hey_json_array_resize_storage(array, array->storage.raw_data ? (cap ? cap * 2 : 4) : (cap ? cap : 4), HEY_ARRAY_REPR_F64);
    }
    array->storage.f64_items[array->count++] = value;
    hey_alloc_count(HEY_SHARD_ARRAY_APPENDS);
    return;
  }
  if (repr == HEY_ARRAY_REPR_EMPTY) {
    size_t cap = hey_json_array_capacity(array);
    if (hey_json_array_values_inline(array) && array->storage.raw_data && cap > 0) {
      array->capacity = (array->capacity & ~HEY_JSON_ARRAY_REPR_MASK) | hey_json_array_repr_bits(HEY_ARRAY_REPR_F64);
    } else {
      hey_json_array_resize_storage(array, cap ? cap : 4, HEY_ARRAY_REPR_F64);
    }
    array->storage.f64_items[array->count++] = value;
    hey_alloc_count(HEY_SHARD_ARRAY_APPENDS);
    return;
  }
  hey_json_array_ensure_boxed(array);
  size_t cap = hey_json_array_capacity(array);
  if (array->count == cap) {
    hey_json_array_resize_storage(array, cap ? cap * 2 : 4, HEY_ARRAY_REPR_BOXED);
  }
  array->storage.items[array->count++] = hey_f64_to_value_unchecked(value);
  hey_alloc_count(HEY_SHARD_ARRAY_APPENDS);
}

static void hey_json_array_set_i64(HeyJsonArray *array, size_t index, int64_t value) {
  HEY_RC_ASSERT_LIVE("json_array", "hey_json_array_set_i64", array);
  if (__builtin_expect(hey_json_array_repr(array) == HEY_ARRAY_REPR_I64, 1)) {
    array->storage.i64_items[index] = value;
    return;
  }
  hey_json_array_ensure_boxed(array);
  hey_value_release(array->storage.items[index]);
  array->storage.items[index] = hey_i64_to_value(value);
}

static void hey_json_array_set_f64_finite(HeyJsonArray *array, size_t index, double value) {
  HEY_RC_ASSERT_LIVE("json_array", "hey_json_array_set_f64", array);
  if (__builtin_expect(hey_json_array_repr(array) == HEY_ARRAY_REPR_F64, 1)) {
    array->storage.f64_items[index] = value;
    return;
  }
  hey_json_array_ensure_boxed(array);
  hey_value_release(array->storage.items[index]);
  array->storage.items[index] = hey_f64_to_value_unchecked(value);
}

static void hey_json_array_append_bool(HeyJsonArray *array, int value) {
  HEY_RC_ASSERT_LIVE("json_array", "hey_json_array_append_bool", array);
  uint8_t bv = value ? 1u : 0u;
  HeyArrayRepr repr = hey_json_array_repr(array);
  if (__builtin_expect(repr == HEY_ARRAY_REPR_BOOL, 1)) {
    size_t cap = hey_json_array_capacity(array);
    if (__builtin_expect(array->count == cap || !array->storage.raw_data, 0)) {
      hey_json_array_resize_storage(array, array->storage.raw_data ? (cap ? cap * 2 : 8) : (cap ? cap : 8), HEY_ARRAY_REPR_BOOL);
    }
    array->storage.bool_items[array->count++] = bv;
    hey_alloc_count(HEY_SHARD_ARRAY_APPENDS);
    return;
  }
  if (repr == HEY_ARRAY_REPR_EMPTY) {
    size_t cap = hey_json_array_capacity(array);
    if (hey_json_array_values_inline(array) && array->storage.raw_data && cap > 0) {
      array->capacity = (array->capacity & ~HEY_JSON_ARRAY_REPR_MASK) | hey_json_array_repr_bits(HEY_ARRAY_REPR_BOOL);
    } else {
      hey_json_array_resize_storage(array, cap ? cap : 8, HEY_ARRAY_REPR_BOOL);
    }
    array->storage.bool_items[array->count++] = bv;
    hey_alloc_count(HEY_SHARD_ARRAY_APPENDS);
    return;
  }
  hey_json_array_ensure_boxed(array);
  size_t cap = hey_json_array_capacity(array);
  if (array->count == cap) {
    hey_json_array_resize_storage(array, cap ? cap * 2 : 4, HEY_ARRAY_REPR_BOXED);
  }
  array->storage.items[array->count++] = hey_bool(bv != 0);
  hey_alloc_count(HEY_SHARD_ARRAY_APPENDS);
}

static void hey_json_array_set_bool(HeyJsonArray *array, size_t index, int value) {
  HEY_RC_ASSERT_LIVE("json_array", "hey_json_array_set_bool", array);
  if (__builtin_expect(hey_json_array_repr(array) == HEY_ARRAY_REPR_BOOL, 1)) {
    array->storage.bool_items[index] = value ? 1u : 0u;
    return;
  }
  hey_json_array_ensure_boxed(array);
  hey_value_release(array->storage.items[index]);
  array->storage.items[index] = hey_bool(value != 0);
}

HEY_RT_INTERNAL void hey_json_array_append_take(HeyJsonArray *array, HeyValue value) {
  if (value.kind == HEY_INT) {
    hey_json_array_append_i64(array, (int64_t)value.as.int_value);
    return;
  }
  if (value.kind == HEY_FLOAT) {
    hey_json_array_append_f64_finite(array, value.as.float_value);
    return;
  }
  if (value.kind == HEY_BOOL) {
    hey_json_array_append_bool(array, value.as.bool_value != 0);
    return;
  }
  if (value.kind == HEY_JSON && value.as.json_value != NULL) {
    HeyJsonObject *obj = value.as.json_value;
    int is_flat = hey_json_object_is_flat(obj);
    int is_shaped = !is_flat && hey_json_object_is_shaped(obj);
    if ((is_flat || is_shaped) && obj->count >= 1u && obj->count <= HEY_RECORD_ARRAY_MAX_FIELDS) {
      HeyArrayRepr repr = hey_json_array_repr(array);
      if (repr == HEY_ARRAY_REPR_RECORD && array->storage.rec_buf &&
          hey_record_array_obj_compatible(array->storage.rec_buf, obj)) {
        HEY_RC_ASSERT_LIVE("json_array", "hey_json_array_append_take", array);
        hey_rc_assert_acyclic(array, value, "hey_json_array_append_take");
        size_t cap = hey_json_array_capacity(array);
        if (__builtin_expect(array->count == cap, 0)) {
          hey_record_array_grow(array, cap ? cap * 2 : 4);
        }
        HeyRecordArrayBuf *buf = array->storage.rec_buf;
        unsigned char *slot = hey_record_array_data(buf) + array->count * (size_t)buf->elem_bytes;
        hey_record_array_write_from_obj(buf, slot, obj, 1);
        array->count++;
        hey_alloc_count(HEY_SHARD_ARRAY_APPENDS);
        return;
      }
      if (repr == HEY_ARRAY_REPR_EMPTY) {
        HEY_RC_ASSERT_LIVE("json_array", "hey_json_array_append_take", array);
        hey_rc_assert_acyclic(array, value, "hey_json_array_append_take");
        const HeyFlatRecordDesc *desc = NULL;
        const char *const *keys = NULL;
        uint32_t sid = 0u, lid = 0u, eb = 0u, hm = 0u;
        if (is_flat) {
          HeyFlatRecordDesc *fdesc = (HeyFlatRecordDesc *)(void *)hey_json_flat_desc(obj);
          hey_flat_desc_ensure_ids(fdesc);
          desc = fdesc;
          keys = fdesc->keys;
          sid = __atomic_load_n(&fdesc->shape_id, __ATOMIC_RELAXED);
          lid = __atomic_load_n(&fdesc->layout_id, __ATOMIC_RELAXED);
          eb = (uint32_t)(fdesc->total_bytes - HEY_JSON_SHAPED_VALUES_OFFSET);
          hm = (fdesc->flags & 1u) != 0u ? 1u : 0u;
        } else {
          keys = hey_json_shaped_keys(obj);
          sid = obj->shape_id ? obj->shape_id : hey_shaped_keys_shape_id(keys, obj->count);
          if (sid) obj->shape_id = sid;
          eb = obj->count * (uint32_t)sizeof(HeyValue);
          hm = 1u;
        }
        if (sid != 0u) {
          size_t cap = hey_json_array_capacity(array);
          hey_record_array_alloc_buf(array, cap ? cap : 4u, desc, keys, sid, lid, obj->count, eb, hm);
          HeyRecordArrayBuf *buf = array->storage.rec_buf;
          hey_record_array_write_from_obj(buf, hey_record_array_data(buf), obj, 1);
          array->count = 1;
          hey_alloc_count(HEY_SHARD_ARRAY_APPENDS);
          return;
        }
      }
    }
  }
  void *field_slots[] = {&value};
  HeyFrameCleanup field_frame;
  hey_frame_cleanup_push(&field_frame, field_slots, "V", 1);
  value = hey_value_for_storage(value);
  /* I5 (a): see hey_json_object_set_take */
  HEY_RC_ASSERT_LIVE("json_array", "hey_json_array_append_take", array);
  hey_rc_assert_acyclic(array, value, "hey_json_array_append_take");
  if (hey_json_array_repr(array) != HEY_ARRAY_REPR_BOXED || !array->storage.items) {
    if (hey_json_array_repr(array) == HEY_ARRAY_REPR_EMPTY &&
        hey_json_array_values_inline(array) && array->storage.raw_data && hey_json_array_capacity(array) > 0) {
      array->capacity = (array->capacity & ~HEY_JSON_ARRAY_REPR_MASK) | hey_json_array_repr_bits(HEY_ARRAY_REPR_BOXED);
    } else {
      hey_json_array_ensure_boxed(array);
    }
  }
  if (array->count == hey_json_array_capacity(array)) {
    size_t capacity = hey_json_array_capacity(array);
    hey_json_array_resize_storage(array, capacity ? capacity * 2 : 4, HEY_ARRAY_REPR_BOXED);
  }
  array->storage.items[array->count++] = value;
  value = hey_nil();
  hey_alloc_count(HEY_SHARD_ARRAY_APPENDS);
  hey_frame_cleanup_pop(&field_frame);
}

/* An indexed store consumes the field under the same storage/borrow contract
 * as append. The caller owns the array and has already checked the index. */
HEY_RT_INTERNAL void hey_json_array_set_take(HeyJsonArray *array, size_t index, HeyValue value) {
  if (value.kind == HEY_INT) {
    hey_json_array_set_i64(array, index, (int64_t)value.as.int_value);
    return;
  }
  if (value.kind == HEY_FLOAT) {
    hey_json_array_set_f64_finite(array, index, value.as.float_value);
    return;
  }
  if (value.kind == HEY_BOOL) {
    hey_json_array_set_bool(array, index, value.as.bool_value != 0);
    return;
  }
  if (hey_json_array_repr(array) == HEY_ARRAY_REPR_RECORD &&
      value.kind == HEY_JSON && value.as.json_value != NULL &&
      array->storage.rec_buf &&
      hey_record_array_obj_compatible(array->storage.rec_buf, value.as.json_value)) {
    HEY_RC_ASSERT_LIVE("json_array", "hey_json_array_set_take", array);
    hey_rc_assert_acyclic(array, value, "hey_json_array_set_take");
    HeyRecordArrayBuf *buf = array->storage.rec_buf;
    hey_record_array_release_slot(buf, index);
    hey_record_array_write_from_obj(buf, hey_record_array_data(buf) + index * (size_t)buf->elem_bytes,
                                    value.as.json_value, 1);
    return;
  }
  void *field_slots[] = {&value};
  HeyFrameCleanup field_frame;
  hey_frame_cleanup_push(&field_frame, field_slots, "V", 1);
  value = hey_value_for_storage(value);
  HEY_RC_ASSERT_LIVE("json_array", "hey_json_array_set_take", array);
  hey_rc_assert_acyclic(array, value, "hey_json_array_set_take");
  hey_json_array_ensure_boxed(array);
  hey_value_release(array->storage.items[index]);
  array->storage.items[index] = value;
  value = hey_nil();
  hey_frame_cleanup_pop(&field_frame);
}

static void hey_json_array_destroy_shallow(HeyJsonArray *array) {
  HeyArrayRepr rel_repr = hey_json_array_repr(array);
  if (rel_repr == HEY_ARRAY_REPR_BOXED && array->storage.items) {
    for (size_t i = 0; i < array->count; i++) hey_container_drop_child(array->storage.items[i]);
  } else if (rel_repr == HEY_ARRAY_REPR_RECORD && array->storage.rec_buf) {
    HeyRecordArrayBuf *buf = array->storage.rec_buf;
    if (buf->has_managed) {
      for (size_t i = 0; i < array->count; i++) hey_record_array_release_slot(buf, i);
    }
  }
  if (!hey_json_array_values_inline(array) && !hey_json_array_storage_in_region(array)) free(array->storage.raw_data);
  if (hey_json_array_in_region(array)) hey_region_object_died(array);
  else hey_small_give(array, sizeof(HeyJsonArray));
}

HEY_RT_INTERNAL void hey_json_array_release(HeyJsonArray *array) {
  if (!hey_json_array_dec_ref(array)) return;
  if (hey_container_drop_q.active) {
    hey_json_array_destroy_shallow(array);
    return;
  }
  hey_container_drop_q.active = 1;
  hey_container_drop_q.items = hey_container_drop_q.inline_buf;
  hey_container_drop_q.len = 0;
  hey_container_drop_q.cap = 64u;
  hey_json_array_destroy_shallow(array);
  hey_container_drop_drain();
}

HEY_RT_INTERNAL HeyJsonArray *hey_json_array_clone(HeyJsonArray *array) {
  /* I5 (a): CHOKEPOINT 5/6 -- copy. See hey_json_object_clone */
  HEY_RC_ASSERT_LIVE("json_array", "hey_json_array_clone (source)", array);
  if (!array || !array->count) return hey_json_array_new();
  HeyArrayRepr repr = hey_json_array_repr(array);
  size_t elem_sz = (repr == HEY_ARRAY_REPR_RECORD && array->storage.rec_buf)
                     ? (size_t)array->storage.rec_buf->elem_bytes
                     : hey_json_array_elem_size(repr);
  size_t count = array->count;
  if (__builtin_expect(hey_opt_profile_enabled, 0)) {
    hey_opt_note_cow_copy(sizeof(HeyJsonArray) + count * elem_sz,
                          (uintptr_t)__builtin_return_address(0));
  }
#ifdef HEY_RUNTIME_TEST_HOOKS
  if (hey_alloc_stats_enabled) {
    hey_alloc_count(HEY_SHARD_DEEP_COPIES);
    hey_alloc_shard_bump(hey_alloc_shard_local(), HEY_SHARD_DEEP_COPY_BYTES, count * elem_sz);
  }
#endif
  if (repr == HEY_ARRAY_REPR_RECORD && array->storage.rec_buf) {
    const HeyRecordArrayBuf *src_buf = array->storage.rec_buf;
    HeyJsonArray *copy = hey_json_array_new();
    hey_record_array_alloc_buf(copy, count, src_buf->desc, src_buf->keys,
                               src_buf->shape_id, src_buf->layout_id,
                               src_buf->field_count, src_buf->elem_bytes,
                               src_buf->has_managed);
    memcpy(hey_record_array_data(copy->storage.rec_buf),
           hey_record_array_data(src_buf),
           count * (size_t)src_buf->elem_bytes);
    if (src_buf->has_managed) {
      hey_record_array_retain_range(copy->storage.rec_buf, 0, count);
    }
    copy->count = count;
    return copy;
  }
  /* Homogeneous I64 / F64 / BOOL arrays clone in one memcpy with zero per-element retain loop. */
  if (repr == HEY_ARRAY_REPR_I64 || repr == HEY_ARRAY_REPR_F64 || repr == HEY_ARRAY_REPR_BOOL) {
    size_t payload_bytes = count * elem_sz;
    if (count <= (HEY_SMALL_MAX_BYTES - sizeof(HeyJsonArray)) / elem_sz) {
      size_t total_bytes = sizeof(HeyJsonArray) + payload_bytes;
      HeyJsonArray *copy = (HeyJsonArray *)hey_region_carve_object(total_bytes);
      size_t region_flag = copy ? HEY_JSON_ARRAY_REGION_FLAG : 0;
      if (!copy) {
        copy = (HeyJsonArray *)hey_small_take(total_bytes);
        hey_alloc_note_xmalloc(total_bytes);
      }
      copy->refs = 1;
      copy->count = count;
      copy->capacity = count | region_flag | HEY_JSON_ARRAY_INLINE_FLAG | hey_json_array_repr_bits(repr);
      copy->storage.raw_data = (void *)(copy + 1);
      memcpy(copy->storage.raw_data, array->storage.raw_data, payload_bytes);
      return copy;
    }
    HeyJsonArray *copy = hey_json_array_new();
    hey_json_array_resize_storage(copy, count, repr);
    memcpy(copy->storage.raw_data, array->storage.raw_data, payload_bytes);
    copy->count = count;
    return copy;
  }
  /* Small boxed arrays fit inline in one small-block allocation. */
  if (count <= (HEY_SMALL_MAX_BYTES - sizeof(HeyJsonArray)) / sizeof(HeyValue)) {
    size_t total_bytes = sizeof(HeyJsonArray) + count * sizeof(HeyValue);
    HeyJsonArray *copy = (HeyJsonArray *)hey_region_carve_object(total_bytes);
    size_t region_flag = copy ? HEY_JSON_ARRAY_REGION_FLAG : 0;
    if (!copy) {
      copy = (HeyJsonArray *)hey_small_take(total_bytes);
      hey_alloc_note_xmalloc(total_bytes);
    }
    copy->refs = 1;
    copy->count = 0;
    copy->capacity = count | region_flag | HEY_JSON_ARRAY_INLINE_FLAG | hey_json_array_repr_bits(HEY_ARRAY_REPR_BOXED);
    copy->storage.items = (HeyValue *)(copy + 1);
    for (size_t i = 0; i < count; i++) {
      copy->storage.items[i] = hey_value_clone(array->storage.items[i]);
      copy->count = i + 1;
    }
    return copy;
  }
  /* The copy's size is known: allocate it once instead of growing 4, 8, 16, ... through realloc. */
  HeyJsonArray *copy = hey_json_array_new();
  hey_json_array_resize_storage(copy, count, HEY_ARRAY_REPR_BOXED);
  for (size_t i = 0; i < count; i++) hey_json_array_append_take(copy, hey_value_clone(array->storage.items[i]));
  return copy;
}

static void hey_json_array_extend_from(HeyJsonArray *array, const HeyJsonArray *from) {
  size_t count = from ? from->count : 0;
  if (!count) return;
  HeyArrayRepr dst_repr = hey_json_array_repr(array);
  HeyArrayRepr src_repr = hey_json_array_repr(from);
  if ((dst_repr == HEY_ARRAY_REPR_EMPTY || dst_repr == src_repr) &&
      (src_repr == HEY_ARRAY_REPR_I64 || src_repr == HEY_ARRAY_REPR_F64 || src_repr == HEY_ARRAY_REPR_BOOL)) {
    size_t needed = array->count + count;
    size_t cap = hey_json_array_capacity(array);
    if (dst_repr == HEY_ARRAY_REPR_EMPTY) {
      if (hey_json_array_values_inline(array) && array->storage.raw_data && cap >= needed) {
        array->capacity = (array->capacity & ~HEY_JSON_ARRAY_REPR_MASK) | hey_json_array_repr_bits(src_repr);
      } else {
        size_t next = cap * 2 > needed ? cap * 2 : needed;
        hey_json_array_resize_storage(array, next, src_repr);
      }
    } else if (!array->storage.raw_data || cap < needed) {
      size_t next = cap * 2 > needed ? cap * 2 : needed;
      hey_json_array_resize_storage(array, next, src_repr);
    }
    size_t elem_sz = hey_json_array_elem_size(src_repr);
    const unsigned char *src_bytes = (const unsigned char *)from->storage.raw_data;
    unsigned char *dst_bytes = (unsigned char *)array->storage.raw_data + array->count * elem_sz;
    memmove(dst_bytes, src_bytes, count * elem_sz);
    array->count += count;
    return;
  }
  if (src_repr == HEY_ARRAY_REPR_RECORD && from->storage.rec_buf &&
      (dst_repr == HEY_ARRAY_REPR_EMPTY ||
       (dst_repr == HEY_ARRAY_REPR_RECORD &&
        hey_record_array_buf_compatible(array->storage.rec_buf, from->storage.rec_buf)))) {
    size_t old_count = array->count;
    size_t needed = old_count + count;
    size_t cap = hey_json_array_capacity(array);
    const HeyRecordArrayBuf *sbuf_init = from->storage.rec_buf;
    if (dst_repr == HEY_ARRAY_REPR_EMPTY) {
      size_t next = cap * 2 > needed ? cap * 2 : needed;
      hey_record_array_alloc_buf(array, next, sbuf_init->desc, sbuf_init->keys,
                                 sbuf_init->shape_id, sbuf_init->layout_id,
                                 sbuf_init->field_count, sbuf_init->elem_bytes,
                                 sbuf_init->has_managed);
    } else if (cap < needed) {
      size_t next = cap * 2 > needed ? cap * 2 : needed;
      hey_record_array_grow(array, next);
    }
    const HeyRecordArrayBuf *sbuf = from->storage.rec_buf;
    HeyRecordArrayBuf *dbuf = array->storage.rec_buf;
    size_t eb = (size_t)dbuf->elem_bytes;
    memmove(hey_record_array_data(dbuf) + old_count * eb,
            hey_record_array_data(sbuf),
            count * eb);
    if (dbuf->has_managed) {
      hey_record_array_retain_range(dbuf, old_count, count);
    }
    array->count = needed;
    return;
  }
  hey_json_array_ensure_boxed(array);
  size_t needed = array->count + count;
  size_t cap = hey_json_array_capacity(array);
  if (cap < needed) {
    hey_json_array_resize_storage(array, cap * 2 > needed ? cap * 2 : needed, HEY_ARRAY_REPR_BOXED);
  }
  for (size_t i = 0; i < count; i++) {
    hey_json_array_append_take(array, hey_json_array_clone_elem(from, i));
  }
}

/* THE OWNERSHIP DECISION, COUNTED WHERE IT IS MADE.
 *
 * Reaching an `_owned` shim is NOT storage reuse: `hey_llvm_json_put_value_owned` COW-handles a shared
 * backing, and `hey_box_assert_sole` next to it tests box_refs (inert at R2), never the backing `refs`.
 * The reuse-vs-copy answer is decided ONLY at the four sites below, all of them off `hey_rc_is_unique`.
 * `reuse` is 1 exactly when the mutation writes THROUGH the receiver's existing header, 0 when it must
 * first copy that header. Nothing else bumps these two counters, so `json_write_inplace` cannot be
 * misread as "an owned wrapper was entered" -- it is the wrapper's outcome, one level deeper.
 *
 * Deliberately NOT counted: the arms with NO existing backing to decide about -- `*_for_write`'s
 * fresh empty header, `unshare_*`'s NULL-backing passthrough -- and the immutable exact-node refusal.
 * json_puts / json_put_key_fast keep counting BOTH branches and stay comparable.
 *
 * The two counters exist only in the gates' build (HEY_RUNTIME_TEST_HOOKS). The shipped runtime makes
 * the same decision without recording it; the per-program answer to "which updates are proved in place"
 * comes from MIR's report instead. HEY_RC_COW_FORCE_SHARED=1 must drive json_write_inplace to 0 and
 * HEY_VIOLATE_COW_UNIQUENESS=1 must drive json_write_cow_copy to 0, because both hooks perturb
 * hey_rc_count_is_unique, the single predicate these counters report. */
HEY_RT_INTERNAL int hey_rc_write_decision(int reuse) {
#ifdef HEY_RUNTIME_TEST_HOOKS
  hey_alloc_count(reuse ? HEY_SHARD_JSON_WRITE_INPLACE : HEY_SHARD_JSON_WRITE_COW_COPY);
#endif
  return reuse;
}

/* Only hey_rc_cow_unshare_* reaches an in-place store: identity when refs==1, else shallow copy. The ABI shim clone MUST STAY -- borrowing it is unsound */
HEY_RT_INTERNAL HeyValue hey_rc_cow_unshare_object(HeyValue collection) {
  HeyJsonObject *object = collection.as.json_value;
  if (!object || hey_rc_write_decision(hey_rc_object_is_unique(object))) return collection;
  HeyJsonObject *copy = hey_json_object_clone(object);  /* shallow under COW */
  hey_value_release(collection);
  return hey_json_value_take(copy);
}

HEY_RT_INTERNAL HeyValue hey_rc_cow_unshare_array(HeyValue collection) {
  HeyJsonArray *array = collection.as.array_value;
  if (!array || hey_rc_write_decision(hey_rc_array_is_unique(array))) return collection;
  HeyJsonArray *copy = hey_json_array_clone(array);     /* shallow under COW */
  hey_value_release(collection);
  return hey_json_array_value_take(copy);
}

/* Barrier half for possibly-nil receivers: *inplace tells the caller the returned header IS the argument's backing, so it must not be released again */
static HeyJsonObject *hey_json_object_for_write(HeyValue collection, int *inplace) {
  *inplace = 0;
  if (collection.kind != HEY_JSON || !collection.as.json_value) return hey_json_object_new();
  if (hey_rc_write_decision(hey_rc_object_is_unique(collection.as.json_value))) {
    *inplace = 1;
    return collection.as.json_value;
  }
  return hey_json_object_clone(collection.as.json_value);
}

static HeyJsonArray *hey_json_array_for_write(HeyValue collection, int *inplace) {
  *inplace = 0;
  if (collection.kind != HEY_ARRAY || !collection.as.array_value) return hey_json_array_new();
  if (hey_rc_write_decision(hey_rc_array_is_unique(collection.as.array_value))) {
    *inplace = 1;
    return collection.as.array_value;
  }
  return hey_json_array_clone(collection.as.array_value);
}

HeyValue hey_json_array_new_values(size_t count, HeyValue values[]) {
  HeyJsonArray *array = hey_json_array_new();
  for (size_t i = 0; i < count; i++) hey_json_array_append_take(array, values[i]);
  return hey_json_array_value_take(array);
}

HeyValue hey_json_empty_array(void) {
  return hey_json_array_value_take(hey_json_array_new());
}

HeyValue hey_json_empty_object(void) {
  return hey_json_value_take(hey_json_object_new());
}


/* A native builder owns its allocation base, including any reserved SDS header.
 * Before finish that header is not a HeyStringBacking and cannot be released as
 * a String. Reserve may move the base; finish detaches it by clearing data. */
/* Core formatting & buffer helpers live in hey_rt_errors.c (rt_core). */

static void hey_json_append_value_mode(HeyBuffer *buffer, HeyValue value, int canonical);
static void hey_json_append_map_key(HeyBuffer *buffer, const char *key, size_t length);

static void hey_json_append_array_mode(HeyBuffer *buffer, HeyJsonArray *array, int canonical) {
  hey_buffer_append_char(buffer, '[');
  if (array && array->count) {
    HeyArrayRepr repr = hey_json_array_repr(array);
    if (repr == HEY_ARRAY_REPR_I64) {
      char num[24];
      const int64_t *vals = array->storage.i64_items;
      for (size_t i = 0; i < array->count; i++) {
        if (i > 0) hey_buffer_append_char(buffer, ',');
        int len = hey_i64_to_decimal(num, vals[i]);
        hey_buffer_append_slice(buffer, num, (size_t)len);
      }
    } else if (repr == HEY_ARRAY_REPR_RECORD) {
      HeyValue elem = hey_nil();
      void *elem_slots[] = {&elem};
      HeyFrameCleanup elem_frame;
      hey_frame_cleanup_push(&elem_frame, elem_slots, "V", 1);
      for (size_t i = 0; i < array->count; i++) {
        if (i > 0) hey_buffer_append_char(buffer, ',');
        elem = hey_json_array_clone_elem(array, i);
        hey_json_append_value_mode(buffer, elem, canonical);
        hey_value_release(elem);
        elem = hey_nil();
      }
      hey_frame_cleanup_pop(&elem_frame);
    } else {
      for (size_t i = 0; i < array->count; i++) {
        if (i > 0) hey_buffer_append_char(buffer, ',');
        hey_json_append_value_mode(buffer, hey_json_array_get_elem(array, i), canonical);
      }
    }
  }
  hey_buffer_append_char(buffer, ']');
}

typedef struct HeyJsonKeyValueView {
  const char *key;
  size_t key_length;
  HeyValue value;
} HeyJsonKeyValueView;

static int hey_json_pair_key_compare(const void *left, const void *right) {
  const HeyJsonKeyValueView *a = (const HeyJsonKeyValueView *)left;
  const HeyJsonKeyValueView *b = (const HeyJsonKeyValueView *)right;
  size_t length = a->key_length < b->key_length ? a->key_length : b->key_length;
  int order = length ? memcmp(a->key, b->key, length) : 0;
  return order ? order : (a->key_length > b->key_length) - (a->key_length < b->key_length);
}

/* Map keys are Strings or Ints (docket ruling Q1, Ruby's Hash): {1 => a} and {"1" => b} are different keys. The
 * object stores every key as bytes, so an Int key is stored as the byte 0xFF followed by its decimal digits. 0xFF
 * never occurs in UTF-8, so every UTF-8 String key is stored as itself and every existing lookup by name is
 * unchanged; the rare String key that does begin with 0xFF is stored behind a second 0xFF, which keeps the encoding
 * one-to-one. hey_map_key_value turns stored bytes back into the key value; a key of any other kind fails fast. */
#define HEY_MAP_INT_KEY_MARK '\xff'

HEY_RT_INTERNAL const char *hey_type_name_borrowed(const HeyValue *value);

/* The language's name for a value's type, as a Hey program writes it. */
static const char *hey_language_type_name(const HeyValue *value) {
  switch (value ? value->kind : HEY_NIL) {
  case HEY_STRING: return "String";
  case HEY_BYTES: return "Bytes";
  case HEY_INT: case HEY_BIGINT: return "Int";
  case HEY_FLOAT: return "Float";
  case HEY_BOOL: return "Bool";
  case HEY_ACTOR: return "Actor";
  case HEY_CALLABLE: return "Callable";
  case HEY_JSON: return "Map";
  case HEY_ARRAY: return "Array";
  case HEY_NIL: return "nil";
  default: return hey_type_name_borrowed(value);
  }
}

/* The message matches stdlib/HeyHir.hey's map_key_kind diagnostic, which HIR states at compile time too. */
static void hey_map_key_kind_error(const HeyValue *key, const char *op) {
  char message[160];
  (void)op;
  snprintf(message, sizeof(message), "a Map key must be a String or an Int, not %s", hey_language_type_name(key));
  hey_runtime_error(message);
}

/* The stored bytes for KEY go to data and length; owned is set to a malloc'd buffer the caller frees, or NULL.
 * Returns 0, after a runtime error, for a key that is neither a String nor an Int. */
static int hey_map_key_bytes(const HeyValue *key, const char *op, char **owned, const char **data, size_t *length) {
  *owned = NULL;
  if (key->kind == HEY_STRING) {
    if (hey_string_value_length(key) == 0 || hey_string_value_data(key)[0] != HEY_MAP_INT_KEY_MARK) {
      *data = hey_string_value_data(key) ? hey_string_value_data(key) : "";
      *length = hey_string_value_length(key);
      return 1;
    }
    *owned = (char *)hey_xmalloc(hey_string_value_length(key) + 2);
    (*owned)[0] = HEY_MAP_INT_KEY_MARK;
    memcpy(*owned + 1, hey_string_value_data(key), hey_string_value_length(key));
    (*owned)[hey_string_value_length(key) + 1] = '\0';
    *data = *owned;
    *length = hey_string_value_length(key) + 1;
    return 1;
  }
  if (key->kind == HEY_BYTES) {
    const char *bdata = (const char *)hey_bytes_value_data(key);
    size_t blen = hey_bytes_value_length(key);
    if (blen == 0 || bdata[0] != HEY_MAP_INT_KEY_MARK) {
      *data = bdata ? bdata : "";
      *length = blen;
      return 1;
    }
    *owned = (char *)hey_xmalloc(blen + 2);
    (*owned)[0] = HEY_MAP_INT_KEY_MARK;
    memcpy(*owned + 1, bdata, blen);
    (*owned)[blen + 1] = '\0';
    *data = *owned;
    *length = blen + 1;
    return 1;
  }
  if (key->kind == HEY_INT || key->kind == HEY_BIGINT) {
    char *digits = hey_value_to_owned_cstr(*key);
    size_t n = strlen(digits);
    *owned = (char *)hey_xmalloc(n + 2);
    (*owned)[0] = HEY_MAP_INT_KEY_MARK;
    memcpy(*owned + 1, digits, n + 1);
    free(digits);
    *data = *owned;
    *length = n + 1;
    return 1;
  }
  hey_map_key_kind_error(key, op);
  return 0;
}

/* Stored key bytes back to the key: an Int for 0xFF + digits, the String otherwise. */
static HeyValue hey_map_key_value(const char *key, size_t length) {
  if (length >= 2 && key[0] == HEY_MAP_INT_KEY_MARK) {
    if (key[1] == HEY_MAP_INT_KEY_MARK) return hey_string_from_range(key + 1, length - 1);
    HeyValue out;
    if (hey_bigint_parse_decimal(key + 1, length - 1, &out)) return out;
  }
  return hey_string_from_range(key, length);
}

/* A stored key in the JSON writer: an Int key displays as its digits and encodes as a JSON string of them (JSON
 * keys are strings, as Ruby's to_json writes them); a String key is written as itself. */
static void hey_json_append_map_key(HeyBuffer *buffer, const char *key, size_t length) {
  if (length >= 2 && key[0] == HEY_MAP_INT_KEY_MARK) {
    if (key[1] == HEY_MAP_INT_KEY_MARK) { hey_buffer_append_json_string_range(buffer, key + 1, length - 1); return; }
    if (hey_display_rendering_active()) {
      for (size_t i = 1; i < length; i++) hey_buffer_append_char(buffer, key[i]);
    } else {
      hey_buffer_append_json_string_range(buffer, key + 1, length - 1);
    }
    return;
  }
  hey_buffer_append_json_string_range(buffer, key, length);
}

static void hey_json_append_object_mode(HeyBuffer *buffer, HeyJsonObject *object, int canonical) {
  hey_buffer_append_char(buffer, '{');
  int first = 1;
  if (object && canonical) {
    /* Shallow (key, value) views, sorted; the record itself is not touched. */
    size_t count = object->count;
    HeyJsonKeyValueView *pairs = count ? (HeyJsonKeyValueView *)hey_xmalloc(count * sizeof(HeyJsonKeyValueView)) : NULL;
    void *pair_slots[] = {&pairs};
    HeyFrameCleanup pair_frame;
    hey_frame_cleanup_push(&pair_frame, pair_slots, "f", 1);
    size_t live = 0;
    HEY_JSON_FOREACH_KV(entry_key, entry_value, object) {
      pairs[live].key = entry_key;
      pairs[live].key_length = hey_json_key_length_at(object, entry_key__i);
      pairs[live].value = *entry_value;
      live++;
    }
    count = live;
    if (count > 1) qsort(pairs, count, sizeof(HeyJsonKeyValueView), hey_json_pair_key_compare);
    for (size_t i = 0; i < count; i++) {
      HeyJsonKeyValueView *pair = &pairs[i];
      if (!first) hey_buffer_append_char(buffer, ',');
      first = 0;
      hey_json_append_map_key(buffer, pair->key, pair->key_length);
      hey_buffer_append_char(buffer, ':');
      hey_json_append_value_mode(buffer, pair->value, canonical);
    }
    free(pairs); pairs = NULL;
    hey_frame_cleanup_pop(&pair_frame);
  } else if (object) {
    HEY_JSON_FOREACH_KV(entry_key, entry_value, object) {
      if (!first) hey_buffer_append_char(buffer, ',');
      first = 0;
      hey_json_append_map_key(buffer, entry_key, hey_json_key_length_at(object, entry_key__i));
      hey_buffer_append_char(buffer, ':');
      hey_json_append_value_mode(buffer, *entry_value, canonical);
    }
  }
  hey_buffer_append_char(buffer, '}');
}

static void hey_json_append_value_mode(HeyBuffer *buffer, HeyValue value, int canonical) {
  char number[64];
  switch (value.kind) {
  case HEY_SECRET:
    if (hey_display_rendering_active()) hey_buffer_append(buffer, "[secret]");
    else hey_runtime_error("Json.encode refuses a Secret; reveal it explicitly if it must be encoded");
    break;
  case HEY_TENSOR:
    if (hey_rt_tensor_ops && hey_rt_tensor_ops->append_json) {
      hey_rt_tensor_ops->append_json(buffer, value.as.tensor_value, canonical);
    } else {
      hey_buffer_append(buffer, "null");
    }
    break;
  case HEY_STRING:
    hey_buffer_append_json_string_range(buffer, hey_string_value_data(&value), hey_string_value_length(&value));
    break;
  case HEY_BYTES: {
    char *hex = hey_bytes_to_hex(hey_bytes_value_data(&value), hey_bytes_value_length(&value));
    hey_buffer_append(buffer, "{\"$bytes\":");
    hey_buffer_append_json_string(buffer, hex);
    hey_buffer_append_char(buffer, '}');
    free(hex);
    break;
  }
  case HEY_INT:
    hey_i64_to_decimal(number, value.as.int_value);
    hey_buffer_append(buffer, number);
    break;
  case HEY_BIGINT: {
    char *digits = (hey_rt_bigint_ops && hey_rt_bigint_ops->to_decimal) ? hey_rt_bigint_ops->to_decimal(value.as.bigint_value) : hey_strdup("0");
    hey_buffer_append(buffer, digits);
    free(digits);
    break;
  }
  case HEY_FLOAT:
    if (!(hey_display_rendering_active() ? hey_format_double_display(number, sizeof(number), value.as.float_value) : hey_format_double_shortest(number, sizeof(number), value.as.float_value))) {
      hey_runtime_error("JSON cannot encode a non-finite float");
      hey_buffer_append(buffer, "null");
    } else {
      hey_buffer_append(buffer, number);
    }
    break;
  case HEY_BOOL:
    hey_buffer_append(buffer, value.as.bool_value ? "true" : "false");
    break;
  case HEY_JSON:
    hey_json_append_object_mode(buffer, value.as.json_value, canonical);
    break;
  case HEY_ARRAY:
    hey_json_append_array_mode(buffer, value.as.array_value, canonical);
    break;
  case HEY_NIL:
    hey_buffer_append(buffer, "null");
    break;
  case HEY_IO_HANDLE:
  case HEY_NATIVE_HANDLE:
  case HEY_ACTOR:
  case HEY_ACTOR_DEFINITION:
  case HEY_STOP:
    /* A runtime resource is not data: displayed it shows its own text, encoded it is refused, never a silent null. */
    if (hey_display_rendering_active()) {
      char *text = hey_value_to_owned_cstr(value);
      hey_buffer_append(buffer, text);
      free(text);
    } else {
      char message[128];
      snprintf(message, sizeof(message), "Json.encode refuses %s; it is a runtime resource, not data", hey_type_name_borrowed(&value));
      hey_runtime_error(message);
      hey_buffer_append(buffer, "null");
    }
    break;
  case HEY_CALLABLE:
    /* Never encode a function to JSON -- a document that can name a callable is a deserialization gadget (DECISIONS-authority-extract-2026-08-11.txt:148-153) */
    hey_runtime_error("JSON cannot encode a function");
    hey_buffer_append(buffer, "null");
    break;
  }
}

static char *hey_json_owned_text_mode(HeyValue value, int canonical) {
  HeyBuffer buffer;
  hey_buffer_init(&buffer);
  void *buffer_slots[] = {&buffer.data};
  HeyFrameCleanup buffer_frame;
  hey_frame_cleanup_push(&buffer_frame, buffer_slots, "f", 1);
  hey_json_append_value_mode(&buffer, value, canonical);
  hey_frame_cleanup_pop(&buffer_frame);
  return buffer.data;
}

static char *hey_json_owned_text(HeyValue value) {
  return hey_json_owned_text_mode(value, 0);
}


HEY_RT_INTERNAL const char *hey_shape_kind_name(HeyValue value) {
  switch (value.kind) {
  case HEY_JSON: return "map";
  case HEY_ARRAY: return "array";
  case HEY_STRING: return "string";
  case HEY_BYTES: return "bytes";
  case HEY_INT: return "int";
  case HEY_BIGINT: return "int";
  case HEY_SECRET: return "secret";
  case HEY_TENSOR: return "tensor";
  case HEY_NATIVE_HANDLE: return "native_handle";
  case HEY_FLOAT: return "float";
  case HEY_BOOL: return "bool";
  case HEY_ACTOR: return "actor";
  case HEY_CALLABLE: return "callable";
  case HEY_ACTOR_DEFINITION: return "actor_definition";
  case HEY_STOP: return "stop";
  case HEY_NIL:
  default: return "nil";
  }
}

static unsigned long hey_shape_id_for_value(HeyValue value, const char **name_out) {
  if (value.kind == HEY_JSON && value.as.json_value) {
    HeyJsonObject *obj = value.as.json_value;
    uint32_t sid = obj->shape_id;
    if (!sid) {
      uint32_t refs = __atomic_load_n(&obj->refs, __ATOMIC_ACQUIRE);
      if (refs < HEY_IMMORTAL_REFS32 && !(refs & HEY_RC_SHARED_ATOMIC_BIT32)) {
        hey_json_object_refresh_shape(obj);
        sid = obj->shape_id;
      } else {
        char *name = hey_json_object_shape_name(obj);
        sid = (uint32_t)hey_shape_intern(name);
        free(name);
      }
    }
    if (name_out) {
      const char *registered = hey_shape_registry_name(sid);
      *name_out = registered ? registered : "{}";
    }
    return sid;
  }
  if (value.kind == HEY_ARRAY) {
    if (name_out) *name_out = "[]";
    return hey_shape_intern("[]");
  }
  const char *kind = hey_shape_kind_name(value);
  if (name_out) *name_out = kind;
  return hey_shape_intern(kind);
}

HeyValue hey_shape_id_value(HeyValue value) {
  hey_alloc_stats_add(&hey_alloc_stats.shape_queries, 1);
  unsigned long id = hey_shape_id_for_value(value, NULL);
  hey_value_release(value);
  return hey_int((long)id);
}

HeyValue hey_shape_value(HeyValue value) {
  hey_alloc_stats_add(&hey_alloc_stats.shape_queries, 1);
  const char *shape_name = NULL;
  unsigned long id = hey_shape_id_for_value(value, &shape_name);
  HeyJsonObject *object = hey_json_object_new();
  hey_json_object_set_take(object, "id", hey_int((long)id));
  hey_json_object_set_take(object, "kind", hey_string(hey_shape_kind_name(value)));
  hey_json_object_set_take(object, "name", hey_string(shape_name ? shape_name : ""));
  if (value.kind == HEY_JSON && value.as.json_value) {
    HeyJsonArray *keys = hey_json_array_new();
    long arity = 0;
    HEY_JSON_FOREACH_KV(entry_key, entry_value, value.as.json_value) {
      hey_json_array_append_take(keys, hey_map_key_value(entry_key, hey_json_key_length_at(value.as.json_value, entry_key__i)));
      arity++;
    }
    hey_json_object_set_take(object, "keys", hey_json_array_value_take(keys));
    hey_json_object_set_take(object, "arity", hey_int(arity));
  } else if (value.kind == HEY_ARRAY && value.as.array_value) {
    hey_json_object_set_take(object, "keys", hey_json_empty_array());
    hey_json_object_set_take(object, "arity", hey_int((long)value.as.array_value->count));
  } else {
    hey_json_object_set_take(object, "keys", hey_json_empty_array());
    hey_json_object_set_take(object, "arity", hey_int(0));
  }
  hey_value_release(value);
  return hey_json_value_take(object);
}

int hey_value_is_stop(HeyValue value) {
  return value.kind == HEY_STOP && value.as.int_value != HEY_STOP_CHILD_DOWN && value.as.int_value != HEY_STOP_ACTOR_INIT;
}

HEY_RT_INTERNAL int hey_value_is_child_down(HeyValue value) {
  return value.kind == HEY_STOP && value.as.int_value == HEY_STOP_CHILD_DOWN;
}

/* hey_value_to_owned_cstr lives in hey_rt_errors.c (rt_core). */

/* A Range owns exact language Int endpoints. Borrowed views never narrow them
 * to a machine counter or manufacture ownership credits. */
static int hey_range_values(const HeyValue *value, const HeyValue **start_out, const HeyValue **stop_out) {
  if (!value || value->kind != HEY_JSON || !value->as.json_value) return 0;
  HeyValue *kind = hey_json_find_value(value->as.json_value, "kind");
  HeyValue *start = hey_json_find_value(value->as.json_value, "start");
  HeyValue *stop = hey_json_find_value(value->as.json_value, "stop");
  if (!kind || kind->kind != HEY_STRING || hey_string_value_compare_cstr(kind, "range") != 0) return 0;
  if (!start || !hey_value_is_int(*start) || !stop || !hey_value_is_int(*stop)) return 0;
  if (start_out) *start_out = start;
  if (stop_out) *stop_out = stop;
  return 1;
}

static int hey_range_is_exclusive(const HeyValue *value) {
  if (!value || value->kind != HEY_JSON || !value->as.json_value) return 1;
  HeyValue *excl = hey_json_find_value(value->as.json_value, "exclusive");
  if (!excl) return 1;
  return excl->kind == HEY_BOOL ? excl->as.bool_value != 0 : 1;
}

static HeyValue hey_range_stop_excl_cloned(const HeyValue *range_val, const HeyValue *stop) {
  if (hey_range_is_exclusive(range_val)) return hey_value_clone(*stop);
  return hey_int_add_any(hey_value_clone(*stop), hey_int(1));
}

/* Legacy machine-counter consumers must refuse an unrepresentable range;
 * canonical length, indexing and iteration use the exact endpoint view. */
static int hey_range_bounds(const HeyValue *value, long *start_out, long *stop_out) {
  const HeyValue *start, *stop;
  if (!hey_range_values(value, &start, &stop)) return 0;
  int excl = hey_range_is_exclusive(value);
  if (start->kind != HEY_INT || stop->kind != HEY_INT || (!excl && stop->as.int_value == LONG_MAX)) {
    hey_runtime_error("range exceeds machine-counter ABI");
    return 0;
  }
  long eff_stop = excl ? stop->as.int_value : stop->as.int_value + 1;
  if (start->as.int_value < 0 && eff_stop > LONG_MAX + start->as.int_value) {
    hey_runtime_error("range exceeds machine-counter ABI");
    return 0;
  }
  if (start_out) *start_out = start->as.int_value;
  if (stop_out) *stop_out = eff_stop;
  return 1;
}

static HeyValue hey_range_length_borrowed(const HeyValue *range_val, const HeyValue *start, const HeyValue *stop) {
  HeyValue eff_stop = hey_range_stop_excl_cloned(range_val, stop);
  if (hey_int_compare_any(eff_stop, *start) <= 0) {
    hey_value_release(eff_stop);
    return hey_int(0);
  }
  return hey_int_sub_any(eff_stop, hey_value_clone(*start));
}

static HeyValue hey_range_index_borrowed(const HeyValue *range_val, const HeyValue *start, const HeyValue *stop, const HeyValue *index) {
  if (!hey_value_is_int(*index)) return hey_nil();
  HeyValue eff_stop = hey_range_stop_excl_cloned(range_val, stop);
  if (hey_int_compare_any(*index, hey_int(0)) < 0) {
    HeyValue len = hey_int_compare_any(eff_stop, *start) <= 0 ? hey_int(0) : hey_int_sub_any(hey_value_clone(eff_stop), hey_value_clone(*start));
    HeyValue norm = hey_int_add_any(len, hey_value_clone(*index));
    if (hey_int_compare_any(norm, hey_int(0)) < 0) {
      hey_value_release(norm);
      hey_value_release(eff_stop);
      return hey_nil();
    }
    HeyValue candidate = hey_int_add_any(hey_value_clone(*start), norm);
    int ok = hey_int_compare_any(candidate, eff_stop) < 0;
    hey_value_release(eff_stop);
    if (ok) return candidate;
    hey_value_release(candidate);
    return hey_nil();
  }
  HeyValue candidate = hey_int_add_any(hey_value_clone(*start), hey_value_clone(*index));
  int ok = hey_int_compare_any(candidate, eff_stop) < 0;
  hey_value_release(eff_stop);
  if (ok) return candidate;
  hey_value_release(candidate);
  return hey_nil();
}

static HeyValue hey_range_make(HeyValue start_value, HeyValue stop_value, int exclusive) {
  void *slots[] = {&start_value, &stop_value};
  HeyFrameCleanup frame;
  hey_frame_cleanup_push(&frame, slots, "VV", 2);
  if (!hey_value_is_int(start_value) || !hey_value_is_int(stop_value)) {
    hey_runtime_error(exclusive ? "half-open ranges require integer bounds" : "closed ranges require integer bounds");
    hey_value_release(start_value); start_value = hey_nil();
    hey_value_release(stop_value); stop_value = hey_nil();
    hey_frame_cleanup_pop(&frame);
    return hey_nil();
  }
  HeyJsonObject *range = hey_json_object_new();
  hey_json_object_set_take(range, "kind", hey_string("range"));
  hey_json_object_set_take(range, "start", start_value); start_value = hey_nil();
  hey_json_object_set_take(range, "stop", stop_value); stop_value = hey_nil();
  hey_json_object_set_take(range, "step", hey_int(1));
  hey_json_object_set_take(range, "exclusive", hey_bool(exclusive ? 1 : 0));
  hey_frame_cleanup_pop(&frame);
  return hey_json_value_take(range);
}

HeyValue hey_range_until(HeyValue start_value, HeyValue stop_value) {
  return hey_range_make(start_value, stop_value, 1);
}

HeyValue hey_range_closed(HeyValue start_value, HeyValue stop_value) {
  return hey_range_make(start_value, stop_value, 0);
}

/* `xs[i]`: a List or Bytes read at an Int position fails fast with kind index when the position is outside the
 * value (docket C4); every other read is get's. `get(xs, i)` (hey_json_get) is the one read that answers nil.
 * Answers 1 when the read may go ahead; otherwise the unit has failed with kind index. */
/* The one message and failure of a subscript read outside a List or Bytes (interpreter and native alike). */
static void hey_index_outside_fail(long index, size_t count, const char *what) {
  char message[128];
  snprintf(message, sizeof(message), "index %ld is %s a %s of %zu", index, index < 0 ? "before the start of" : "past the end of",
           what, count);
  hey_runtime_fail(HEY_FAILURE_INDEX, message);
}

static int hey_index_position_in_range(const HeyValue *collection, long index) {
  long rs = 0, re = 0;
  if (collection && hey_range_bounds(collection, &rs, &re)) {
    long length = re > rs ? re - rs : 0;
    long norm = index < 0 ? length + index : index;
    if (norm >= 0 && norm < length) return 1;
    hey_index_outside_fail(index, (size_t)length, "Range");
    return 0;
  }
  if (!collection || (collection->kind != HEY_ARRAY && collection->kind != HEY_BYTES)) return 1;
  size_t count = collection->kind == HEY_ARRAY ? (collection->as.array_value ? collection->as.array_value->count : 0)
                                               : hey_bytes_value_length(collection);
  if (index >= 0 && (size_t)index < count) return 1;
  hey_index_outside_fail(index, count, collection->kind == HEY_ARRAY ? "List" : "Bytes");
  return 0;
}

/* A put (`put(xs, i, v)` or `set xs[i] = v`) outside a List: the one failure and message of the interpreter and the boxed List. */
static void hey_llvm_list_put_outside(void) {
  hey_runtime_fail(HEY_FAILURE_INDEX, "put array index out of bounds");
}

/* Full semantic Int positions are checked before any narrowing. Map keys are
 * not positions and retain the counted String/BigInt key contract. */
static int hey_index_value_in_range(const HeyValue *collection, const HeyValue *key) {
  if (!collection || !key || (collection->kind != HEY_ARRAY && collection->kind != HEY_BYTES) || !hey_value_is_int(*key)) return 1;
  size_t count = collection->kind == HEY_ARRAY ? (collection->as.array_value ? collection->as.array_value->count : 0) : hey_bytes_value_length(collection);
  size_t position;
  if (hey_int_index_size_borrowed(key, &position) && position < count) return 1;
  if (key->kind == HEY_INT) {
    hey_index_outside_fail(key->as.int_value, count, collection->kind == HEY_ARRAY ? "List" : "Bytes");
    return 0;
  }
  char *digits = NULL;
  HeyBuffer message;
  hey_buffer_init(&message);
  void *slots[] = {&digits, &message.data};
  HeyFrameCleanup frame;
  hey_frame_cleanup_push(&frame, slots, "ff", 2);
  digits = hey_value_to_owned_cstr(*key);
  hey_buffer_append(&message, "index ");
  hey_buffer_append(&message, digits);
  hey_buffer_append(&message, digits[0] == '-' ? " is before the start of a " : " is past the end of a ");
  hey_buffer_append(&message, collection->kind == HEY_ARRAY ? "List of " : "Bytes of ");
  char length[32];
  snprintf(length, sizeof(length), "%zu", count);
  hey_buffer_append(&message, length);
  hey_runtime_fail_range(HEY_FAILURE_INDEX, message.data, message.length);
  free(digits); free(message.data);
  hey_frame_cleanup_pop(&frame);
  return 0;
}

HeyValue hey_json_get_key(HeyValue collection, const char *key) {
  hey_alloc_count(HEY_SHARD_JSON_GET_KEY_FAST);
  if (collection.kind != HEY_JSON) {
    /* Print the offending VALUE, not just its kind: it is often the only thing naming the producer. */
    char message[224];
    char detail[48];
    detail[0] = '\0';
    if (collection.kind == HEY_INT) snprintf(detail, sizeof(detail), " (value %lld)", (long long)collection.as.int_value);
    else if (collection.kind == HEY_BOOL) snprintf(detail, sizeof(detail), " (value %s)", collection.as.int_value ? "true" : "false");
    snprintf(message, sizeof(message), "get string-key fast path expects a JSON object; got %s%s for key %s", hey_shape_kind_name(collection), detail, key ? key : "");
    hey_runtime_error(message);
    hey_value_release(collection);
    return hey_nil();
  }
  HeyValue *found = hey_json_find_value(collection.as.json_value, key ? key : "");
  HeyValue result = found ? hey_value_clone(*found) : hey_nil();
  hey_value_release(collection);
  return result;
}

HEY_RT_INTERNAL const char *hey_type_name_borrowed(const HeyValue *value);

HeyValue hey_json_put(HeyValue collection, HeyValue key, HeyValue value) {
  hey_alloc_count(HEY_SHARD_JSON_PUTS);
  char *owned_key = NULL;
  void *owned_slots[] = {&collection, &key, &value, &owned_key};
  HeyFrameCleanup owned_frame;
  hey_frame_cleanup_push(&owned_frame, owned_slots, "VVVf", 4);
  HeyValue result = hey_nil();
  if (collection.kind == HEY_JSON || collection.kind == HEY_NIL) {
    int inplace = 0;
    HeyJsonObject *copy = hey_json_object_for_write(collection, &inplace);
    /* Move the COW result into the guarded credit before key/storage can fail. */
    if (!inplace) hey_value_release(collection);
    collection = hey_json_value_take(copy);
    const char *key_bytes = NULL;
    size_t key_length = 0;
    if (!hey_map_key_bytes(&key, "put", &owned_key, &key_bytes, &key_length)) goto done;
    HeyValue field = value;
    value = hey_nil(); /* set_take consumes the field even when it rejects it. */
    hey_json_object_set_take_range(copy, key_bytes, key_length, field);
    result = collection;
    collection = hey_nil();
    goto done;
  }
  if (collection.kind == HEY_ARRAY) {
    if (!hey_value_is_int(key)) {
      hey_runtime_error("put array index must be an integer");
      goto done;
    }
    HeyJsonArray *source = collection.as.array_value;
    size_t index;
    if (!source || !hey_int_index_size_borrowed(&key, &index) || index >= source->count) {
      hey_llvm_list_put_outside();
      goto done;
    }
    int inplace = 0;
    HeyJsonArray *copy = hey_json_array_for_write(collection, &inplace);
    if (!inplace) hey_value_release(collection);
    collection = hey_json_array_value_take(copy);
    HeyValue field = value;
    value = hey_nil();
    hey_json_array_set_take(copy, (size_t)index, field);
    result = collection;
    collection = hey_nil();
    goto done;
  }
  hey_runtime_error("put expects a JSON object, array, or nil");
done:
  hey_value_release(collection);
  hey_value_release(key);
  hey_value_release(value);
  free(owned_key);
  hey_frame_cleanup_pop(&owned_frame);
  return result;
}

HeyValue hey_json_put_key(HeyValue collection, const char *key, HeyValue value) {
  hey_alloc_count(HEY_SHARD_JSON_PUT_KEY_FAST);
  if (collection.kind == HEY_JSON || collection.kind == HEY_NIL) {
    int inplace = 0;  /* I5 (b): see hey_json_put's object arm */
    HeyJsonObject *copy = hey_json_object_for_write(collection, &inplace);
    hey_json_object_set_take(copy, key ? key : "", value);
    if (!inplace) hey_value_release(collection);
    return hey_json_value_take(copy);
  }
  hey_runtime_error("put string-key fast path expects a JSON object or nil");
  hey_value_release(collection);
  hey_value_release(value);
  return hey_nil();
}

HeyValue hey_json_push(HeyValue collection, HeyValue value) {
  /* These are the two incoming credits, including a cloned field rejected by
   * storage. Publish a COW replacement to this same owner slot before storage
   * can unwind. append_take consumes the field on success and rejection. */
  void *owned_slots[] = {&collection, &value};
  HeyFrameCleanup owned_frame;
  hey_frame_cleanup_push(&owned_frame, owned_slots, "VV", 2);
  if (collection.kind != HEY_ARRAY) {
    hey_runtime_error("push expects a JSON array");
    hey_value_release(collection);
    hey_value_release(value);
    collection = hey_nil();
    value = hey_nil();
    hey_frame_cleanup_pop(&owned_frame);
    return hey_nil();
  }
  /* In-place append keeps push O(1) amortized (spec 635 pins the semantics); under copy-on-write the argument can alias, so hey_rc_cow_unshare_array is load-bearing. */
  if (!collection.as.array_value) collection.as.array_value = hey_json_array_new();
  collection = hey_rc_cow_unshare_array(collection);
  HeyValue field = value;
  value = hey_nil();
  hey_json_array_append_take(collection.as.array_value, field);
  HeyValue result = collection;
  collection = hey_nil();
  hey_frame_cleanup_pop(&owned_frame);
  return result;
}

#ifdef HEY_RUNTIME_TEST_HOOKS
/* Mutates the existing backing in place and returns the same HeyValue with no release, so the guard measures semantics, not a use-after-free. */
HEY_RT_INTERNAL HeyValue hey_value_semantics_violation_perturb(HeyValue value) {
  /* Idempotent on purpose: one marker applied once keeps every forced-violation transcript deterministic. */
  switch (value.kind) {
  case HEY_JSON:
    if (!value.as.json_value) value.as.json_value = hey_json_object_new();
    if (!hey_json_find_value(value.as.json_value, "__violated__"))
      hey_json_object_set_take(value.as.json_value, "__violated__", hey_int(1));
    return value;
  case HEY_ARRAY: {
    if (!value.as.array_value) value.as.array_value = hey_json_array_new();
    HeyJsonArray *array = value.as.array_value;
    HeyValue last = array->count ? hey_json_array_get_elem(array, array->count - 1) : hey_nil();
    if (!(last.kind == HEY_STRING &&
          hey_string_value_compare_cstr(&last, "__violated__") == 0))
      hey_json_array_append_take(array, hey_string("__violated__"));
    return value;
  }
  default: {
    static int reported = 0;
    if (!reported) {
      reported = 1;
      fprintf(stderr, "hey: HEY_VIOLATE_VALUE_SEMANTICS cannot perturb kind %d in place; "
                      "that site injected NOTHING (this is a gap in the falsification "
                      "hook, not a green guard)\n", (int)value.kind);
    }
    return value;
  }
  }
}
#endif

HEY_RT_INTERNAL HeyValue hey_big_make(const uint64_t *d, size_t n, int neg);

static HeyValue hey_json_len_value_borrowed(const HeyValue *value) {
  uint64_t result = 0;
  const HeyValue *range_start, *range_stop;
  HeyValue view = *value;
  if (hey_range_values(&view, &range_start, &range_stop)) {
    return hey_range_length_borrowed(&view, range_start, range_stop);
  } else if (view.kind == HEY_JSON) {
    result = hey_json_object_count(view.as.json_value);
  } else if (view.kind == HEY_ARRAY) {
    result = view.as.array_value ? view.as.array_value->count : 0;
  } else if (view.kind == HEY_STRING) {
    result = hey_string_length(&view);
  } else if (view.kind == HEY_BYTES) {
    result = hey_bytes_value_length(&view);
  } else {
    hey_runtime_error("len expects a JSON object, JSON array, string, or bytes");
  }
  return hey_big_make(&result, 1, 0);
}

HeyValue hey_json_len(HeyValue value) {
  void *slots[] = {&value};
  HeyFrameCleanup frame;
  hey_frame_cleanup_push(&frame, slots, "V", 1);
  HeyValue result = hey_json_len_value_borrowed(&value);
  hey_value_release(value); value = hey_nil();
  hey_frame_cleanup_pop(&frame);
  return result;
}

HeyValue hey_json_delete(HeyValue collection, HeyValue key) {
  if (collection.kind == HEY_JSON) {
    char *owned_key = NULL;
    const char *key_bytes = NULL;
    size_t key_length = 0;
    if (!hey_map_key_bytes(&key, "delete", &owned_key, &key_bytes, &key_length)) {
      hey_value_release(collection); hey_value_release(key); return hey_nil();
    }
    /* Preserve typed/counted key validation before taking the ordinary-map no-op. */
    if (!hey_json_find_value_range(collection.as.json_value, key_bytes, key_length)) {
      free(owned_key);
      hey_value_release(key);
      return collection;
    }
    HeyJsonObject *copy = hey_json_object_new();
    /* Size the entry array once from the known result size instead of reallocating up the doubling ladder. */
    hey_json_object_reserve_exact(copy, hey_json_object_count(collection.as.json_value));
    HEY_JSON_FOREACH_KV(entry_key, entry_value, collection.as.json_value) {
      if (!hey_json_key_equal_range(entry_key, hey_json_key_length_at(collection.as.json_value, entry_key__i), key_bytes, key_length))
        hey_json_object_copy_entry(copy, collection.as.json_value, entry_key__i);
    }
    copy->shape_id = 0;
    free(owned_key);
    hey_value_release(collection); hey_value_release(key);
    return hey_json_value_take(copy);
  }
  if (collection.kind == HEY_ARRAY) {
    if (key.kind != HEY_INT) {
      hey_runtime_error("delete array index must be an integer");
      hey_value_release(collection); hey_value_release(key); return hey_nil();
    }
    HeyJsonArray *copy = hey_json_array_new();
    long index = key.as.int_value;
    HeyJsonArray *array = collection.as.array_value;
    for (size_t i = 0; array && i < array->count; i++) if ((long)i != index) hey_json_array_append_take(copy, hey_json_array_clone_elem(array, i));
    hey_value_release(collection); hey_value_release(key);
    return hey_json_array_value_take(copy);
  }
  hey_runtime_error("delete expects a JSON object or array");
  hey_value_release(collection); hey_value_release(key);
  return hey_nil();
}

HeyValue hey_json_keys(HeyValue value) {
  HeyJsonArray *array = hey_json_array_new();
  HeyValue result_owner = hey_json_array_value_take(array);
  void *owned_slots[] = {&value, &result_owner};
  HeyFrameCleanup owned_frame;
  hey_frame_cleanup_push(&owned_frame, owned_slots, "VV", 2);
  if (value.kind == HEY_JSON) {
    HEY_JSON_FOREACH_KV(entry_key, entry_value, value.as.json_value) hey_json_array_append_take(array, hey_map_key_value(entry_key, hey_json_key_length_at(value.as.json_value, entry_key__i)));
  } else if (value.kind == HEY_ARRAY) {
    for (size_t i = 0; value.as.array_value && i < value.as.array_value->count; i++) hey_json_array_append_take(array, hey_int((long)i));
  } else {
    hey_runtime_error("keys expects a JSON object or array");
  }
  hey_value_release(value); value = hey_nil();
  hey_frame_cleanup_pop(&owned_frame);
  return result_owner;
}

HeyValue hey_json_values(HeyValue value) {
  HeyJsonArray *array = hey_json_array_new();
  HeyValue result_owner = hey_json_array_value_take(array);
  void *owned_slots[] = {&value, &result_owner};
  HeyFrameCleanup owned_frame;
  hey_frame_cleanup_push(&owned_frame, owned_slots, "VV", 2);
  if (value.kind == HEY_JSON) {
    HEY_JSON_FOREACH_KV(entry_key, entry_value, value.as.json_value) hey_json_array_append_take(array, hey_value_clone(*entry_value));
  } else if (value.kind == HEY_ARRAY) {
    if (value.as.array_value) hey_json_array_extend_from(array, value.as.array_value);
  } else {
    hey_runtime_error("values expects a JSON object or array");
  }
  hey_value_release(value); value = hey_nil();
  hey_frame_cleanup_pop(&owned_frame);
  return result_owner;
}

HeyValue hey_json_entries(HeyValue value) {
  HeyJsonArray *array = hey_json_array_new();
  HeyValue result_owner = hey_json_array_value_take(array), entry_owner = hey_nil();
  void *owned_slots[] = {&value, &result_owner, &entry_owner};
  HeyFrameCleanup owned_frame;
  hey_frame_cleanup_push(&owned_frame, owned_slots, "VVV", 3);
  if (value.kind == HEY_JSON) {
    HEY_JSON_FOREACH_KV(entry_key, entry_value, value.as.json_value) {
      HeyJsonArray *entry = hey_json_array_new(); entry_owner = hey_json_array_value_take(entry);
      hey_json_array_append_take(entry, hey_map_key_value(entry_key, hey_json_key_length_at(value.as.json_value, entry_key__i)));
      hey_json_array_append_take(entry, hey_value_clone(*entry_value));
      HeyValue moved_entry = entry_owner; entry_owner = hey_nil();
      hey_json_array_append_take(array, moved_entry);
    }
  } else if (value.kind == HEY_ARRAY) {
    for (size_t i = 0; value.as.array_value && i < value.as.array_value->count; i++) {
      HeyJsonArray *entry = hey_json_array_new(); entry_owner = hey_json_array_value_take(entry);
      hey_json_array_append_take(entry, hey_int((long)i));
      hey_json_array_append_take(entry, hey_json_array_clone_elem(value.as.array_value, i));
      HeyValue moved_entry = entry_owner; entry_owner = hey_nil();
      hey_json_array_append_take(array, moved_entry);
    }
  } else {
    hey_runtime_error("entries expects a map/object or array");
  }
  hey_value_release(value); value = hey_nil();
  hey_frame_cleanup_pop(&owned_frame);
  return result_owner;
}

HEY_RT_INTERNAL const char *hey_type_name_borrowed(const HeyValue *value);

HeyValue hey_type(HeyValue value) {
  /* ONE mapping shared with the borrowed read path, so the consuming and borrowing spellings of `type` cannot drift. */
  const char *name = hey_type_name_borrowed(&value);
  hey_value_release(value);
  return hey_string(name);
}

HeyValue hey_json_stringify(HeyValue value) {
  char *text = NULL;
  void *owned_slots[] = {&value, &text};
  HeyFrameCleanup owned_frame;
  hey_frame_cleanup_push(&owned_frame, owned_slots, "Vf", 2);
  text = hey_json_owned_text(value);
  hey_value_release(value); value = hey_nil();
  HeyValue result = hey_string(text);
  free(text); text = NULL;
  hey_frame_cleanup_pop(&owned_frame);
  return result;
}

HeyValue hey_json_stringify_canonical(HeyValue value) {
  char *text = NULL;
  void *owned_slots[] = {&value, &text};
  HeyFrameCleanup owned_frame;
  hey_frame_cleanup_push(&owned_frame, owned_slots, "Vf", 2);
  text = hey_json_owned_text_mode(value, 1);
  hey_value_release(value); value = hey_nil();
  HeyValue result = hey_string(text);
  free(text); text = NULL;
  hey_frame_cleanup_pop(&owned_frame);
  return result;
}

/* Borrowed readers never release the pointee on any path, errors included (the originals do -> double free), and bump the same counter once. Specs 250/365/645. */

static HeyValue hey_json_get_key_borrowed_range(const HeyValue *object, const char *key, size_t length) {
  if (!object) return hey_nil();
  hey_alloc_count(HEY_SHARD_JSON_GET_KEY_FAST);
  if (object->kind != HEY_JSON) {
    /* Marked BORROWED so the two identically-worded messages can be told apart in a log. */
    char message[224];
    char detail[48];
    detail[0] = '\0';
    if (object->kind == HEY_INT) snprintf(detail, sizeof(detail), " (value %lld)", (long long)object->as.int_value);
    else if (object->kind == HEY_BOOL) snprintf(detail, sizeof(detail), " (value %s)", object->as.int_value ? "true" : "false");
    snprintf(message, sizeof(message), "get string-key fast path [borrowed] expects a JSON object; got %s%s for key %s", hey_shape_kind_name(*object), detail, key);
    hey_runtime_error(message);
    /* NO hey_value_release here: hey_json_get_key releases because it OWNS its argument; we borrow the caller's box. */
    return hey_nil();
  }
  HeyValue *found = hey_json_find_value_range(object->as.json_value, key, length);
  return found ? hey_value_clone(*found) : hey_nil();
}

HEY_RT_INTERNAL HeyValue hey_json_get_key_borrowed(const HeyValue *object, const char *key) {
  if (!key) key = "";
  return hey_json_get_key_borrowed_range(object, key, strlen(key));
}

/* KEY is an SDS String from compiled code (NULL reads as the empty String). */
static HeyValue hey_json_get_key_borrowed_sds(const HeyValue *object, const char *key) {
  return key ? hey_json_get_key_borrowed_range(object, key, hey_sds_length(key)) : hey_json_get_key_borrowed_range(object, "", 0);
}

HEY_RT_INTERNAL HeyValue hey_json_get_borrowed(const HeyValue *collection, const HeyValue *key) {
  if (!collection || !key) return hey_nil();
  if (collection->kind == HEY_JSON && (key->kind == HEY_STRING || key->kind == HEY_BYTES)) {
    const char *kdata = key->kind == HEY_STRING ? hey_string_value_data(key) : (const char *)hey_bytes_value_data(key);
    size_t klen = key->kind == HEY_STRING ? hey_string_value_length(key) : hey_bytes_value_length(key);
    if (klen == 0 || kdata[0] != HEY_MAP_INT_KEY_MARK) {
      hey_alloc_count(HEY_SHARD_JSON_GETS);
      HeyValue *found = hey_json_find_value_range(collection->as.json_value, kdata ? kdata : "", klen);
      return found ? hey_value_clone(*found) : hey_nil();
    }
  }
  HeyValue receiver = *collection;
  HeyValue position = *key;
  collection = &receiver; key = &position;
  hey_alloc_count(HEY_SHARD_JSON_GETS);
  const HeyValue *range_start, *range_stop;
  if (hey_value_is_int(*key) && hey_range_values(collection, &range_start, &range_stop)) {
    return hey_range_index_borrowed(collection, range_start, range_stop, key);
  }
  if (collection->kind == HEY_JSON) {
    char *owned_key = NULL;
    const char *key_bytes = NULL;
    size_t key_length = 0;
    void *slots[] = {&owned_key};
    HeyFrameCleanup frame;
    hey_frame_cleanup_push(&frame, slots, "f", 1);
    HeyValue result = hey_nil();
    if (hey_map_key_bytes(key, "get", &owned_key, &key_bytes, &key_length)) {
      HeyValue *found = hey_json_find_value_range(collection->as.json_value, key_bytes, key_length);
      result = found ? hey_value_clone(*found) : hey_nil();
    }
    free(owned_key); owned_key = NULL;
    hey_frame_cleanup_pop(&frame);
    return result;
  }
  if (collection->kind == HEY_ARRAY) {
    if (!hey_value_is_int(*key)) {
      hey_runtime_error("get array index must be an integer");
      return hey_nil();
    }
    if (!hey_index_value_in_range(collection, key)) return hey_nil();
    size_t index = 0;
    HeyJsonArray *array = collection->as.array_value;
    hey_int_index_size_borrowed(key, &index);
    return hey_json_array_clone_elem(array, index);
  }
  if (collection->kind == HEY_BYTES) {
    if (!hey_value_is_int(*key)) {
      hey_runtime_error("get bytes index must be an integer");
      return hey_nil();
    }
    if (!hey_index_value_in_range(collection, key)) return hey_nil();
    size_t index = 0;
    hey_int_index_size_borrowed(key, &index);
    return hey_int((long)hey_bytes_value_data(collection)[index]);
  }
  if (collection->kind == HEY_STRING) {
    hey_runtime_error("a String has no position index; loop with `for ch in s`, or index the bytes with `bytes(s)[i]`");
    return hey_nil();
  }
  hey_runtime_error("get expects a JSON object or array");

  return hey_nil();
}

/* One `has` dispatch for both lanes: JSON+string, ARRAY+int, else raise. Fail-closed, no default arm; a NULL side answers emptily. */
HEY_RT_INTERNAL int hey_json_has_borrowed(const HeyValue *collection, const HeyValue *key) {
  /* R5b: `has?` is a query -- views only, neither side released, and the int result carries no borrow. */
  HeyValue collection_view, key_view;
  if (!collection || !key) return 0;
  if (collection->kind == HEY_JSON && (key->kind == HEY_STRING || key->kind == HEY_BYTES)) {
    const char *kdata = key->kind == HEY_STRING ? hey_string_value_data(key) : (const char *)hey_bytes_value_data(key);
    size_t klen = key->kind == HEY_STRING ? hey_string_value_length(key) : hey_bytes_value_length(key);
    if (klen == 0 || kdata[0] != HEY_MAP_INT_KEY_MARK) {
      hey_alloc_count(HEY_SHARD_JSON_HAS_KEY_FAST);
      return hey_json_find_value_range(collection->as.json_value, kdata ? kdata : "", klen) != NULL;
    }
  }
  collection_view = *collection;
  key_view = *key;
  collection = &collection_view;
  key = &key_view;
  if (collection->kind == HEY_JSON) {
    char *owned_key = NULL;
    const char *key_bytes = NULL;
    size_t key_length = 0;
    if (!hey_map_key_bytes(key, "has?", &owned_key, &key_bytes, &key_length)) return 0;
    int found = hey_json_find_value_range(collection->as.json_value, key_bytes, key_length) != NULL;
    free(owned_key);
    return found;
  }
  if (collection->kind == HEY_ARRAY) {
    if (key->kind != HEY_INT) {
      hey_runtime_error("has array index must be an integer");
      return 0;
    }
    return key->as.int_value >= 0 && collection->as.array_value &&
           (size_t)key->as.int_value < collection->as.array_value->count;
  }
  hey_runtime_error("has expects a JSON object or array");
  return 0;
}

static HeyValue hey_json_keys_borrowed(const HeyValue *value) {
  HeyJsonArray *array = hey_json_array_new();
  if (value && value->kind == HEY_JSON) {
    HEY_JSON_FOREACH_KV(entry_key, entry_value, value->as.json_value) hey_json_array_append_take(array, hey_map_key_value(entry_key, hey_json_key_length_at(value->as.json_value, entry_key__i)));
  } else if (value && value->kind == HEY_ARRAY) {
    for (size_t i = 0; value->as.array_value && i < value->as.array_value->count; i++) hey_json_array_append_take(array, hey_int((long)i));
  } else {
    hey_runtime_error("keys expects a JSON object or array");
  }
  return hey_json_array_value_take(array);
}

static HeyValue hey_json_values_borrowed(const HeyValue *value) {
  HeyJsonArray *array = hey_json_array_new();
  if (value && value->kind == HEY_JSON) {
    HEY_JSON_FOREACH_KV(entry_key, entry_value, value->as.json_value) hey_json_array_append_take(array, hey_value_clone(*entry_value));
  } else if (value && value->kind == HEY_ARRAY) {
    if (value->as.array_value) hey_json_array_extend_from(array, value->as.array_value);
  } else {
    hey_runtime_error("values expects a JSON object or array");
  }
  return hey_json_array_value_take(array);
}

static HeyValue hey_json_entries_borrowed(const HeyValue *value) {
  HeyJsonArray *array = hey_json_array_new();
  if (value && value->kind == HEY_JSON) {
    HEY_JSON_FOREACH_KV(entry_key, entry_value, value->as.json_value) {
      HeyJsonArray *entry = hey_json_array_new();
      hey_json_array_append_take(entry, hey_map_key_value(entry_key, hey_json_key_length_at(value->as.json_value, entry_key__i)));
      hey_json_array_append_take(entry, hey_value_clone(*entry_value));
      hey_json_array_append_take(array, hey_json_array_value_take(entry));
    }
  } else if (value && value->kind == HEY_ARRAY) {
    for (size_t i = 0; value->as.array_value && i < value->as.array_value->count; i++) {
      HeyJsonArray *entry = hey_json_array_new();
      hey_json_array_append_take(entry, hey_int((long)i));
      hey_json_array_append_take(entry, hey_json_array_clone_elem(value->as.array_value, i));
      hey_json_array_append_take(array, hey_json_array_value_take(entry));
    }
  } else {
    hey_runtime_error("entries expects a map/object or array");
  }
  return hey_json_array_value_take(array);
}

/* A PRESENT KEY WINS AT ITS OWN ACCESS SITE.
 *
 * `rec.count` on a record that HAS a `count` key must answer that key, not the receiver protocol's
 * field count. Before this function that rule existed for exactly ONE spelling -- `items`, granted
 * hey_json_dot_items above because one report was filed about it -- while the other thirteen native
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
static HeyValue hey_json_dot_property_fallback_counted(HeyValue value, const HeyValue *name) {
  void *owned_slots[] = {&value};
  HeyFrameCleanup owned_frame;
  hey_frame_cleanup_push(&owned_frame, owned_slots, "V", 1);
  HeyValue (*owner)(HeyValue) = NULL;
  if (hey_string_value_compare_cstr(name, "len") == 0 ||
      hey_string_value_compare_cstr(name, "length") == 0 ||
      hey_string_value_compare_cstr(name, "count") == 0 ||
      hey_string_value_compare_cstr(name, "size") == 0) {
    owner = hey_json_len;
  } else if (hey_string_value_compare_cstr(name, "keys") == 0) {
    owner = hey_json_keys;
  } else if (hey_string_value_compare_cstr(name, "values") == 0) {
    owner = hey_json_values;
  } else if (hey_string_value_compare_cstr(name, "entries") == 0 ||
             hey_string_value_compare_cstr(name, "items") == 0 ||
             hey_string_value_compare_cstr(name, "pairs") == 0) {
    owner = hey_json_entries;
  } else if (hey_string_value_compare_cstr(name, "to_json") == 0) {
    owner = hey_json_stringify;
  } else if (hey_string_value_compare_cstr(name, "json_canonical_text") == 0) {
    owner = hey_json_stringify_canonical;
  } else if (hey_string_value_compare_cstr(name, "type") == 0) {
    owner = hey_type;
  } else if (hey_string_value_compare_cstr(name, "to_i") == 0) {
    owner = hey_to_i_builtin;
  } else if (hey_string_value_compare_cstr(name, "to_f") == 0) {
    owner = hey_to_f_builtin;
  } else if (hey_string_value_compare_cstr(name, "to_s") == 0) {
    owner = hey_to_s_builtin;
  }
  if (!owner) {
    /* Absent non-accessor key on a JSON object answers nil; non-record receivers refuse loudly. */
    if (value.kind == HEY_JSON) {
      hey_value_release(value); value = hey_nil();
      hey_frame_cleanup_pop(&owned_frame); return hey_nil();
    }
    /* Name the access: a compiled binary dies here with no other clue, and "which property on what" is the
     * whole diagnosis (first request previously failed with only the bare message). */
    {
      char message[256];
      HeyValue kind_name = hey_type(hey_value_clone(value));
      snprintf(message, sizeof(message), "dot_property: .%.*s is not a receiver accessor on a %.*s value",
               (int)hey_string_length(name), hey_string_value_data(name), kind_name.kind == HEY_STRING ? (int)hey_string_length(&kind_name) : 1,
               kind_name.kind == HEY_STRING ? hey_string_value_data(&kind_name) : "?");
      hey_value_release(kind_name);
      hey_runtime_error(message);
    }
    hey_value_release(value); value = hey_nil();
    hey_frame_cleanup_pop(&owned_frame); return hey_nil();
  }
  HeyValue moved = value; value = hey_nil();
  hey_frame_cleanup_pop(&owned_frame);
  return owner(moved);
}
/* Keep the existing declared C-string ABI for compiled callers. This view
 * borrows the caller's terminated storage only for the counted dispatch. */
static HeyValue hey_json_dot_property_fallback(HeyValue value, const char *name) {
  const char *text = name ? name : "";
#ifdef HEY_VALUE_LAYOUT_COMPACT16
  HeyValue selector = hey_string(text);
  HeyValue out = hey_json_dot_property_fallback_counted(value, &selector);
  hey_value_release(selector);
  return out;
#else
  HeyValue selector = hey_nil();
  selector.kind = HEY_STRING;
  selector.as.str = hey_str_borrow_bytes(text, strlen(text));
  return hey_json_dot_property_fallback_counted(value, &selector);
#endif
}

/* I4-a2: the NULL branch must reproduce the old fallback spelling's counter bump and diagnostic; specs 250/365/645. */

/* hey_value_to_owned_cstr_borrowed retired (use hey_value_to_owned_cstr directly). */

/* Exactly hey_type's mapping; hey_type routes through it so the two cannot drift apart. */
HEY_RT_INTERNAL const char *hey_type_name_borrowed(const HeyValue *value) {
  switch (value ? value->kind : HEY_NIL) {
  case HEY_STRING: return "string";
  case HEY_BYTES: return "bytes";
  case HEY_IO_HANDLE: return "io_handle";
  case HEY_INT: return "integer";
  case HEY_BIGINT: return "integer";
  case HEY_SECRET: return "secret";
  case HEY_TENSOR: return "tensor";
  case HEY_NATIVE_HANDLE: return "native_handle";
  case HEY_FLOAT: return "float";
  case HEY_BOOL: return "boolean";
  case HEY_ACTOR: return "actor";
  case HEY_CALLABLE: return "callable";
  case HEY_ACTOR_DEFINITION: return "actor_definition";
  case HEY_JSON: return "object";
  case HEY_ARRAY: return "array";
  case HEY_STOP: return "stop";
  case HEY_NIL: default: return "nil";
  }
}




long hey_llvm_json_get_key_i64(HeyValue *object, const char *key) {
  if (!object) return 0;
  HeyValue value = hey_json_get_key_borrowed_sds(object, key);
  long out = 0;
  if (value.kind == HEY_INT) out = value.as.int_value;
  else if (value.kind == HEY_BOOL) out = value.as.bool_value ? 1 : 0;
  else if (value.kind == HEY_FLOAT) out = (long)value.as.float_value;
  else if (value.kind == HEY_STRING) {
    /* This legacy numeric projection intentionally accepts a prefix. The owned
     * terminated copy makes its existing strtol contract safe for inline12. */
    char *text = hey_value_to_owned_cstr(value);
    out = strtol(text, NULL, 10);
    free(text);
  }
  hey_value_release(value);
  return out;
}

long hey_llvm_parse_int_value_i64(HeyValue *value) {
  HeyValue parsed = hey_parse_int_builtin(value ? hey_value_clone(*value) : hey_string(""));
  long out = parsed.kind == HEY_INT ? parsed.as.int_value : 0;
  hey_value_release(parsed);
  return out;
}

long hey_llvm_parse_fixed_boxed_i64(HeyValue *text, HeyValue *scale) {
  HeyValue tv = text ? *text : hey_nil();
  HeyValue sv = scale ? *scale : hey_nil();
  if (tv.kind == HEY_STRING && sv.kind == HEY_INT) {
    HeyStr ts = hey_value_to_heystr_borrowed(&tv);
    return (long)hey_llvm_parse_fixed_str_i64(&ts, (int64_t)sv.as.int_value);
  }
  HeyValue parsed = hey_parse_fixed_builtin(text ? hey_value_clone(*text) : hey_nil(),
                                          scale ? hey_value_clone(*scale) : hey_nil());
  long out = parsed.kind == HEY_INT ? parsed.as.int_value : 0;
  hey_value_release(parsed);
  return out;
}

__attribute__((noinline)) static long hey_llvm_parse_fixed_str_boxed_i64_slow(const HeyStr *text, HeyValue *scale) {
  HeyValue tv = text ? hey_string_from_str_owned(hey_str_to_owned(text)) : hey_string("");
  HeyValue parsed = hey_parse_fixed_builtin(tv,
                                            scale ? hey_value_clone(*scale) : hey_nil());
  long out = parsed.kind == HEY_INT ? parsed.as.int_value : 0;
  hey_value_release(parsed);
  return out;
}

HEY_ALWAYS_INLINE long hey_llvm_parse_fixed_str_boxed_i64(const HeyStr *text, HeyValue *scale) {
  if (__builtin_expect(text != NULL && scale != NULL && scale->kind == HEY_INT, 1)) {
    return (long)hey_llvm_parse_fixed_str_i64(text, (int64_t)scale->as.int_value);
  }
  return hey_llvm_parse_fixed_str_boxed_i64_slow(text, scale);
}

long hey_llvm_parse_fixed_value_i64(HeyValue *value, long scale) {
  if (value) {
    HeyValue tv = *value;
    if (tv.kind == HEY_STRING) {
      HeyStr ts = hey_value_to_heystr_borrowed(&tv);
      return (long)hey_llvm_parse_fixed_str_i64(&ts, (int64_t)scale);
    }
  }
  HeyValue parsed = hey_parse_fixed_builtin(value ? hey_value_clone(*value) : hey_string(""), hey_int(scale));
  long out = parsed.kind == HEY_INT ? parsed.as.int_value : 0;
  hey_value_release(parsed);
  return out;
}

HeyValue *hey_llvm_float_value(double value) {
  return hey_llvm_box_value(hey_float(value));
}

/* Ordinary resolved calls BORROW their operand. Keep that contract separate
 * from the legacy consuming adapter below until its native-C callers retire. */
HeyValue *hey_llvm_to_f_borrowed_value(HeyValue *value) {
  HeyValue viewed = value ? *value : hey_nil();
  return hey_llvm_box_value(hey_to_f_builtin(hey_value_clone(viewed)));
}

double hey_llvm_to_f_f64(HeyValue *value) {
  HeyValue viewed = value ? *value : hey_nil();
  HeyValue conv = hey_to_f_builtin(hey_value_clone(viewed));
  return conv.as.float_value;
}

double hey_llvm_str_to_f_f64(const HeyStr *text) {
  if (!text) return 0.0;
  HeyValue conv = hey_to_f_builtin(hey_string_from_str_owned(hey_str_to_owned(text)));
  return conv.as.float_value;
}

/* Object-literal seed: the literal's entry count is known at emission, so the accumulator is CONSTRUCTED at that capacity instead of being parsed out of a text "{}". */
/* Structured array literal seed (MIR4213). MIR declares the exact element count, so the backing store is
 * allocated once and every following MIR4235 push appends in place without growth. */
HeyValue *hey_llvm_json_array_literal_seed_value(long capacity) {
  if (hey_region_current_ptr() && capacity > 0 && (size_t)capacity <= 64) {
    /* Inside a region a known-size literal keeps its values inline, in the same carved block; repr starts EMPTY
     * and promotes on the first push (I64, F64, or BOXED) with zero heap allocation. */
    HeyJsonArray *inline_array = (HeyJsonArray *)hey_region_carve_object(sizeof(HeyJsonArray) + (size_t)capacity * sizeof(HeyValue));
    inline_array->refs = 1;
    inline_array->count = 0;
    inline_array->capacity = (size_t)capacity | HEY_JSON_ARRAY_REGION_FLAG | HEY_JSON_ARRAY_INLINE_FLAG;
    inline_array->storage.raw_data = (void *)(inline_array + 1);
    return hey_llvm_box_value(hey_json_array_value_take(inline_array));
  }
  if (capacity > 0 && (size_t)capacity <= (HEY_SMALL_MAX_BYTES - sizeof(HeyJsonArray)) / sizeof(HeyValue)) {
    size_t bytes = sizeof(HeyJsonArray) + (size_t)capacity * sizeof(HeyValue);
    HeyJsonArray *inline_array = (HeyJsonArray *)hey_small_take(bytes);
    hey_alloc_note_xmalloc(bytes);
    inline_array->refs = 1;
    inline_array->count = 0;
    inline_array->capacity = (size_t)capacity | HEY_JSON_ARRAY_INLINE_FLAG;
    inline_array->storage.raw_data = (void *)(inline_array + 1);
    return hey_llvm_box_value(hey_json_array_value_take(inline_array));
  }
  HeyJsonArray *array = hey_json_array_new();
  if (capacity > 0) array->capacity = (size_t)capacity | (array->capacity & HEY_JSON_ARRAY_REGION_FLAG);
  return hey_llvm_box_value(hey_json_array_value_take(array));
}

HeyValue *hey_llvm_small_array_seed_init(void *raw, long capacity) {
  hey_rt_containers_ensure_ops();
  HeyJsonArray *array = (HeyJsonArray *)raw;
  size_t bytes = sizeof(HeyJsonArray) + (capacity > 0 ? (size_t)capacity * sizeof(HeyValue) : 0u);
  hey_alloc_note_xmalloc(bytes);
  array->refs = 1;
  array->count = 0;
  if (capacity > 0) {
    array->capacity = (size_t)capacity | HEY_JSON_ARRAY_INLINE_FLAG;
    array->storage.raw_data = (void *)(array + 1);
  } else {
    array->capacity = 0;
    array->storage.raw_data = NULL;
  }
  return hey_llvm_box_value(hey_json_array_value_take(array));
}

/* Structured spread (MIR4215). MIR moves the literal's accumulator in and borrows the source: the
 * source's entries are appended to the accumulator in place, each one a clone (a reference-count bump
 * under copy-on-write), so neither the accumulator nor the source container is copied. The result is the
 * same box. Kinds follow hey_json_merge exactly: Array into Array appends in order; Object into Object
 * overwrites an existing key where it already sits and appends new keys in source order; anything else
 * is merge's runtime error and leaves nil. */
static inline HeyValue *hey_box_cow_unshare(HeyValue *object) {
  if (!object || hey_box_is_sole(object)) return object;
  HeyValue cloned = hey_value_clone(*object);
  cloned.box_refs = 0;
  hey_llvm_release_value_ptr(object);
  return hey_llvm_box_value(cloned);
}

HeyValue *hey_llvm_json_spread_value_owned_take(HeyValue *collection, HeyValue *source) {
  if (!collection) return hey_llvm_box_value(hey_nil());
  collection = hey_box_cow_unshare(collection);
  hey_box_assert_sole(collection, __func__);
  HeyValue accumulator = hey_nil();
  HeyValue input = hey_nil();
  void *owned_slots[] = {&accumulator, &input};
  HeyFrameCleanup owned_frame;
  hey_frame_cleanup_push(&owned_frame, owned_slots, "VV", 2);
  /* Retain a shallow source snapshot before taking the prefix. It may be the
   * same box, or a borrowed field within the backing that COW will release. */
  HEY_VALUE_SEMANTICS_VIOLATION_SITE(source);  /* falsification-site merge -- borrowed spread/merge source clone */
  if (source) input = hey_value_clone(*source);
  accumulator = *collection;
  hey_box_store(collection, hey_nil());
  if (accumulator.kind == HEY_ARRAY && input.kind == HEY_ARRAY) {
    if (!accumulator.as.array_value) accumulator.as.array_value = hey_json_array_new();
    accumulator = hey_rc_cow_unshare_array(accumulator);
    if (__builtin_expect(hey_opt_profile_enabled, 0) &&
        input.as.array_value && input.as.array_value->count > 0) {
      size_t esz = hey_json_array_elem_size(hey_json_array_repr(input.as.array_value));
      hey_opt_note_cow_copy(input.as.array_value->count * esz,
                            (uintptr_t)__builtin_return_address(0));
    }
    hey_json_array_extend_from(accumulator.as.array_value, input.as.array_value);
  } else if (accumulator.kind == HEY_JSON && input.kind == HEY_JSON) {
    if (!accumulator.as.json_value) accumulator.as.json_value = hey_json_object_new();
    accumulator = hey_rc_cow_unshare_object(accumulator);
    HeyJsonObject *dst = accumulator.as.json_value;
    HeyJsonObject *src = input.as.json_value;
    if (__builtin_expect(hey_opt_profile_enabled, 0) && src && src->count > 0) {
      hey_opt_note_cow_copy((size_t)src->count * sizeof(HeyJsonPair),
                            (uintptr_t)__builtin_return_address(0));
    }
    if (dst->count == 0 && src && src->count > 0 && !hey_json_object_is_shaped(dst) && !hey_json_object_is_flat(dst)) {
      size_t want_cap = dst->capacity > src->count ? (size_t)dst->capacity : (size_t)src->count;
      hey_json_object_reserve_exact(dst, want_cap);
      int shaped_or_flat_src = hey_json_object_is_shaped(src) || hey_json_object_is_flat(src);
      int borrow_keys = shaped_or_flat_src || src->keys_borrowed;
      for (uint32_t i = 0; i < src->count; i++) {
        const char *k = hey_json_key_at(src, i);
        if (!borrow_keys) hey_sds_retain(k);
        dst->entries[i].key = (char *)k;
        HeyValue tmp_v;
        dst->entries[i].value = hey_value_clone(*hey_json_value_at_into(src, i, &tmp_v));
      }
      dst->keys_borrowed = (unsigned char)borrow_keys;
      dst->count = src->count;
      dst->shape_id = src->shape_id;
      if (!shaped_or_flat_src && src->index) hey_json_index_copy_into(dst, src->index);
    } else {
      HEY_JSON_FOREACH_KV(entry_key, entry_value, src)
        hey_json_object_copy_entry(dst, src, entry_key__i);
    }
  } else {
    hey_runtime_error("merge expects two JSON objects or two JSON arrays");
    hey_value_release(accumulator);
    accumulator = hey_nil();
  }
  hey_box_store(collection, accumulator);
  accumulator = hey_nil();
  hey_value_release(input);
  input = hey_nil();
  hey_frame_cleanup_pop(&owned_frame);
  return collection;
}

HeyValue *hey_llvm_json_object_literal_seed_value(long capacity) {
  if (hey_region_current_ptr() && capacity > 0 && (size_t)capacity < HEY_JSON_INDEX_THRESHOLD) {
    HeyJsonObject *inline_object = (HeyJsonObject *)hey_region_carve_object(sizeof(HeyJsonObject) + (size_t)capacity * sizeof(HeyJsonPair));
    inline_object->refs = 1;
    inline_object->count = 0;
    inline_object->capacity = (uint32_t)capacity;
    inline_object->shape_id = hey_empty_object_shape_id();
    inline_object->entries = (HeyJsonPair *)(void *)(inline_object + 1);
    inline_object->index = NULL;
    inline_object->keys_borrowed = 0;
    inline_object->in_region = 1;
    return hey_llvm_box_value(hey_json_value_take(inline_object));
  }
  if (capacity > 0 && (size_t)capacity < HEY_JSON_INDEX_THRESHOLD &&
      (size_t)capacity <= (HEY_SMALL_MAX_BYTES - sizeof(HeyJsonObject)) / sizeof(HeyJsonPair)) {
    size_t bytes = sizeof(HeyJsonObject) + (size_t)capacity * sizeof(HeyJsonPair);
    HeyJsonObject *inline_object = (HeyJsonObject *)hey_small_take(bytes);
    hey_alloc_note_xmalloc(bytes);
    inline_object->refs = 1;
    inline_object->count = 0;
    inline_object->capacity = (uint32_t)capacity;
    inline_object->shape_id = hey_empty_object_shape_id();
    inline_object->entries = (HeyJsonPair *)(void *)(inline_object + 1);
    inline_object->index = NULL;
    inline_object->keys_borrowed = 0;
    inline_object->in_region = 0;
    return hey_llvm_box_value(hey_json_value_take(inline_object));
  }
  HeyJsonObject *object = hey_json_object_new();
  if (capacity > 0) hey_json_object_reserve_exact(object, (size_t)capacity);
  return hey_llvm_box_value(hey_json_value_take(object));
}

HeyValue *hey_llvm_small_object_seed_init(void *raw, long capacity) {
  hey_rt_containers_ensure_ops();
  HeyJsonObject *object = (HeyJsonObject *)raw;
  size_t bytes = sizeof(HeyJsonObject) + (capacity > 0 ? (size_t)capacity * sizeof(HeyJsonPair) : 0u);
  hey_alloc_note_xmalloc(bytes);
  object->refs = 1;
  object->count = 0;
  object->capacity = (uint32_t)(capacity > 0 ? capacity : 0);
  object->shape_id = hey_empty_object_shape_id();
  object->entries = capacity > 0 ? (HeyJsonPair *)(void *)(object + 1) : NULL;
  object->index = NULL;
  object->keys_borrowed = 0;
  object->in_region = 0;
  return hey_llvm_box_value(hey_json_value_take(object));
}

/* READ PATH: every shim through hey_llvm_json_entries_value routes to a BORROWED sibling -- scan in place, clone only what is returned. */
HeyValue *hey_llvm_json_get_key_value(HeyValue *object, const char *key) {
  if (!object) return hey_llvm_box_value(hey_nil());
  return hey_llvm_box_value(hey_json_get_key_borrowed_sds(object, key));
}

HeyValue *hey_llvm_json_get_value(HeyValue *collection, HeyValue *key) {
  if (!collection || !key) return hey_llvm_box_value(hey_nil());
  return hey_llvm_box_value(hey_json_get_borrowed(collection, key));
}

HeyValue *hey_llvm_json_get_index_value(HeyValue *collection, long index) {
  long range_start = 0, range_stop = 0;
  if (collection && hey_range_bounds(collection, &range_start, &range_stop)) {
    long length = range_stop > range_start ? range_stop - range_start : 0;
    return hey_llvm_box_value(index >= 0 && index < length ? hey_int(range_start + index) : hey_nil());
  }
  if (collection && collection->kind == HEY_BYTES) {
    if (!hey_index_position_in_range(collection, index)) return hey_llvm_box_value(hey_nil());
    return hey_llvm_box_value(hey_int((long)hey_bytes_value_data(collection)[index]));
  }
  if (collection && collection->kind == HEY_ARRAY) {
    if (!hey_index_position_in_range(collection, index)) return hey_llvm_box_value(hey_nil());
    /* Borrow the collection and clone only the selected element; deep-cloning the whole array per indexed read makes ordinary loops O(n^2). */
    return hey_llvm_box_value(hey_json_array_clone_elem(collection->as.array_value, (size_t)index));
  }
  return hey_llvm_box_value(hey_nil());
}

/* The cold path of MIR's checked arithmetic (__fail_arithmetic): an Int / or % by zero, or a Float result that is
 * not finite, fails the unit with kind arithmetic and the message the plan carries (never the native kind). */
HEY_RT_INTERNAL void hey_rt_fail_arithmetic(const char *message) {
  hey_runtime_fail(HEY_FAILURE_ARITHMETIC, message ? message : "arithmetic failure");
}

/* The cold paths of MIR's checked f64 operations (__fail_float_not_finite, __fail_float_zero_divisor): the same
 * failures, with the same messages, as the boxed Float operations (hey_float and the Float divide). */
void hey_llvm_fail_float_not_finite(void) {
  hey_runtime_fail(HEY_FAILURE_ARITHMETIC, "a Float operation produced infinity or NaN; Hey Floats are always finite");
}

void hey_llvm_fail_float_zero_divisor(void) {
  hey_runtime_fail(HEY_FAILURE_ARITHMETIC, "/ by zero");
}

/* MIR's subscript read (`xs[i]`, failure_kind index): the json_get reads above, except that a List or Bytes read
 * outside the value fails the unit with kind index instead of answering nil. get(xs, i) stays json_get's. The
 * collection and key are borrowed; the result is owned, or, for the borrowed twin, lent as
 * hey_llvm_json_get_index_borrowed_value lends it. */
HeyValue *hey_llvm_index_read_value(HeyValue *collection, HeyValue *key) {
  if (!collection || !key) return hey_llvm_box_value(hey_nil());
  if (collection->kind == HEY_JSON && key->kind == HEY_STRING) {
    const char *kdata = hey_string_value_data(key);
    size_t klen = hey_string_value_length(key);
    if (klen == 0 || kdata[0] != HEY_MAP_INT_KEY_MARK) {
      hey_alloc_count(HEY_SHARD_JSON_GETS);
      HeyValue *found = hey_json_find_value_range(collection->as.json_value, kdata ? kdata : "", klen);
      if (__builtin_expect(!hey_alloc_stats_enabled && found != NULL && found->kind == HEY_INT, 1)) return hey_llvm_box_int(found->as.int_value);
      return hey_llvm_box_value(found ? hey_value_clone(*found) : hey_nil());
    }
  }
  HeyValue receiver = *collection;
  HeyValue position = *key;
  if (!hey_index_value_in_range(&receiver, &position)) return hey_llvm_box_value(hey_nil());
  return hey_llvm_box_value(hey_json_get_borrowed(&receiver, &position));
}

/* __index_read_int: the subscript read xs[i] whose position MIR already holds as an i64. It is exactly
 * hey_llvm_index_read_value with that Int as the key, so every receiver kind (List, Bytes, range, Map, String,
 * compiler-node borrow) answers and fails as the boxed read does; only the key box is gone. */
HeyValue *hey_llvm_index_read_int_value(HeyValue *collection, long index) {
  if (collection && collection->kind == HEY_ARRAY && collection->as.array_value &&
      index >= 0 && (size_t)index < collection->as.array_value->count) {
    hey_alloc_count(HEY_SHARD_JSON_GETS);
    return hey_llvm_box_value(hey_json_array_clone_elem(collection->as.array_value, (size_t)index));
  }
  HeyValue key = hey_int(index);
  return hey_llvm_index_read_value(collection, &key);
}

/* __container_length: the length of a receiver HIR proved a List, as an i64 inside the declared container interval
 * [0, 2^32] (stdlib/HeyMirIntrinsics.hey). MIR proves loop counters from that interval, so the
 * interval is a promise of this function: a longer List fails here rather than answer outside it. */
long hey_llvm_container_length_i64(HeyValue *collection) {
  if (__builtin_expect(collection != NULL, 1)) {
    if (collection->kind == HEY_ARRAY && collection->as.array_value != NULL) {
      size_t n = collection->as.array_value->count;
      if (__builtin_expect((uint64_t)n <= (uint64_t)LONG_MAX && (uint64_t)n <= UINT64_C(4294967296), 1)) {
        return (long)n;
      }
    } else if (collection->kind == HEY_BYTES) {
      size_t n = hey_bytes_value_length(collection);
      if (__builtin_expect((uint64_t)n <= (uint64_t)LONG_MAX && (uint64_t)n <= UINT64_C(4294967296), 1)) {
        return (long)n;
      }
    }
  }
  long count = hey_llvm_json_len_i64(collection);
  if (count < 0 || (uint64_t)count > UINT64_C(4294967296)) {
    hey_runtime_fail(HEY_FAILURE_NATIVE, "a List longer than 2^32 elements has no length inside the container interval");
  }
  return count;
}

HeyValue *hey_llvm_index_read_index_value(HeyValue *collection, long index) {
  if (!hey_index_position_in_range(collection, index)) return hey_llvm_box_value(hey_nil());
  return hey_llvm_json_get_index_value(collection, index);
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
static const HeyValue hey_borrowed_index_nil = {.kind = HEY_NIL, .box_refs = HEY_IMMORTAL_REFS32};
static const HeyValue hey_borrowed_index_false = {.kind = HEY_BOOL, .box_refs = HEY_IMMORTAL_REFS32, .as = {.bool_value = 0}};
static const HeyValue hey_borrowed_index_true = {.kind = HEY_BOOL, .box_refs = HEY_IMMORTAL_REFS32, .as = {.bool_value = 1}};
static _Thread_local HeyValue hey_borrowed_scalar_slots[8];
static _Thread_local unsigned hey_borrowed_scalar_cursor = 0u;

static inline HeyValue *hey_borrowed_scalar_ptr(HeyValue v) {
  unsigned slot = hey_borrowed_scalar_cursor & 7u;
  hey_borrowed_scalar_cursor = (slot + 1u) & 7u;
  v.box_refs = HEY_IMMORTAL_REFS32;
  hey_borrowed_scalar_slots[slot] = v;
  return &hey_borrowed_scalar_slots[slot];
}

#define HEY_BORROWED_SMALL_INT_MIN (-1024)
#define HEY_BORROWED_SMALL_INT_MAX 7167
#define HEY_BORROWED_SMALL_INT_COUNT (HEY_BORROWED_SMALL_INT_MAX - HEY_BORROWED_SMALL_INT_MIN + 1)
static HeyValue hey_borrowed_small_int_table[HEY_BORROWED_SMALL_INT_COUNT];
static _Atomic int hey_borrowed_small_ints_state = 0;

static inline HeyValue *hey_borrowed_small_int_ptr(int64_t v) {
#if LONG_MAX < INT64_MAX
  if (v < (int64_t)LONG_MIN || v > (int64_t)LONG_MAX) return NULL;
#endif
  if (v < HEY_BORROWED_SMALL_INT_MIN || v > HEY_BORROWED_SMALL_INT_MAX) return NULL;
  if (atomic_load_explicit(&hey_borrowed_small_ints_state, memory_order_acquire) != 2) {
    int expected = 0;
    if (atomic_compare_exchange_strong_explicit(&hey_borrowed_small_ints_state, &expected, 1,
                                                memory_order_acq_rel, memory_order_acquire)) {
      for (int i = 0; i < HEY_BORROWED_SMALL_INT_COUNT; i++) {
        hey_borrowed_small_int_table[i] = hey_int((long)(HEY_BORROWED_SMALL_INT_MIN + i));
        hey_borrowed_small_int_table[i].box_refs = HEY_IMMORTAL_REFS32;
      }
      atomic_store_explicit(&hey_borrowed_small_ints_state, 2, memory_order_release);
    } else {
      while (atomic_load_explicit(&hey_borrowed_small_ints_state, memory_order_acquire) != 2) {
      }
    }
  }
  return &hey_borrowed_small_int_table[v - HEY_BORROWED_SMALL_INT_MIN];
}

static inline HeyValue *hey_borrowed_scalar_into(HeyValue v, HeyValue *tmp) {
  if (tmp != NULL) {
    v.box_refs = HEY_IMMORTAL_REFS32;
    *tmp = v;
    return tmp;
  }
  return hey_borrowed_scalar_ptr(v);
}

HeyValue *hey_llvm_json_get_index_borrowed_into(HeyValue *collection, long index, HeyValue *tmp) {
  long range_start = 0, range_stop = 0;
  if (collection && hey_range_bounds(collection, &range_start, &range_stop)) {
    long length = range_stop > range_start ? range_stop - range_start : 0;
    long norm = index < 0 ? length + index : index;
    if (norm < 0 || norm >= length) return (HeyValue *)&hey_borrowed_index_nil;
    HeyValue *small_rng = hey_borrowed_small_int_ptr((int64_t)(range_start + norm));
    if (small_rng) return small_rng;
    return hey_borrowed_scalar_into(hey_int(range_start + norm), tmp);
  }
  if (collection && (collection->kind == HEY_ARRAY || collection->kind == HEY_BYTES)) {
    if (!hey_index_position_in_range(collection, index)) return (HeyValue *)&hey_borrowed_index_nil;
  }
  if (!collection || collection->kind != HEY_ARRAY || !collection->as.array_value || index < 0 || (size_t)index >= collection->as.array_value->count) {
    return (HeyValue *)&hey_borrowed_index_nil;
  }
  HeyJsonArray *array = collection->as.array_value;
  HeyArrayRepr repr = hey_json_array_repr(array);
  if (repr == HEY_ARRAY_REPR_I64) {
    int64_t iv = array->storage.i64_items[index];
    HeyValue *small_ptr = hey_borrowed_small_int_ptr(iv);
    if (small_ptr) return small_ptr;
    return hey_borrowed_scalar_into(hey_i64_to_value(iv), tmp);
  }
  if (repr == HEY_ARRAY_REPR_F64) {
    return hey_borrowed_scalar_into(hey_f64_to_value_unchecked(array->storage.f64_items[index]), tmp);
  }
  if (repr == HEY_ARRAY_REPR_BOOL) {
    return (HeyValue *)(array->storage.bool_items[index] ? &hey_borrowed_index_true : &hey_borrowed_index_false);
  }
  if (repr != HEY_ARRAY_REPR_BOXED) {
    hey_json_array_ensure_boxed(array);
  }
  return &array->storage.items[index];
}

HeyValue *hey_llvm_json_get_index_borrowed_value(HeyValue *collection, long index) {
  return hey_llvm_json_get_index_borrowed_into(collection, index, NULL);
}

HeyValue *hey_llvm_index_read_index_borrowed_into(HeyValue *collection, long index, HeyValue *tmp) {
  if (!hey_index_position_in_range(collection, index)) return (HeyValue *)&hey_borrowed_index_nil;
  return hey_llvm_json_get_index_borrowed_into(collection, index, tmp);
}

HeyValue *hey_llvm_index_read_index_borrowed_value(HeyValue *collection, long index) {
  return hey_llvm_index_read_index_borrowed_into(collection, index, NULL);
}

/* MIR's string-concat-i64 plan: prefix + the decimal digits of value + suffix, returned as a fresh owned box --
 * the same text the generic add produces for a String and an integer. The text is written straight into the
 * string's own storage, so the String is one allocation (plus the box the plan returns). */

long hey_llvm_json_len_i64(HeyValue *collection) {
  if (!collection) return 0;
  const HeyValue *rs_val = NULL, *re_val = NULL;
  if (hey_range_values(collection, &rs_val, &re_val)) {
    HeyValue rlen = hey_range_length_borrowed(collection, rs_val, re_val);
    if (rlen.kind == HEY_INT) return rlen.as.int_value;
    hey_value_release(rlen);
    hey_runtime_error("range exceeds machine-counter ABI");
    return 0;
  }
  if (collection->kind == HEY_ARRAY && collection->as.array_value) return (long)collection->as.array_value->count;
  if (collection->kind == HEY_JSON && collection->as.json_value) {
    return (long)hey_json_object_count(collection->as.json_value);
  }
  if (collection->kind == HEY_STRING) return (long)hey_string_value_length(collection);
  if (collection->kind == HEY_BYTES) return (long)hey_bytes_value_length(collection);
  if (collection->kind == HEY_ARRAY || collection->kind == HEY_JSON || collection->kind == HEY_STRING) return 0;
  /* Any other kind (nil, a number, a Bool) raises exactly as the interpreter's len does; answering 0 let
   * an Int-typed len(nil) succeed compiled while the same program fails interpreted. */
  hey_runtime_error("len expects a JSON object, JSON array, string, or bytes");
  return 0;
}

long hey_llvm_json_has_value_i64(HeyValue *collection, HeyValue *key) {
  if (!collection || !key) return 0;
  return hey_json_has_borrowed(collection, key) ? 1 : 0;
}

HeyValue *hey_llvm_json_keys_value(HeyValue *collection) {
  if (!collection) return hey_llvm_box_value(hey_json_empty_array());
  return hey_llvm_box_value(hey_json_keys_borrowed(collection));
}

HeyValue *hey_llvm_json_values_value(HeyValue *collection) {
  if (!collection) return hey_llvm_box_value(hey_json_empty_array());
  return hey_llvm_box_value(hey_json_values_borrowed(collection));
}

HeyValue *hey_llvm_json_entries_value(HeyValue *collection) {
  if (!collection) return hey_llvm_box_value(hey_json_empty_array());
  return hey_llvm_box_value(hey_json_entries_borrowed(collection));
}

int64_t hey_llvm_json_next_slot_i64(HeyValue *collection, int64_t from_slot) {
  if (!collection || collection->kind != HEY_JSON || !collection->as.json_value || from_slot < 0) return -1;
  HeyJsonObject *obj = collection->as.json_value;
  uint32_t end = (uint32_t)hey_json_object_count(obj);
  if ((uint64_t)from_slot >= (uint64_t)end) return -1;
  uint32_t live = hey_json_live_index_from(obj, (uint32_t)from_slot, end);
  return (live < end) ? (int64_t)live : -1;
}

HeyStr hey_llvm_json_slot_key_str(HeyValue *collection, int64_t slot) {
  if (!collection || collection->kind != HEY_JSON || !collection->as.json_value || slot < 0) {
    hey_runtime_error("object slot key expects a JSON object and valid slot");
    return hey_str_empty();
  }
  HeyJsonObject *obj = collection->as.json_value;
  uint32_t end = (uint32_t)hey_json_object_count(obj);
  if ((uint64_t)slot >= (uint64_t)end) {
    hey_runtime_error("object slot key index out of range");
    return hey_str_empty();
  }
  const char *key = hey_json_key_at(obj, (uint32_t)slot);
  if (!key) {
    hey_runtime_error("object slot key refers to an empty slot");
    return hey_str_empty();
  }
  size_t klen = hey_json_key_length_at(obj, (uint32_t)slot);
  if (klen <= HEY_STR_INLINE_MAX) {
    return hey_str_from_bytes(key, klen);
  }
  if (!obj->keys_borrowed && !hey_json_object_is_shaped(obj) && !hey_json_object_is_flat(obj)) {
    hey_sds_retain((char *)(uintptr_t)key);
    return hey_str_adopt_sds((char *)(uintptr_t)key);
  }
  return hey_str_from_bytes(key, klen);
}

static inline HeyValue *hey_json_checked_slot_into(HeyValue *collection, int64_t slot, HeyValue *tmp, const char *what) {
  if (!collection || collection->kind != HEY_JSON || !collection->as.json_value || slot < 0) {
    hey_runtime_error(what);
    return NULL;
  }
  HeyJsonObject *obj = collection->as.json_value;
  uint32_t end = (uint32_t)hey_json_object_count(obj);
  if ((uint64_t)slot >= (uint64_t)end || !hey_json_key_at(obj, (uint32_t)slot)) {
    hey_runtime_error(what);
    return NULL;
  }
  return hey_json_value_at_into(obj, (uint32_t)slot, tmp);
}

int64_t hey_llvm_json_slot_tag_i64(HeyValue *collection, int64_t slot) {
  HeyValue tmp;
  HeyValue *vp = hey_json_checked_slot_into(collection, slot, &tmp, "object slot tag expects a valid JSON object slot");
  if (!vp || vp->kind == HEY_NIL) return 0;
  switch (vp->kind) {
    case HEY_BOOL: return vp->as.bool_value ? 2 : 1;
    case HEY_INT: return 3;
    case HEY_STRING: return 4;
    case HEY_ARRAY: return (!vp->as.array_value || vp->as.array_value->count == 0u) ? 5 : 6;
    case HEY_JSON: {
      HeyJsonObject *sub = vp->as.json_value;
      if (!sub) return 7;
      uint32_t end = (uint32_t)hey_json_object_count(sub);
      return (end == 0u || hey_json_live_index_from(sub, 0u, end) >= end) ? 7 : 8;
    }
    default: return 9;
  }
}

int64_t hey_llvm_json_slot_int_i64(HeyValue *collection, int64_t slot) {
  HeyValue tmp;
  HeyValue *vp = hey_json_checked_slot_into(collection, slot, &tmp, "object slot int expects a valid JSON object slot");
  return (vp && vp->kind == HEY_INT) ? (int64_t)vp->as.int_value : 0;
}

HeyStr hey_llvm_json_slot_str(HeyValue *collection, int64_t slot) {
  HeyValue tmp;
  HeyValue *vp = hey_json_checked_slot_into(collection, slot, &tmp, "object slot str expects a valid JSON object slot");
  if (!vp || vp->kind != HEY_STRING) return hey_str_empty();
  return hey_value_to_heystr_owned(vp);
}

HeyValue *hey_llvm_json_slot_value_value(HeyValue *collection, int64_t slot) {
  if (!collection || collection->kind != HEY_JSON || !collection->as.json_value || slot < 0) {
    hey_runtime_error("object slot value expects a JSON object and valid slot");
    return hey_llvm_box_value(hey_nil());
  }
  HeyJsonObject *obj = collection->as.json_value;
  uint32_t end = (uint32_t)hey_json_object_count(obj);
  if ((uint64_t)slot >= (uint64_t)end) {
    hey_runtime_error("object slot value index out of range");
    return hey_llvm_box_value(hey_nil());
  }
  if (!hey_json_key_at(obj, (uint32_t)slot)) {
    hey_runtime_error("object slot value refers to an empty slot");
    return hey_llvm_box_value(hey_nil());
  }
  HeyValue tmp;
  HeyValue *vp = hey_json_value_at_into(obj, (uint32_t)slot, &tmp);
  return hey_llvm_box_value(vp ? hey_value_clone(*vp) : hey_nil());
}

/* The compiled lane's window on hey_json_dot_property -- SAME own-key rule and SAME fallback table, so
 * the interpreter and the native executable cannot answer a bare dot differently. The accessor name is
 * a literal at every call site the sugar builds, so it arrives as a C string exactly like the key of
 * hey_llvm_json_get_key_value. The own-key hit is answered from the borrowed receiver; only the
 * fallback pays for a clone, exactly as the put shims do. */
/* Tail-transfer read for a PLAIN record property. MIR permits this only when
 * the selector is absent from the generated receiver-protocol authority, so a
 * missing key semantically answers nil and no computed accessor result exists.
 * Returning the pair's storage avoids a clone/heap box and is safe while the
 * caller-owned record receiver remains alive across the tail transfer. */
HeyValue *hey_llvm_json_plain_property_borrowed_value(HeyValue *collection, const char *name) {
  static _Thread_local HeyValue nil_sentinel;
  if (!collection || !name) {
    nil_sentinel = hey_nil();
    return &nil_sentinel;
  }
  if (collection->kind == HEY_JSON) {
    HeyValue *own = hey_json_find_value(collection->as.json_value, name);
    if (own) return own;
    nil_sentinel = hey_nil();
    return &nil_sentinel;
  }
  {
    char message[256];
    HeyValue kind_name = hey_type(hey_value_clone(*collection));
    snprintf(message, sizeof(message), "dot_property: .%s is not a receiver accessor on a %.*s value",
             name, kind_name.kind == HEY_STRING ? (int)hey_string_value_length(&kind_name) : 1,
             kind_name.kind == HEY_STRING ? hey_string_value_data(&kind_name) : "?");
    hey_value_release(kind_name);
    hey_runtime_error(message);
  }
  nil_sentinel = hey_nil();
  return &nil_sentinel;
}

HeyValue *hey_llvm_json_dot_property_value(HeyValue *collection, const char *name) {
  if (!collection || !name) return hey_llvm_box_value(hey_nil());
  if (collection->kind == HEY_JSON) {
    HeyValue *own = hey_json_find_value(collection->as.json_value, name);
    if (own) return hey_llvm_box_value(hey_value_clone(*own));
  }
  return hey_llvm_box_value(hey_json_dot_property_fallback(hey_value_clone(*collection), name));
}

/* The entry a put may overwrite in place: the record is uniquely owned (the copy-on-write rule every write
 * already follows) and already holds this exact key pointer. Anything else -- an exact node, a shared
 * record, an assert or counting run, a compiler-node borrow -- takes the ordinary path, which does the same
 * overwrite with its checks. */
static inline HeyValue *hey_json_owned_overwrite_slot(HeyValue *object, const char *key) {
  if (!hey_box_is_sole(object) || object->kind != HEY_JSON || !key) return NULL;
  HeyJsonObject *record = object->as.json_value;
  if (!record || hey_json_object_is_flat(record)) return NULL;
  if (hey_json_object_is_shaped(record)) {
    /* A shaped record is never an exact node; the remaining conditions are the same as below. */
    const char *const *keys = hey_json_shaped_keys(record);
    uint32_t i = 0;
    while (i < record->count && keys[i] != key) i++;
    if (i == record->count || hey_rc_assert_enabled || hey_alloc_stats_enabled) return NULL;
    if (!hey_rc_object_is_unique(record)) return NULL;
    return &hey_json_shaped_values(record)[i];
  }
  /* Find the key pointer first: a miss is the common case for an ordinary record and costs one short scan;
   * every condition below is checked only on a hit. */
  HeyValue *slot = NULL;
  for (uint32_t i = 0; i < record->count; i++) {
    if (record->entries[i].key == key) { slot = &record->entries[i].value; break; }
  }
  if (!slot) {
    if (hey_rc_assert_enabled || hey_alloc_stats_enabled) return NULL;
    if (record->index || record->count >= record->capacity || record->count + 1u >= HEY_JSON_INDEX_THRESHOLD) return NULL;
    if (record->count > 0 && !record->keys_borrowed) return NULL;
    if (!hey_rc_object_is_unique(record)) return NULL;
    for (uint32_t i = 0; i < record->count; i++) {
      if (record->entries[i].key && strcmp(record->entries[i].key, key) == 0) return &record->entries[i].value;
    }
    HeyJsonPair *pair = &record->entries[record->count++];
    pair->key = (char *)key;
    pair->value = hey_nil();
    record->keys_borrowed = 1;
    record->shape_id = 0;
    return &pair->value;
  }
  if (hey_rc_assert_enabled || hey_alloc_stats_enabled) return NULL;
  if (!hey_rc_object_is_unique(record)) return NULL;
  return slot;
}

/* Overwrite an entry found by hey_json_owned_overwrite_slot. A freshly seeded slot holds nil, which owns
 * nothing, so it is not released. */
static inline void hey_json_owned_overwrite(HeyValue *slot, HeyValue value) {
  if (slot->kind != HEY_NIL) hey_value_release(*slot);
  *slot = hey_value_for_storage(value);
}

/* The in-place overwrite for the copying _owned shims below. It counts exactly what the general path counts for
 * the same store (one json_put_key_fast and the always-on copy-on-write decision), because those
 * counters are readable without HEY_ALLOC_STATS; it only skips the general path's key lookup by spelling. */
static inline void hey_json_owned_overwrite_count(void) {
  hey_alloc_count(HEY_SHARD_JSON_PUT_KEY_FAST);
  (void)hey_rc_write_decision(1);
}

/* _owned shims: caller must uniquely own the box AND the value (emitter-discharged) and they return the ARGUMENT box; json_put_key_fast unchanged (specs 250/365/645). */

HeyValue *hey_llvm_json_put_key_value_owned(HeyValue *object, const char *key, HeyValue *value) {
  if (!object || !value) return hey_llvm_box_value(hey_nil());
  HEY_VALUE_SEMANTICS_VIOLATION_SITE(value);  /* falsification-site reverse-reachability -- literal element stored into a transient accumulator */
  int same_self = (value == object);
  object = hey_box_cow_unshare(object);
  /* The slot test reads the value's kind only; the copy is made once the store is certain. */
  HeyValue *slot = (!same_self && value != object) ? hey_json_owned_overwrite_slot(object, key) : NULL;
  if (slot) {
    if (!hey_json_object_is_shaped(object->as.json_value)) hey_json_owned_overwrite_count();
    hey_json_owned_overwrite(slot, hey_value_clone(*value));
    return object;
  }
  hey_box_assert_sole(object, __func__);
  hey_box_store(object, hey_json_put_key_owned_static(*object, key ? key : "", hey_value_clone(*value)));
  return object;
}

/* _take CONSUMES the value box; call it only where the emitter proved the register fresh (a borrowed box gets double-owned); value==object keeps the cloning path (spec 1237 leak). */

/* OPTIONS C1a and C2: a record literal whose layout MIR proved (HeyMir.record_literal_shape_plan: no spread,
 * every key a distinct bare name) is a SHAPED record -- one block holding a 24-byte header that points at the
 * compiled key array, then the values alone, every one nil. The literal's puts then overwrite values in
 * place. The record becomes a general one only if a key is later added. */
/* A shaped record of COUNT keys (1 to HEY_JSON_INDEX_THRESHOLD - 1) whose key array KEYS outlives it, every value
 * nil. Compiled record literals and the runtime's own fixed-layout results (hey_result_make) both build here. */
static HeyJsonObject *hey_json_shaped_new_uninit_for_array(const char *const *keys, uint32_t count, const HeyJsonArray *owner_array) {
  hey_rt_containers_ensure_ops();
  size_t bytes = HEY_JSON_SHAPED_VALUES_OFFSET + (size_t)count * sizeof(HeyValue);
  HeyJsonObject *object = NULL;
  uint32_t region_flag = 0u;
  if (owner_array && hey_json_array_in_region(owner_array)) {
    object = (HeyJsonObject *)hey_region_carve_aux_for(owner_array, bytes);
    if (object) region_flag = HEY_JSON_SHAPED_REGION_FLAG;
  }
  if (!object) {
    object = (HeyJsonObject *)hey_small_take(bytes);
    hey_alloc_note_xmalloc(bytes);
  }
  object->refs = 1;
  object->count = (uint32_t)count;
  object->capacity = (uint32_t)count | HEY_JSON_SHAPED_FLAG | region_flag;
  object->shape_id = hey_shaped_keys_shape_id(keys, count);
  object->entries = (HeyJsonPair *)(void *)keys;
  return object;
}

HEY_RT_INTERNAL HeyJsonObject *hey_json_shaped_new_uninit(const char *const *keys, uint32_t count) {
  hey_rt_containers_ensure_ops();
  size_t bytes = HEY_JSON_SHAPED_VALUES_OFFSET + (size_t)count * sizeof(HeyValue);
  HeyJsonObject *object = (HeyJsonObject *)hey_region_carve_object(bytes);
  uint32_t region_flag = object ? HEY_JSON_SHAPED_REGION_FLAG : 0u;
  if (!object) {
    object = (HeyJsonObject *)hey_small_take(bytes);
    hey_alloc_note_xmalloc(bytes);
  }
  object->refs = 1;
  object->count = (uint32_t)count;
  object->capacity = (uint32_t)count | HEY_JSON_SHAPED_FLAG | region_flag;
  object->shape_id = hey_shaped_keys_shape_id(keys, count);
  object->entries = (HeyJsonPair *)(void *)keys;
  return object;
}

HEY_RT_INTERNAL HeyJsonObject *hey_json_shaped_new(const char *const *keys, uint32_t count) {
  HeyJsonObject *object = hey_json_shaped_new_uninit(keys, count);
  HeyValue *values = hey_json_shaped_values(object);
  for (uint32_t i = 0; i < count; i++) values[i] = hey_nil();
  return object;
}

static inline HeyValue hey_json_shaped_take_or_clone(HeyValue *v, int take) {
  if (!v) return hey_nil();
  if (__builtin_expect(v->kind == HEY_INT && !hey_alloc_stats_enabled && !hey_opt_profile_enabled, 1)) {
    HeyValue iv = *v;
    iv.box_refs = 0;
    if (take) {
      unsigned int br = v->box_refs;
      if (br == 0u) hey_box_cell_retire(v);
      else if (br < HEY_IMMORTAL_REFS32) hey_llvm_release_value_ptr(v);
    }
    return iv;
  }
  if (!take) {
    HeyValue cloned = hey_value_clone(*v);
    cloned.box_refs = 0;
    return cloned;
  }
  if (__builtin_expect(!hey_box_is_sole(v), 0)) {
    HeyValue cloned = hey_value_clone(*v);
    cloned.box_refs = 0;
    hey_llvm_release_value_ptr(v);
    return cloned;
  }
  HeyValue taken = *v;
  taken.box_refs = 0;
  hey_box_cell_retire(v);
  return taken;
}

HeyValue *hey_llvm_json_record_seed_value(const char *const *keys, long count) {
  if (!keys || count <= 0 || (size_t)count >= HEY_JSON_INDEX_THRESHOLD) return hey_llvm_json_object_literal_seed_value(count);
  return hey_llvm_box_value(hey_json_value_take(hey_json_shaped_new(keys, (uint32_t)count)));
}

HeyValue *hey_llvm_small_record_seed_init(void *raw, const char *const *keys, long count) {
  hey_rt_containers_ensure_ops();
  HeyJsonObject *object = (HeyJsonObject *)raw;
  size_t bytes = HEY_JSON_SHAPED_VALUES_OFFSET + (size_t)count * sizeof(HeyValue);
  hey_alloc_note_xmalloc(bytes);
  object->refs = 1;
  object->count = (uint32_t)count;
  object->capacity = (uint32_t)count | HEY_JSON_SHAPED_FLAG;
  object->shape_id = hey_shaped_keys_shape_id(keys, (uint32_t)count);
  object->entries = (HeyJsonPair *)(void *)keys;
  HeyValue *values = hey_json_shaped_values(object);
  for (uint32_t i = 0; i < (uint32_t)count; i++) values[i] = hey_nil();
  return hey_llvm_box_value(hey_json_value_take(object));
}

__attribute__((noinline)) static HeyValue hey_json_shaped_take_or_clone_cold(HeyValue *v, int take) {
  return hey_json_shaped_take_or_clone(v, take);
}

static inline void hey_json_shaped_store_zrc(HeyValue *dst, HeyValue *v, int take, void *slab, size_t slab_size) {
  if (__builtin_expect(v != NULL, 1)) {
    unsigned int br = v->box_refs;
    int fast_ok = (br >= HEY_IMMORTAL_REFS32) |
                  (take && br == 0u && slab != NULL &&
                   (uintptr_t)((const unsigned char *)v - (const unsigned char *)slab) < slab_size);
    if (__builtin_expect(fast_ok, 1)) {
      *dst = *v;
      dst->box_refs = 0;
      return;
    }
    if (take && br == 0u && v->kind == HEY_JSON && v->as.json_value != NULL &&
        (v->as.json_value->capacity & HEY_JSON_SHAPED_REGION_FLAG) != 0u &&
        (((uintptr_t)v ^ (uintptr_t)v->as.json_value) < HEY_REGION_CHUNK_BYTES)) {
      *dst = *v;
      dst->box_refs = 0;
      return;
    }
    *dst = hey_json_shaped_take_or_clone_cold(v, take);
    return;
  }
  *dst = hey_nil();
}

static inline HeyValue hey_json_shaped_take_or_clone_zrc(HeyValue *v, int take, void *slab, size_t slab_size) {
  HeyValue out;
  hey_json_shaped_store_zrc(&out, v, take, slab, slab_size);
  return out;
}

__attribute__((noinline)) static HeyValue *hey_llvm_json_record_new_2_slow(const char *const *keys, HeyValue *v0, HeyValue *v1, int64_t take_mask) {
  HeyJsonObject *object = hey_json_shaped_new_uninit(keys, 2u);
  HeyValue *values = hey_json_shaped_values(object);
  values[0] = hey_json_shaped_take_or_clone(v0, (take_mask & 1) != 0);
  values[1] = hey_json_shaped_take_or_clone(v1, (take_mask & 2) != 0);
  return hey_llvm_box_value(hey_json_value_take(object));
}

HEY_ALWAYS_INLINE HeyValue *hey_llvm_json_record_new_2(const char *const *keys, HeyValue *v0, HeyValue *v1, int64_t take_mask) {
  const size_t obj_aligned = (HEY_JSON_SHAPED_VALUES_OFFSET + 2u * sizeof(HeyValue) + 15u) & ~(size_t)15u;
  const size_t box_aligned = (sizeof(HeyValue) + 15u) & ~(size_t)15u;
  void *slab = NULL;
  size_t slab_size = 0;
  unsigned char *raw = (unsigned char *)hey_region_carve_zero_rc_bytes(obj_aligned + box_aligned, &slab, &slab_size);
  if (__builtin_expect(raw != NULL, 1)) {
    HeyJsonObject *object = (HeyJsonObject *)raw;
    HeyValue *box = (HeyValue *)(raw + obj_aligned);
    object->refs = 1;
    object->count = 2u;
    object->capacity = 2u | HEY_JSON_SHAPED_FLAG | HEY_JSON_SHAPED_REGION_FLAG;
    object->shape_id = hey_shaped_keys_shape_id(keys, 2u);
    object->entries = (HeyJsonPair *)(void *)keys;
    HeyValue *values = hey_json_shaped_values(object);
    hey_json_shaped_store_zrc(&values[0], v0, (take_mask & 1) != 0, slab, slab_size);
    hey_json_shaped_store_zrc(&values[1], v1, (take_mask & 2) != 0, slab, slab_size);
    box->kind = HEY_JSON;
    box->box_refs = 0;
    box->as.json_value = object;
    return box;
  }
  return hey_llvm_json_record_new_2_slow(keys, v0, v1, take_mask);
}

__attribute__((noinline)) static HeyValue *hey_llvm_json_record_new_3_slow(const char *const *keys, HeyValue *v0, HeyValue *v1, HeyValue *v2, int64_t take_mask) {
  HeyJsonObject *object = hey_json_shaped_new_uninit(keys, 3u);
  HeyValue *values = hey_json_shaped_values(object);
  values[0] = hey_json_shaped_take_or_clone(v0, (take_mask & 1) != 0);
  values[1] = hey_json_shaped_take_or_clone(v1, (take_mask & 2) != 0);
  values[2] = hey_json_shaped_take_or_clone(v2, (take_mask & 4) != 0);
  return hey_llvm_box_value(hey_json_value_take(object));
}

HEY_ALWAYS_INLINE HeyValue *hey_llvm_json_record_new_3(const char *const *keys, HeyValue *v0, HeyValue *v1, HeyValue *v2, int64_t take_mask) {
  const size_t obj_aligned = (HEY_JSON_SHAPED_VALUES_OFFSET + 3u * sizeof(HeyValue) + 15u) & ~(size_t)15u;
  const size_t box_aligned = (sizeof(HeyValue) + 15u) & ~(size_t)15u;
  void *slab = NULL;
  size_t slab_size = 0;
  unsigned char *raw = (unsigned char *)hey_region_carve_zero_rc_bytes(obj_aligned + box_aligned, &slab, &slab_size);
  if (__builtin_expect(raw != NULL, 1)) {
    HeyJsonObject *object = (HeyJsonObject *)raw;
    HeyValue *box = (HeyValue *)(raw + obj_aligned);
    object->refs = 1;
    object->count = 3u;
    object->capacity = 3u | HEY_JSON_SHAPED_FLAG | HEY_JSON_SHAPED_REGION_FLAG;
    object->shape_id = hey_shaped_keys_shape_id(keys, 3u);
    object->entries = (HeyJsonPair *)(void *)keys;
    HeyValue *values = hey_json_shaped_values(object);
    hey_json_shaped_store_zrc(&values[0], v0, (take_mask & 1) != 0, slab, slab_size);
    hey_json_shaped_store_zrc(&values[1], v1, (take_mask & 2) != 0, slab, slab_size);
    hey_json_shaped_store_zrc(&values[2], v2, (take_mask & 4) != 0, slab, slab_size);
    box->kind = HEY_JSON;
    box->box_refs = 0;
    box->as.json_value = object;
    return box;
  }
  return hey_llvm_json_record_new_3_slow(keys, v0, v1, v2, take_mask);
}

__attribute__((noinline)) static HeyValue *hey_llvm_json_record_new_4_slow(const char *const *keys, HeyValue *v0, HeyValue *v1, HeyValue *v2, HeyValue *v3, int64_t take_mask) {
  HeyJsonObject *object = hey_json_shaped_new_uninit(keys, 4u);
  HeyValue *values = hey_json_shaped_values(object);
  values[0] = hey_json_shaped_take_or_clone(v0, (take_mask & 1) != 0);
  values[1] = hey_json_shaped_take_or_clone(v1, (take_mask & 2) != 0);
  values[2] = hey_json_shaped_take_or_clone(v2, (take_mask & 4) != 0);
  values[3] = hey_json_shaped_take_or_clone(v3, (take_mask & 8) != 0);
  return hey_llvm_box_value(hey_json_value_take(object));
}

HEY_ALWAYS_INLINE HeyValue *hey_llvm_json_record_new_4(const char *const *keys, HeyValue *v0, HeyValue *v1, HeyValue *v2, HeyValue *v3, int64_t take_mask) {
  const size_t obj_aligned = (HEY_JSON_SHAPED_VALUES_OFFSET + 4u * sizeof(HeyValue) + 15u) & ~(size_t)15u;
  const size_t box_aligned = (sizeof(HeyValue) + 15u) & ~(size_t)15u;
  void *slab = NULL;
  size_t slab_size = 0;
  unsigned char *raw = (unsigned char *)hey_region_carve_zero_rc_bytes(obj_aligned + box_aligned, &slab, &slab_size);
  if (__builtin_expect(raw != NULL, 1)) {
    HeyJsonObject *object = (HeyJsonObject *)raw;
    HeyValue *box = (HeyValue *)(raw + obj_aligned);
    object->refs = 1;
    object->count = 4u;
    object->capacity = 4u | HEY_JSON_SHAPED_FLAG | HEY_JSON_SHAPED_REGION_FLAG;
    object->shape_id = hey_shaped_keys_shape_id(keys, 4u);
    object->entries = (HeyJsonPair *)(void *)keys;
    HeyValue *values = hey_json_shaped_values(object);
    hey_json_shaped_store_zrc(&values[0], v0, (take_mask & 1) != 0, slab, slab_size);
    hey_json_shaped_store_zrc(&values[1], v1, (take_mask & 2) != 0, slab, slab_size);
    hey_json_shaped_store_zrc(&values[2], v2, (take_mask & 4) != 0, slab, slab_size);
    hey_json_shaped_store_zrc(&values[3], v3, (take_mask & 8) != 0, slab, slab_size);
    box->kind = HEY_JSON;
    box->box_refs = 0;
    box->as.json_value = object;
    return box;
  }
  return hey_llvm_json_record_new_4_slow(keys, v0, v1, v2, v3, take_mask);
}

static inline uint32_t hey_shaped_keys_shape_id_ic(const char *const *keys, uint32_t count, _Atomic uint32_t *shape_ic) {
  uint32_t sid = atomic_load_explicit(shape_ic, memory_order_relaxed);
  if (__builtin_expect(sid != 0u, 1)) return sid;
  sid = hey_shaped_keys_shape_id(keys, count);
  atomic_store_explicit(shape_ic, sid, memory_order_relaxed);
  return sid;
}

HEY_ALWAYS_INLINE HeyValue *hey_llvm_json_record_new_2_ic(
    const char *const *keys, _Atomic uint32_t *shape_ic, HeyValue *v0, HeyValue *v1, int64_t take_mask) {
  const size_t obj_aligned = (HEY_JSON_SHAPED_VALUES_OFFSET + 2u * sizeof(HeyValue) + 15u) & ~(size_t)15u;
  const size_t box_aligned = (sizeof(HeyValue) + 15u) & ~(size_t)15u;
  void *slab = NULL;
  size_t slab_size = 0;
  unsigned char *raw = (unsigned char *)hey_region_carve_zero_rc_bytes(obj_aligned + box_aligned, &slab, &slab_size);
  if (__builtin_expect(raw != NULL, 1)) {
    HeyJsonObject *object = (HeyJsonObject *)raw;
    HeyValue *box = (HeyValue *)(raw + obj_aligned);
    object->refs = 1;
    object->count = 2u;
    object->capacity = 2u | HEY_JSON_SHAPED_FLAG | HEY_JSON_SHAPED_REGION_FLAG;
    object->shape_id = hey_shaped_keys_shape_id_ic(keys, 2u, shape_ic);
    object->entries = (HeyJsonPair *)(void *)keys;
    HeyValue *values = hey_json_shaped_values(object);
    hey_json_shaped_store_zrc(&values[0], v0, (take_mask & 1) != 0, slab, slab_size);
    hey_json_shaped_store_zrc(&values[1], v1, (take_mask & 2) != 0, slab, slab_size);
    box->kind = HEY_JSON;
    box->box_refs = 0;
    box->as.json_value = object;
    return box;
  }
  return hey_llvm_json_record_new_2_slow(keys, v0, v1, take_mask);
}

HeyValue *hey_llvm_json_record_new_2_small_ic(
    void *raw, const char *const *keys, _Atomic uint32_t *shape_ic, HeyValue *v0, HeyValue *v1, int64_t take_mask) {
  hey_rt_containers_ensure_ops();
  HeyJsonObject *object = (HeyJsonObject *)raw;
  size_t bytes = HEY_JSON_SHAPED_VALUES_OFFSET + 2u * sizeof(HeyValue);
  hey_alloc_note_xmalloc(bytes);
  object->refs = 1;
  object->count = 2u;
  object->capacity = 2u | HEY_JSON_SHAPED_FLAG;
  object->shape_id = hey_shaped_keys_shape_id_ic(keys, 2u, shape_ic);
  object->entries = (HeyJsonPair *)(void *)keys;
  HeyValue *values = hey_json_shaped_values(object);
  values[0] = hey_json_shaped_take_or_clone(v0, (take_mask & 1) != 0);
  values[1] = hey_json_shaped_take_or_clone(v1, (take_mask & 2) != 0);
  return hey_llvm_box_value(hey_json_value_take(object));
}

HEY_ALWAYS_INLINE HeyValue *hey_llvm_json_record_new_2_reg(
    void *arena, const char *const *keys, _Atomic uint32_t *shape_ic, HeyValue *v0, HeyValue *v1, int64_t take_mask) {
  const size_t obj_aligned = (HEY_JSON_SHAPED_VALUES_OFFSET + 2u * sizeof(HeyValue) + 15u) & ~(size_t)15u;
  const size_t box_aligned = (sizeof(HeyValue) + 15u) & ~(size_t)15u;
  void *slab = NULL;
  size_t slab_size = 0;
  unsigned char *raw = (unsigned char *)hey_region_carve_arena_zrc(arena, obj_aligned + box_aligned, &slab, &slab_size);
  if (__builtin_expect(raw != NULL, 1)) {
    HeyJsonObject *object = (HeyJsonObject *)raw;
    HeyValue *box = (HeyValue *)(raw + obj_aligned);
    object->refs = 1;
    object->count = 2u;
    object->capacity = 2u | HEY_JSON_SHAPED_FLAG | HEY_JSON_SHAPED_REGION_FLAG;
    object->shape_id = hey_shaped_keys_shape_id_ic(keys, 2u, shape_ic);
    object->entries = (HeyJsonPair *)(void *)keys;
    HeyValue *values = hey_json_shaped_values(object);
    hey_json_shaped_store_zrc(&values[0], v0, (take_mask & 1) != 0, slab, slab_size);
    hey_json_shaped_store_zrc(&values[1], v1, (take_mask & 2) != 0, slab, slab_size);
    box->kind = HEY_JSON;
    box->box_refs = 0;
    box->as.json_value = object;
    return box;
  }
  return hey_llvm_json_record_new_2_slow(keys, v0, v1, take_mask);
}

HEY_ALWAYS_INLINE HeyValue *hey_llvm_json_record_new_3_reg(
    void *arena, const char *const *keys, _Atomic uint32_t *shape_ic, HeyValue *v0, HeyValue *v1, HeyValue *v2, int64_t take_mask) {
  const size_t obj_aligned = (HEY_JSON_SHAPED_VALUES_OFFSET + 3u * sizeof(HeyValue) + 15u) & ~(size_t)15u;
  const size_t box_aligned = (sizeof(HeyValue) + 15u) & ~(size_t)15u;
  void *slab = NULL;
  size_t slab_size = 0;
  unsigned char *raw = (unsigned char *)hey_region_carve_arena_zrc(arena, obj_aligned + box_aligned, &slab, &slab_size);
  if (__builtin_expect(raw != NULL, 1)) {
    HeyJsonObject *object = (HeyJsonObject *)raw;
    HeyValue *box = (HeyValue *)(raw + obj_aligned);
    object->refs = 1;
    object->count = 3u;
    object->capacity = 3u | HEY_JSON_SHAPED_FLAG | HEY_JSON_SHAPED_REGION_FLAG;
    object->shape_id = hey_shaped_keys_shape_id_ic(keys, 3u, shape_ic);
    object->entries = (HeyJsonPair *)(void *)keys;
    HeyValue *values = hey_json_shaped_values(object);
    hey_json_shaped_store_zrc(&values[0], v0, (take_mask & 1) != 0, slab, slab_size);
    hey_json_shaped_store_zrc(&values[1], v1, (take_mask & 2) != 0, slab, slab_size);
    hey_json_shaped_store_zrc(&values[2], v2, (take_mask & 4) != 0, slab, slab_size);
    box->kind = HEY_JSON;
    box->box_refs = 0;
    box->as.json_value = object;
    return box;
  }
  return hey_llvm_json_record_new_3_slow(keys, v0, v1, v2, take_mask);
}

HEY_ALWAYS_INLINE HeyValue *hey_llvm_json_record_new_4_reg(
    void *arena, const char *const *keys, _Atomic uint32_t *shape_ic, HeyValue *v0, HeyValue *v1, HeyValue *v2, HeyValue *v3, int64_t take_mask) {
  const size_t obj_aligned = (HEY_JSON_SHAPED_VALUES_OFFSET + 4u * sizeof(HeyValue) + 15u) & ~(size_t)15u;
  const size_t box_aligned = (sizeof(HeyValue) + 15u) & ~(size_t)15u;
  void *slab = NULL;
  size_t slab_size = 0;
  unsigned char *raw = (unsigned char *)hey_region_carve_arena_zrc(arena, obj_aligned + box_aligned, &slab, &slab_size);
  if (__builtin_expect(raw != NULL, 1)) {
    HeyJsonObject *object = (HeyJsonObject *)raw;
    HeyValue *box = (HeyValue *)(raw + obj_aligned);
    object->refs = 1;
    object->count = 4u;
    object->capacity = 4u | HEY_JSON_SHAPED_FLAG | HEY_JSON_SHAPED_REGION_FLAG;
    object->shape_id = hey_shaped_keys_shape_id_ic(keys, 4u, shape_ic);
    object->entries = (HeyJsonPair *)(void *)keys;
    HeyValue *values = hey_json_shaped_values(object);
    hey_json_shaped_store_zrc(&values[0], v0, (take_mask & 1) != 0, slab, slab_size);
    hey_json_shaped_store_zrc(&values[1], v1, (take_mask & 2) != 0, slab, slab_size);
    hey_json_shaped_store_zrc(&values[2], v2, (take_mask & 4) != 0, slab, slab_size);
    hey_json_shaped_store_zrc(&values[3], v3, (take_mask & 8) != 0, slab, slab_size);
    box->kind = HEY_JSON;
    box->box_refs = 0;
    box->as.json_value = object;
    return box;
  }
  return hey_llvm_json_record_new_4_slow(keys, v0, v1, v2, v3, take_mask);
}

HEY_ALWAYS_INLINE HeyValue *hey_llvm_json_record_new_3_ic(
    const char *const *keys, _Atomic uint32_t *shape_ic, HeyValue *v0, HeyValue *v1, HeyValue *v2, int64_t take_mask) {
  const size_t obj_aligned = (HEY_JSON_SHAPED_VALUES_OFFSET + 3u * sizeof(HeyValue) + 15u) & ~(size_t)15u;
  const size_t box_aligned = (sizeof(HeyValue) + 15u) & ~(size_t)15u;
  void *slab = NULL;
  size_t slab_size = 0;
  unsigned char *raw = (unsigned char *)hey_region_carve_zero_rc_bytes(obj_aligned + box_aligned, &slab, &slab_size);
  if (__builtin_expect(raw != NULL, 1)) {
    HeyJsonObject *object = (HeyJsonObject *)raw;
    HeyValue *box = (HeyValue *)(raw + obj_aligned);
    object->refs = 1;
    object->count = 3u;
    object->capacity = 3u | HEY_JSON_SHAPED_FLAG | HEY_JSON_SHAPED_REGION_FLAG;
    object->shape_id = hey_shaped_keys_shape_id_ic(keys, 3u, shape_ic);
    object->entries = (HeyJsonPair *)(void *)keys;
    HeyValue *values = hey_json_shaped_values(object);
    hey_json_shaped_store_zrc(&values[0], v0, (take_mask & 1) != 0, slab, slab_size);
    hey_json_shaped_store_zrc(&values[1], v1, (take_mask & 2) != 0, slab, slab_size);
    hey_json_shaped_store_zrc(&values[2], v2, (take_mask & 4) != 0, slab, slab_size);
    box->kind = HEY_JSON;
    box->box_refs = 0;
    box->as.json_value = object;
    return box;
  }
  return hey_llvm_json_record_new_3_slow(keys, v0, v1, v2, take_mask);
}

HEY_ALWAYS_INLINE HeyValue *hey_llvm_json_record_new_4_ic(
    const char *const *keys, _Atomic uint32_t *shape_ic, HeyValue *v0, HeyValue *v1, HeyValue *v2, HeyValue *v3, int64_t take_mask) {
  const size_t obj_aligned = (HEY_JSON_SHAPED_VALUES_OFFSET + 4u * sizeof(HeyValue) + 15u) & ~(size_t)15u;
  const size_t box_aligned = (sizeof(HeyValue) + 15u) & ~(size_t)15u;
  void *slab = NULL;
  size_t slab_size = 0;
  unsigned char *raw = (unsigned char *)hey_region_carve_zero_rc_bytes(obj_aligned + box_aligned, &slab, &slab_size);
  if (__builtin_expect(raw != NULL, 1)) {
    HeyJsonObject *object = (HeyJsonObject *)raw;
    HeyValue *box = (HeyValue *)(raw + obj_aligned);
    object->refs = 1;
    object->count = 4u;
    object->capacity = 4u | HEY_JSON_SHAPED_FLAG | HEY_JSON_SHAPED_REGION_FLAG;
    object->shape_id = hey_shaped_keys_shape_id_ic(keys, 4u, shape_ic);
    object->entries = (HeyJsonPair *)(void *)keys;
    HeyValue *values = hey_json_shaped_values(object);
    hey_json_shaped_store_zrc(&values[0], v0, (take_mask & 1) != 0, slab, slab_size);
    hey_json_shaped_store_zrc(&values[1], v1, (take_mask & 2) != 0, slab, slab_size);
    hey_json_shaped_store_zrc(&values[2], v2, (take_mask & 4) != 0, slab, slab_size);
    hey_json_shaped_store_zrc(&values[3], v3, (take_mask & 8) != 0, slab, slab_size);
    box->kind = HEY_JSON;
    box->box_refs = 0;
    box->as.json_value = object;
    return box;
  }
  return hey_llvm_json_record_new_4_slow(keys, v0, v1, v2, v3, take_mask);
}

/* =========================================================================
 * L-PRF-15 Option A: Escaping Unboxed Flat Fixed-Slot Record constructors
 * ========================================================================= */
static inline void hey_flat_zero_value_slots(HeyJsonObject *object, const HeyFlatRecordDesc *desc) {
  if ((desc->flags & 1u) == 0u) return;
  for (uint32_t i = 0; i < desc->count; i++) {
    if (desc->slot_kinds[i] == HEY_FLAT_SLOT_VALUE) {
      HeyValue *sv = (HeyValue *)(void *)((unsigned char *)object + desc->offsets[i]);
      *sv = hey_nil();
    }
  }
}

HeyValue *hey_llvm_flat_record_new_box(HeyFlatRecordDesc *desc, HeyJsonObject **out_obj) {
  hey_rt_containers_ensure_ops();
  hey_flat_desc_ensure_ids(desc);
  size_t bytes = (size_t)desc->total_bytes;
  const size_t obj_aligned = (bytes + 15u) & ~(size_t)15u;
  const size_t box_aligned = (sizeof(HeyValue) + 15u) & ~(size_t)15u;
  void *slab = NULL;
  size_t slab_size = 0;
  unsigned char *raw = (unsigned char *)hey_region_carve_zero_rc_bytes(obj_aligned + box_aligned, &slab, &slab_size);
  if (__builtin_expect(raw != NULL, 1)) {
    HeyJsonObject *object = (HeyJsonObject *)raw;
    HeyValue *box = (HeyValue *)(raw + obj_aligned);
    object->refs = 1u;
    object->count = desc->count;
    object->capacity = desc->count | HEY_JSON_FLAT_FLAG | HEY_JSON_SHAPED_REGION_FLAG;
    object->shape_id = __atomic_load_n(&desc->shape_id, __ATOMIC_RELAXED);
    object->entries = (HeyJsonPair *)(void *)desc;
    hey_flat_zero_value_slots(object, desc);
    box->kind = HEY_JSON;
    box->box_refs = 0u;
    box->as.json_value = object;
    if (out_obj) *out_obj = object;
    return box;
  }
  HeyJsonObject *object = (HeyJsonObject *)hey_region_carve_object(bytes);
  uint32_t region_flag = object ? HEY_JSON_SHAPED_REGION_FLAG : 0u;
  if (!object) {
    object = (HeyJsonObject *)hey_small_take(bytes);
    hey_alloc_note_xmalloc(bytes);
  }
  object->refs = 1u;
  object->count = desc->count;
  object->capacity = desc->count | HEY_JSON_FLAT_FLAG | region_flag;
  object->shape_id = __atomic_load_n(&desc->shape_id, __ATOMIC_RELAXED);
  object->entries = (HeyJsonPair *)(void *)desc;
  hey_flat_zero_value_slots(object, desc);
  if (out_obj) *out_obj = object;
  return hey_llvm_box_value(hey_json_value_take(object));
}

HeyValue *hey_llvm_flat_record_new_box_reg(void *arena_ptr, HeyFlatRecordDesc *desc, HeyJsonObject **out_obj) {
  hey_rt_containers_ensure_ops();
  hey_flat_desc_ensure_ids(desc);
  size_t bytes = (size_t)desc->total_bytes;
  const size_t obj_aligned = (bytes + 15u) & ~(size_t)15u;
  const size_t box_aligned = (sizeof(HeyValue) + 15u) & ~(size_t)15u;
  void *slab = NULL;
  size_t slab_size = 0;
  unsigned char *raw = (unsigned char *)hey_region_carve_arena_zrc(arena_ptr, obj_aligned + box_aligned, &slab, &slab_size);
  if (__builtin_expect(raw != NULL, 1)) {
    HeyJsonObject *object = (HeyJsonObject *)raw;
    HeyValue *box = (HeyValue *)(raw + obj_aligned);
    object->refs = 1u;
    object->count = desc->count;
    object->capacity = desc->count | HEY_JSON_FLAT_FLAG | HEY_JSON_SHAPED_REGION_FLAG;
    object->shape_id = __atomic_load_n(&desc->shape_id, __ATOMIC_RELAXED);
    object->entries = (HeyJsonPair *)(void *)desc;
    hey_flat_zero_value_slots(object, desc);
    box->kind = HEY_JSON;
    box->box_refs = 0u;
    box->as.json_value = object;
    if (out_obj) *out_obj = object;
    return box;
  }
  return hey_llvm_flat_record_new_box(desc, out_obj);
}

void hey_llvm_flat_slot_store_value(HeyValue *dst_slot, HeyValue *val_box, int64_t take) {
  if (!dst_slot) return;
  *dst_slot = hey_value_for_storage(hey_json_shaped_take_or_clone(val_box, take != 0));
}

void hey_llvm_flat_slot_store_str16(HeyValue *dst_slot, const HeyStr *str_val, int64_t take) {
  if (!dst_slot) return;
  if (!str_val) { *dst_slot = hey_nil(); return; }
  HeyStr s = take ? *str_val : hey_str_to_owned(str_val);
  if (take && hey_str_class(&s) == HEY_STR_BORROWED) s = hey_str_to_owned(&s);
  *dst_slot = hey_string_from_str_owned(s);
}

/* A `nil` field: the same store as put_key_value_owned_take with a nil box, without allocating the box. */

/* An Int field: the same in-place overwrite as put_key_value_owned_take when the record is uniquely owned and
 * already holds this key, so an i64 store is never slower than storing a boxed Int. */
HeyValue *hey_llvm_json_put_key_i64_owned(HeyValue *object, const char *key, long value) {
  if (!object) return hey_llvm_box_value(hey_nil());
  object = hey_box_cow_unshare(object);
  HeyValue *slot = hey_json_owned_overwrite_slot(object, key);
  if (slot) {
    if (!hey_json_object_is_shaped(object->as.json_value)) hey_json_owned_overwrite_count();
    hey_json_owned_overwrite(slot, hey_int(value));
    return object;
  }
  hey_box_assert_sole(object, __func__);
  hey_box_store(object, hey_json_put_key_owned_static(*object, key ? key : "", hey_int(value)));
  return object;
}

HeyValue *hey_llvm_json_put_key_f64_owned(HeyValue *object, const char *key, double value) {
  if (!object) return hey_llvm_box_value(hey_nil());
  HeyValue fv = hey_float(value);
  object = hey_box_cow_unshare(object);
  HeyValue *slot = hey_json_owned_overwrite_slot(object, key);
  if (slot) {
    if (!hey_json_object_is_shaped(object->as.json_value)) hey_json_owned_overwrite_count();
    hey_json_owned_overwrite(slot, fv);
    return object;
  }
  hey_box_assert_sole(object, __func__);
  hey_box_store(object, hey_json_put_key_owned_static(*object, key ? key : "", fv));
  return object;
}

HeyValue *hey_llvm_json_put_key_bool_owned(HeyValue *object, const char *key, int64_t value) {
  if (!object) return hey_llvm_box_value(hey_nil());
  HeyValue bv = hey_bool(value != 0);
  object = hey_box_cow_unshare(object);
  HeyValue *slot = hey_json_owned_overwrite_slot(object, key);
  if (slot) {
    if (!hey_json_object_is_shaped(object->as.json_value)) hey_json_owned_overwrite_count();
    hey_json_owned_overwrite(slot, bv);
    return object;
  }
  hey_box_assert_sole(object, __func__);
  hey_box_store(object, hey_json_put_key_owned_static(*object, key ? key : "", bv));
  return object;
}

HeyValue *hey_llvm_json_put_key_str_owned(HeyValue *object, const char *key, const HeyStr *value) {
  if (!object || !value) return hey_llvm_box_value(hey_nil());
  object = hey_box_cow_unshare(object);
  HeyValue sv = {0};
  hey_value_set_str_consume(&sv, hey_str_to_owned(value));
  HeyValue *slot = hey_json_owned_overwrite_slot(object, key);
  if (slot) {
    if (!hey_json_object_is_shaped(object->as.json_value)) hey_json_owned_overwrite_count();
    hey_json_owned_overwrite(slot, sv);
    return object;
  }
  hey_box_assert_sole(object, __func__);
  hey_box_store(object, hey_json_put_key_owned_static(*object, key ? key : "", sv));
  return object;
}

__attribute__((noinline)) static HeyValue *hey_llvm_json_put_key_value_owned_take_slow(HeyValue *object, const char *key, HeyValue *value) {
  if (!object || !value) return hey_llvm_box_value(hey_nil());
  if (value == object) {
    HeyValue cloned = hey_value_clone(*value);
    cloned.box_refs = 0;
    object = hey_box_cow_unshare(object);
    hey_box_assert_sole(object, __func__);
    if (object != value) hey_llvm_release_value_ptr(value);
    hey_box_store(object, hey_json_put_key_owned_static(*object, key ? key : "", cloned));
    return object;
  }
  object = hey_box_cow_unshare(object);
  HeyValue *slot = hey_json_owned_overwrite_slot(object, key);
  if (!hey_box_is_sole(value)) {
    HeyValue cloned = hey_value_clone(*value);
    cloned.box_refs = 0;
    hey_llvm_release_value_ptr(value);
    if (slot) {
      if (!hey_json_object_is_shaped(object->as.json_value)) hey_json_owned_overwrite_count();
      hey_json_owned_overwrite(slot, cloned);
      return object;
    }
    hey_box_assert_sole(object, __func__);
    hey_box_store(object, hey_json_put_key_owned_static(*object, key ? key : "", cloned));
    return object;
  }
  HeyValue taken = *value;
  if (slot) {
    if (!hey_json_object_is_shaped(object->as.json_value)) hey_json_owned_overwrite_count();
    hey_box_cell_retire(value);
    hey_json_owned_overwrite(slot, taken);
    return object;
  }
  hey_box_store(value, hey_nil());
  hey_box_assert_sole(object, __func__);
  HeyValue updated = hey_json_put_key_owned_static(*object, key ? key : "", taken);
  hey_box_cell_retire(value);
  hey_box_store(object, updated);
  return object;
}

HEY_ALWAYS_INLINE HeyValue *hey_llvm_json_put_key_value_owned_take(HeyValue *object, const char *key, HeyValue *value) {
  if (__builtin_expect(object && value && value != object && hey_box_is_sole(object), 1)) {
    HEY_VALUE_SEMANTICS_VIOLATION_SITE(value);
    unsigned int vrefs = value->box_refs;
    if (__builtin_expect(vrefs == 0u || (vrefs >= HEY_IMMORTAL_REFS32 && value->kind == HEY_INT), 1)) {
      HeyValue *slot = hey_json_owned_overwrite_slot(object, key);
      if (__builtin_expect(slot != NULL, 1)) {
        HeyValue taken = *value;
        taken.box_refs = 0u;
        if (!hey_json_object_is_shaped(object->as.json_value)) hey_json_owned_overwrite_count();
        if (vrefs == 0u) hey_box_cell_retire(value);
        hey_json_owned_overwrite(slot, taken);
        return object;
      }
    }
  }
  return hey_llvm_json_put_key_value_owned_take_slow(object, key, value);
}

/* The key operand a boxed put hands hey_json_put_owned. A String key is passed as a borrowed view: the put
 * reads its bytes for the lookup and copies them only when it adds an entry,
 * and releasing a view does nothing, so the copy a clone would make is never needed. Any
 * other kind is cloned, because an array store reads the key as a value. */
static inline HeyValue hey_json_put_key_operand(const HeyValue *key) {
  if (key->kind != HEY_STRING) return hey_value_clone(*key);
#ifdef HEY_VALUE_LAYOUT_COMPACT16
  return hey_value_clone(*key);
#else
  HeyValue view = *key;
  view.as.str = hey_str_borrow_bytes(hey_string_value_data(key), hey_string_value_length(key));
  return view;
#endif
}

/* Only the collection is moved; key and value keep the sibling's clones and the value's violation site. */

/* A map keyed by a raw String (the caller's borrowed char *): the generic put's object arm with the key
 * viewed instead of boxed. The text is copied only when the key is new (hey_json_object_set_take copies on
 * insert and overwrites an existing key in place), and the same counter is bumped, so a program observes
 * nothing but the missing box. Every other receiver kind takes the generic put, which raises its error. */
/* The in-place twin of hey_llvm_json_put_cstr_i64_take_collection, licensed by MIR's `; reuse` fact (the slot's box
 * is sole-owned): the map is updated through the caller's box and that same box is returned, so a release-then-
 * store around this call is a use-after-free. The payload keeps its copy-on-write check in the put. */

/* Spec 1292 runtime-typed put: hey_json_put dispatches on receiver kind and key runtime type, FAIL-CLOSED with no default arm; the collection and value are cloned for put_owned, the key passed as hey_json_put_key_operand says. */
HeyValue *hey_llvm_json_put_value(HeyValue *collection, HeyValue *key, HeyValue *value) {
  if (!collection || !key || !value) return hey_llvm_box_value(hey_nil());
  HEY_VALUE_SEMANTICS_VIOLATION_SITE(collection);  /* falsification-site put_value */
  HEY_VALUE_SEMANTICS_VIOLATION_SITE(value);  /* falsification-site reverse-reachability -- the clone that copies a value INTO a structure */
  HeyValue receiver = *collection;
  HeyValue position = *key;
  HeyValue incoming = hey_nil(), field_key = hey_nil(), field = hey_nil();
  void *slots[] = {&incoming, &field_key, &field};
  HeyFrameCleanup frame;
  hey_frame_cleanup_push(&frame, slots, "VVV", 3);
  incoming = hey_value_clone(receiver);
  field_key = hey_json_put_key_operand(&position);
  /* Storage requires an explicit owned promotion for compiler-node fields;
   * borrowing the call operand must not erase that separate restriction. */
  field = hey_value_clone(*value);
  /* Transfer all three credits to the existing guarded consuming owner.
   * The original boxed arguments remain borrowed and may alias each other. */
  hey_frame_cleanup_pop(&frame);
  return hey_llvm_box_value(hey_json_put_owned(incoming, field_key, field));
}

/* In-place boxed-key twin of hey_llvm_json_put_value (in-place map-merge path): mutates the collection
   THROUGH the caller's box and returns that pointer -- NO collection clone -- so a `put(consumed_param, k, v)`
   rebuild in a `; consume` callee reuses the map in place. Licensed by the caller's move/ownarg authorization
   (the release obligation entered here); key and value are borrowed args, so both are cloned (never a _take).
   hey_json_put_owned COW-handles a shared backing; a release-then-store around this call is a use-after-free. */
static inline int hey_value_kind_is_immediate(HeyKind k) {
  return k == HEY_NIL || k == HEY_INT || k == HEY_BOOL || k == HEY_FLOAT;
}

HeyValue *hey_llvm_json_put_value_owned(HeyValue *collection, HeyValue *key, HeyValue *value) {
  if (!collection || !key || !value) {
    hey_llvm_release_value_ptr(collection);
    return hey_llvm_box_value(hey_nil());
  }
  if (collection->box_refs || collection == key || collection == value) {
    HeyValue *result = hey_llvm_json_put_value(collection, key, value);
    hey_llvm_release_value_ptr(collection);
    return result;
  }
  HEY_VALUE_SEMANTICS_VIOLATION_SITE(value);  /* falsification-site reverse-reachability -- value stored into the accumulator */
  hey_box_assert_sole(collection, __func__);
  if (!hey_rc_assert_enabled && collection->kind == HEY_JSON && collection->as.json_value &&
      key->kind == HEY_STRING) {
    HeyJsonObject *obj = collection->as.json_value;
    const char *kdata = hey_string_value_data(key);
    size_t klen = hey_string_value_length(key);
    if ((klen == 0 || kdata[0] != HEY_MAP_INT_KEY_MARK) && !hey_json_object_is_flat(obj) && hey_rc_object_is_unique(obj)) {
      HeyValue *existing = hey_json_find_value_range(obj, kdata ? kdata : "", klen);
      if (existing) {
        HeyValue cloned = hey_value_for_storage(hey_value_clone(*value));
        hey_alloc_count(HEY_SHARD_JSON_PUTS);
        (void)hey_rc_write_decision(1);
        hey_value_release(*existing);
        *existing = cloned;
        return collection;
      }
    }
  } else if (collection->kind == HEY_ARRAY && collection->as.array_value && key->kind == HEY_INT) {
    HeyJsonArray *arr = collection->as.array_value;
    long idx_raw = key->as.int_value;
    if ((uint64_t)idx_raw < (uint64_t)arr->count && hey_rc_array_is_unique(arr)) {
      size_t idx = (size_t)idx_raw;
      HeyArrayRepr repr = hey_json_array_repr(arr);
      if (repr == HEY_ARRAY_REPR_BOXED && arr->storage.items) {
        HEY_RC_ASSERT_LIVE("json_array", "hey_json_array_set_take", arr);
        hey_rc_assert_acyclic(arr, *value, "hey_json_array_set_take");
        HeyValue nv = hey_value_kind_is_immediate(value->kind)
                          ? *value
                          : hey_value_for_storage(hey_value_clone(*value));
        nv.box_refs = 0;
        hey_alloc_count(HEY_SHARD_JSON_PUTS);
        (void)hey_rc_write_decision(1);
        HeyValue old = arr->storage.items[idx];
        arr->storage.items[idx] = nv;
        if (!hey_value_kind_is_immediate(old.kind)) hey_value_release(old);
        return collection;
      }
      if (repr == HEY_ARRAY_REPR_I64 && value->kind == HEY_INT) {
        HEY_RC_ASSERT_LIVE("json_array", "hey_json_array_set_i64", arr);
        hey_alloc_count(HEY_SHARD_JSON_PUTS);
        (void)hey_rc_write_decision(1);
        arr->storage.i64_items[idx] = (int64_t)value->as.int_value;
        return collection;
      }
      if (repr == HEY_ARRAY_REPR_F64 && value->kind == HEY_FLOAT) {
        HEY_RC_ASSERT_LIVE("json_array", "hey_json_array_set_f64", arr);
        hey_alloc_count(HEY_SHARD_JSON_PUTS);
        (void)hey_rc_write_decision(1);
        arr->storage.f64_items[idx] = value->as.float_value;
        return collection;
      }
      if (repr == HEY_ARRAY_REPR_BOOL && value->kind == HEY_BOOL) {
        HEY_RC_ASSERT_LIVE("json_array", "hey_json_array_set_bool", arr);
        hey_alloc_count(HEY_SHARD_JSON_PUTS);
        (void)hey_rc_write_decision(1);
        arr->storage.bool_items[idx] = value->as.bool_value ? 1u : 0u;
        return collection;
      }
    }
  }
  /* Snapshot aliases before transferring the prefix payload to its guarded callee. */
  HeyValue field = hey_value_clone(*value);
  HeyValue field_key = hey_json_put_key_operand(key);
  HeyValue incoming = *collection;
  hey_box_store(collection, hey_nil());
  hey_box_store(collection, hey_json_put_owned(incoming, field_key, field));
  return collection;
}

/* Raw-String-key twin of hey_llvm_json_put_value_owned, with the same licence and the same in-place store
   through the caller's box. The key is a raw String the caller still owns: it is VIEWED for the lookup and
   copied only when the put inserts a new entry (hey_json_object_set_take_keyed copies a key it adds), so
   updating an existing entry copies no key text. Boxing the key first copied it on every put. */

/* Mutates through the caller's box (licensed by heyc_llvm_inplace_acc_licensed) and returns that pointer -- a release-then-store around this call is a use-after-free. */

/* The five push helpers stay on hey_json_push: it appends in place with no hidden clone; the loop-carried non-literal append's ABI clone is out of scope here. */
HeyValue *hey_llvm_json_push_i64(HeyValue *collection, long value) {
  if (!collection) return hey_llvm_box_value(hey_nil());
  HEY_VALUE_SEMANTICS_VIOLATION_SITE(collection);  /* falsification-site push */
  return hey_llvm_box_value(hey_json_push(hey_value_clone(*collection), hey_int(value)));
}

HeyValue *hey_llvm_json_push_value(HeyValue *collection, HeyValue *value) {
  if (!collection || !value) return hey_llvm_box_value(hey_nil());
  HEY_VALUE_SEMANTICS_VIOLATION_SITE(collection);  /* falsification-site push */
  HEY_VALUE_SEMANTICS_VIOLATION_SITE(value);  /* falsification-site reverse-reachability -- the clone that copies a value INTO an array */
  return hey_llvm_box_value(hey_json_push(hey_value_clone(*collection), hey_value_clone(*value)));
}

/* hey_json_push already appends in place; dropping the shim's clone de-quadratifies array literals, and its error path releases the collection and returns nil. */

HeyValue *hey_llvm_json_push_i64_owned(HeyValue *collection, long value) {
  if (!collection || collection->box_refs) {
    HeyValue *result = hey_llvm_json_push_i64(collection, value);
    hey_llvm_release_value_ptr(collection);
    return result;
  }
  hey_box_assert_sole(collection, __func__);
  HeyValue incoming = *collection;
  hey_box_store(collection, hey_nil());
  hey_box_store(collection, hey_json_push(incoming, hey_int(value)));
  return collection;
}

HeyValue *hey_llvm_json_push_value_owned(HeyValue *collection, HeyValue *value) {
  if (!collection || !value) {
    hey_llvm_release_value_ptr(collection);
    return hey_llvm_box_value(hey_nil());
  }
  if (collection->box_refs || collection == value) {
    HeyValue *result = hey_llvm_json_push_value(collection, value);
    hey_llvm_release_value_ptr(collection);
    return result;
  }
  HEY_VALUE_SEMANTICS_VIOLATION_SITE(value);  /* falsification-site reverse-reachability -- array literal element stored into a transient accumulator */
  hey_box_assert_sole(collection, __func__);
  HeyValue field = hey_value_clone(*value);
  HeyValue incoming = *collection;
  hey_box_store(collection, hey_nil());
  hey_box_store(collection, hey_json_push(incoming, field));
  return collection;
}

/* Persistent source updates transfer one box credit, not a claim that its
 * shell/backing is unique. Keep the caller's shadow live through these calls.
 * On failure the borrowed fallback has not consumed that credit. On success
 * it is retired exactly once; sole shells use the existing guarded COW owner.
 * Aggregate prefix callers retain their narrower, unchanged _owned contract. */
HeyValue *hey_llvm_json_push_value_take_receiver(HeyValue *collection, HeyValue *value) {
  if (!collection || !value || collection->box_refs || collection == value) {
    HeyValue *result = hey_llvm_json_push_value(collection, value);
    hey_llvm_release_value_ptr(collection);
    return result;
  }
  return hey_llvm_json_push_value_owned(collection, value);
}

HeyValue *hey_llvm_json_put_value_take_receiver(HeyValue *collection, HeyValue *key, HeyValue *value) {
  if (__builtin_expect(collection != NULL && key != NULL && value != NULL &&
                       collection->box_refs == 0 && collection != key && collection != value, 1)) {
    if (collection->kind == HEY_JSON && collection->as.json_value != NULL && key->kind == HEY_STRING) {
      const char *kdata = hey_string_value_data(key);
      size_t klen = hey_string_value_length(key);
      HeyJsonObject *obj = collection->as.json_value;
      int unique = __builtin_expect(atomic_load_explicit(&hey_concurrent_user_threads, memory_order_relaxed) == 0, 1)
                       ? hey_rc_count_is_unique((size_t)obj->refs)
                       : hey_rc_object_is_unique(obj);
      if (__builtin_expect((klen == 0 || kdata[0] != HEY_MAP_INT_KEY_MARK) && !hey_json_object_is_flat(obj) && unique, 1)) {
        HeyValue *existing = hey_json_find_value_range(obj, kdata ? kdata : "", klen);
        if (__builtin_expect(existing != NULL, 1)) {
          HEY_RC_ASSERT_LIVE("json_object", "hey_json_object_set_take", obj);
          hey_rc_assert_acyclic(obj, *value, "hey_json_object_set_take");
          hey_alloc_count(HEY_SHARD_JSON_PUT_KEY_FAST);
          HeyValue nv = hey_value_kind_is_immediate(value->kind)
                            ? *value
                            : hey_value_for_storage(hey_value_clone(*value));
          nv.box_refs = 0;
          HeyValue old = *existing;
          *existing = nv;
          if (!hey_value_kind_is_immediate(old.kind)) hey_value_release(old);
          return collection;
        }
      }
    } else if (collection->kind == HEY_ARRAY && collection->as.array_value != NULL && key->kind == HEY_INT) {
      HeyJsonArray *arr = collection->as.array_value;
      long idx_raw = key->as.int_value;
      if (__builtin_expect((uint64_t)idx_raw < (uint64_t)arr->count, 1)) {
        int unique = __builtin_expect(atomic_load_explicit(&hey_concurrent_user_threads, memory_order_relaxed) == 0, 1)
                         ? hey_rc_count_is_unique((size_t)arr->refs)
                         : hey_rc_array_is_unique(arr);
        if (__builtin_expect(unique, 1)) {
          size_t idx = (size_t)idx_raw;
          HeyArrayRepr repr = hey_json_array_repr(arr);
          if (repr == HEY_ARRAY_REPR_BOXED && arr->storage.items != NULL) {
            HEY_RC_ASSERT_LIVE("json_array", "hey_json_array_set_take", arr);
            hey_rc_assert_acyclic(arr, *value, "hey_json_array_set_take");
            hey_alloc_count(HEY_SHARD_JSON_PUTS);
            (void)hey_rc_write_decision(1);
            HeyValue nv = hey_value_kind_is_immediate(value->kind)
                              ? *value
                              : hey_value_for_storage(hey_value_clone(*value));
            nv.box_refs = 0;
            HeyValue old = arr->storage.items[idx];
            arr->storage.items[idx] = nv;
            if (!hey_value_kind_is_immediate(old.kind)) hey_value_release(old);
            return collection;
          }
          if (repr == HEY_ARRAY_REPR_I64 && value->kind == HEY_INT) {
            HEY_RC_ASSERT_LIVE("json_array", "hey_json_array_set_i64", arr);
            hey_alloc_count(HEY_SHARD_JSON_PUTS);
            (void)hey_rc_write_decision(1);
            arr->storage.i64_items[idx] = (int64_t)value->as.int_value;
            return collection;
          }
          if (repr == HEY_ARRAY_REPR_F64 && value->kind == HEY_FLOAT) {
            HEY_RC_ASSERT_LIVE("json_array", "hey_json_array_set_f64", arr);
            hey_alloc_count(HEY_SHARD_JSON_PUTS);
            (void)hey_rc_write_decision(1);
            arr->storage.f64_items[idx] = value->as.float_value;
            return collection;
          }
          if (repr == HEY_ARRAY_REPR_BOOL && value->kind == HEY_BOOL) {
            HEY_RC_ASSERT_LIVE("json_array", "hey_json_array_set_bool", arr);
            hey_alloc_count(HEY_SHARD_JSON_PUTS);
            (void)hey_rc_write_decision(1);
            arr->storage.bool_items[idx] = value->as.bool_value ? 1u : 0u;
            return collection;
          }
        }
      }
    }
  }
  if (!collection || !key || !value || collection->box_refs || collection == key || collection == value) {
    HeyValue *result = hey_llvm_json_put_value(collection, key, value);
    hey_llvm_release_value_ptr(collection);
    return result;
  }
  return hey_llvm_json_put_value_owned(collection, key, value);
}

__attribute__((noinline)) static HeyValue *hey_llvm_json_put_value_take_both_slow(
    HeyValue *collection, HeyValue *key, HeyValue *value) {
  HeyValue *result = hey_llvm_json_put_value_take_receiver(collection, key, value);
  hey_llvm_release_value_ptr(value);
  return result;
}

HeyValue *hey_llvm_json_put_value_take_both(HeyValue *collection, HeyValue *key, HeyValue *value) {
  if (__builtin_expect(collection != NULL && key != NULL && value != NULL &&
                       collection->box_refs == 0 && collection != key && collection != value, 1)) {
    if (collection->kind == HEY_JSON && collection->as.json_value != NULL && key->kind == HEY_STRING) {
      const char *kdata = hey_string_value_data(key);
      size_t klen = hey_string_value_length(key);
      HeyJsonObject *obj = collection->as.json_value;
      int unique = __builtin_expect(atomic_load_explicit(&hey_concurrent_user_threads, memory_order_relaxed) == 0, 1)
                       ? hey_rc_count_is_unique((size_t)obj->refs)
                       : hey_rc_object_is_unique(obj);
      if (__builtin_expect((klen == 0 || kdata[0] != HEY_MAP_INT_KEY_MARK) && !hey_json_object_is_flat(obj) && unique, 1)) {
        HeyValue *existing = hey_json_find_value_range(obj, kdata ? kdata : "", klen);
        if (__builtin_expect(existing != NULL, 1)) {
          HEY_RC_ASSERT_LIVE("json_object", "hey_json_object_set_take", obj);
          hey_rc_assert_acyclic(obj, *value, "hey_json_object_set_take");
          hey_alloc_count(HEY_SHARD_JSON_PUT_KEY_FAST);
          HeyValue nv;
          if (__builtin_expect(value->box_refs == 0u, 1)) {
            nv = hey_value_kind_is_immediate(value->kind) ? *value : hey_value_for_storage(*value);
            nv.box_refs = 0;
            hey_box_cell_retire(value);
          } else {
            nv = hey_value_kind_is_immediate(value->kind) ? *value : hey_value_for_storage(hey_value_clone(*value));
            nv.box_refs = 0;
            if (value->box_refs < HEY_IMMORTAL_REFS32) hey_llvm_release_value_ptr(value);
          }
          HeyValue old = *existing;
          *existing = nv;
          if (!hey_value_kind_is_immediate(old.kind)) hey_value_release(old);
          return collection;
        }
      }
    } else if (collection->kind == HEY_ARRAY && collection->as.array_value != NULL && key->kind == HEY_INT) {
      HeyJsonArray *arr = collection->as.array_value;
      long idx_raw = key->as.int_value;
      if (__builtin_expect((uint64_t)idx_raw < (uint64_t)arr->count, 1)) {
        int unique = __builtin_expect(atomic_load_explicit(&hey_concurrent_user_threads, memory_order_relaxed) == 0, 1)
                         ? hey_rc_count_is_unique((size_t)arr->refs)
                         : hey_rc_array_is_unique(arr);
        if (__builtin_expect(unique, 1)) {
          size_t idx = (size_t)idx_raw;
          HeyArrayRepr repr = hey_json_array_repr(arr);
          if (repr == HEY_ARRAY_REPR_BOXED && arr->storage.items != NULL) {
            HEY_RC_ASSERT_LIVE("json_array", "hey_json_array_set_take", arr);
            hey_rc_assert_acyclic(arr, *value, "hey_json_array_set_take");
            hey_alloc_count(HEY_SHARD_JSON_PUTS);
            (void)hey_rc_write_decision(1);
            HeyValue nv;
            if (__builtin_expect(value->box_refs == 0u, 1)) {
              nv = hey_value_kind_is_immediate(value->kind) ? *value : hey_value_for_storage(*value);
              nv.box_refs = 0;
              hey_box_cell_retire(value);
            } else {
              nv = hey_value_kind_is_immediate(value->kind) ? *value : hey_value_for_storage(hey_value_clone(*value));
              nv.box_refs = 0;
              if (value->box_refs < HEY_IMMORTAL_REFS32) hey_llvm_release_value_ptr(value);
            }
            HeyValue old = arr->storage.items[idx];
            arr->storage.items[idx] = nv;
            if (!hey_value_kind_is_immediate(old.kind)) hey_value_release(old);
            return collection;
          }
          if (repr == HEY_ARRAY_REPR_I64 && value->kind == HEY_INT) {
            HEY_RC_ASSERT_LIVE("json_array", "hey_json_array_set_i64", arr);
            hey_alloc_count(HEY_SHARD_JSON_PUTS);
            (void)hey_rc_write_decision(1);
            arr->storage.i64_items[idx] = (int64_t)value->as.int_value;
            if (__builtin_expect(value->box_refs == 0u, 1)) hey_box_cell_retire(value);
            else if (value->box_refs < HEY_IMMORTAL_REFS32) hey_llvm_release_value_ptr(value);
            return collection;
          }
          if (repr == HEY_ARRAY_REPR_F64 && value->kind == HEY_FLOAT) {
            HEY_RC_ASSERT_LIVE("json_array", "hey_json_array_set_f64", arr);
            hey_alloc_count(HEY_SHARD_JSON_PUTS);
            (void)hey_rc_write_decision(1);
            arr->storage.f64_items[idx] = value->as.float_value;
            if (__builtin_expect(value->box_refs == 0u, 1)) hey_box_cell_retire(value);
            else if (value->box_refs < HEY_IMMORTAL_REFS32) hey_llvm_release_value_ptr(value);
            return collection;
          }
          if (repr == HEY_ARRAY_REPR_BOOL && value->kind == HEY_BOOL) {
            HEY_RC_ASSERT_LIVE("json_array", "hey_json_array_set_bool", arr);
            hey_alloc_count(HEY_SHARD_JSON_PUTS);
            (void)hey_rc_write_decision(1);
            arr->storage.bool_items[idx] = value->as.bool_value ? 1u : 0u;
            if (__builtin_expect(value->box_refs == 0u, 1)) hey_box_cell_retire(value);
            else if (value->box_refs < HEY_IMMORTAL_REFS32) hey_llvm_release_value_ptr(value);
            return collection;
          }
        }
      }
    }
  }
  return hey_llvm_json_put_value_take_both_slow(collection, key, value);
}

static inline HeyValue hey_str_borrowed_key_value(const HeyStr *key) {
#ifdef HEY_VALUE_LAYOUT_COMPACT16
  return key ? hey_string_from_str_owned(hey_str_to_owned(key)) : hey_string("");
#else
  HeyValue view = {.kind = HEY_STRING, .box_refs = 0};
  view.as.str = key ? hey_str_borrow_bytes(hey_str_data(key), hey_str_length(key)) : hey_str_empty();
  return view;
#endif
}

static inline void hey_str_borrowed_key_release(HeyValue *view) {
#ifdef HEY_VALUE_LAYOUT_COMPACT16
  hey_value_release(*view);
#else
  (void)view;
#endif
}

__attribute__((noinline)) static int64_t hey_llvm_json_has_str_i64_slow(HeyValue *collection, const HeyStr *key) {
  if (!collection || !key) return 0;
  HeyValue key_view = hey_str_borrowed_key_value(key);
  int64_t out = hey_json_has_borrowed(collection, &key_view) ? 1 : 0;
  hey_str_borrowed_key_release(&key_view);
  return out;
}

int64_t hey_llvm_json_has_str_i64(HeyValue *collection, const HeyStr *key) {
  if (__builtin_expect(collection != NULL && key != NULL && collection->kind == HEY_JSON, 1)) {
    const char *kdata = hey_str_data(key);
    size_t klen = hey_str_length(key);
    if (__builtin_expect(klen == 0 || kdata[0] != HEY_MAP_INT_KEY_MARK, 1)) {
      hey_alloc_count(HEY_SHARD_JSON_HAS_KEY_FAST);
      return hey_json_find_value_range(collection->as.json_value, kdata ? kdata : "", klen) != NULL ? 1 : 0;
    }
  }
  return hey_llvm_json_has_str_i64_slow(collection, key);
}

__attribute__((noinline)) static HeyValue *hey_llvm_json_get_str_value_slow(HeyValue *collection, const HeyStr *key) {
  if (!collection || !key) return hey_llvm_box_value(hey_nil());
  HeyValue key_view = hey_str_borrowed_key_value(key);
  HeyValue *out = hey_llvm_box_value(hey_json_get_borrowed(collection, &key_view));
  hey_str_borrowed_key_release(&key_view);
  return out;
}

HeyValue *hey_llvm_json_get_str_value(HeyValue *collection, const HeyStr *key) {
  if (__builtin_expect(collection != NULL && key != NULL && collection->kind == HEY_JSON, 1)) {
    const char *kdata = hey_str_data(key);
    size_t klen = hey_str_length(key);
    if (__builtin_expect(klen == 0 || kdata[0] != HEY_MAP_INT_KEY_MARK, 1)) {
      hey_alloc_count(HEY_SHARD_JSON_GET_KEY_FAST);
      HeyValue *found = hey_json_find_value_range(collection->as.json_value, kdata ? kdata : "", klen);
      if (__builtin_expect(!hey_alloc_stats_enabled && found != NULL && found->kind == HEY_INT, 1)) return hey_llvm_box_int(found->as.int_value);
      return hey_llvm_box_value(found ? hey_value_clone(*found) : hey_nil());
    }
  }
  return hey_llvm_json_get_str_value_slow(collection, key);
}

__attribute__((noinline)) static HeyValue *hey_llvm_json_get_str_borrowed_value_slow(HeyValue *collection, const HeyStr *key) {
  if (!collection || !key) return (HeyValue *)&hey_borrowed_index_nil;
  const HeyValue *target = collection;
  if (target->kind == HEY_JSON) {
    HeyValue key_view = hey_str_borrowed_key_value(key);
    char *owned_key = NULL;
    const char *key_bytes = NULL;
    size_t key_length = 0;
    HeyValue *found = NULL;
    if (hey_map_key_bytes(&key_view, "get", &owned_key, &key_bytes, &key_length)) {
      found = hey_json_find_value_range(target->as.json_value, key_bytes, key_length);
    }
    free(owned_key);
    hey_str_borrowed_key_release(&key_view);
    return found ? found : (HeyValue *)&hey_borrowed_index_nil;
  }
  const char *kdata = hey_str_data(key);
  size_t klen = hey_str_length(key);
  char kbuf[128];
  size_t copy_len = klen < sizeof(kbuf) - 1 ? klen : sizeof(kbuf) - 1;
  if (copy_len > 0 && kdata) memcpy(kbuf, kdata, copy_len);
  kbuf[copy_len] = '\0';
  HeyValue fallback = hey_json_get_key_borrowed_range(collection, kbuf, klen);
  hey_value_release(fallback);
  return (HeyValue *)&hey_borrowed_index_nil;
}

HeyValue *hey_llvm_json_get_str_borrowed_into(HeyValue *collection, const HeyStr *key, HeyValue *tmp) {
  if (__builtin_expect(collection != NULL && key != NULL && collection->kind == HEY_JSON, 1)) {
    const char *kdata = hey_str_data(key);
    size_t klen = hey_str_length(key);
    if (__builtin_expect(klen == 0 || kdata[0] != HEY_MAP_INT_KEY_MARK, 1)) {
      hey_alloc_count(HEY_SHARD_JSON_GET_KEY_FAST);
      HeyValue *found = tmp ? hey_json_find_value_range_into(collection->as.json_value, kdata ? kdata : "", klen, tmp)
                            : hey_json_find_value_range(collection->as.json_value, kdata ? kdata : "", klen);
      return found ? found : (HeyValue *)&hey_borrowed_index_nil;
    }
  }
  return hey_llvm_json_get_str_borrowed_value_slow(collection, key);
}

HeyValue *hey_llvm_json_get_str_borrowed_value(HeyValue *collection, const HeyStr *key) {
  return hey_llvm_json_get_str_borrowed_into(collection, key, NULL);
}

__attribute__((noinline)) static HeyValue *hey_llvm_index_read_str_value_slow(HeyValue *collection, const HeyStr *key) {
  if (!collection || !key) return hey_llvm_box_value(hey_nil());
  HeyValue key_view = hey_str_borrowed_key_value(key);
  HeyValue *out = hey_llvm_index_read_value(collection, &key_view);
  hey_str_borrowed_key_release(&key_view);
  return out;
}

HeyValue *hey_llvm_index_read_str_value(HeyValue *collection, const HeyStr *key) {
  if (__builtin_expect(collection != NULL && key != NULL && collection->kind == HEY_JSON, 1)) {
    const char *kdata = hey_str_data(key);
    size_t klen = hey_str_length(key);
    if (__builtin_expect(klen == 0 || kdata[0] != HEY_MAP_INT_KEY_MARK, 1)) {
      hey_alloc_count(HEY_SHARD_JSON_GET_KEY_FAST);
      HeyValue *found = hey_json_find_value_range(collection->as.json_value, kdata ? kdata : "", klen);
      if (__builtin_expect(!hey_alloc_stats_enabled && found != NULL && found->kind == HEY_INT, 1)) return hey_llvm_box_int(found->as.int_value);
      return hey_llvm_box_value(found ? hey_value_clone(*found) : hey_nil());
    }
  }
  return hey_llvm_index_read_str_value_slow(collection, key);
}

static HeyValue hey_json_put_str_range_owned(HeyValue collection, const char *kdata, size_t klen, HeyValue value) {
  hey_alloc_count(HEY_SHARD_JSON_PUT_KEY_FAST);
  if (collection.kind == HEY_JSON && collection.as.json_value) {
    collection = hey_rc_cow_unshare_object(collection);
    hey_json_object_set_take_range(collection.as.json_value, kdata ? kdata : "", klen, value);
    return collection;
  }
  int inplace = 0;
  HeyJsonObject *copy = hey_json_object_for_write(collection, &inplace);
  hey_json_object_set_take_range(copy, kdata ? kdata : "", klen, value);
  if (!inplace) hey_value_release(collection);
  return hey_json_value_take(copy);
}

HeyValue *hey_llvm_index_read_str_borrowed_into(HeyValue *collection, const HeyStr *key, HeyValue *tmp) {
  if (!collection || !key) return (HeyValue *)&hey_borrowed_index_nil;
  const HeyValue *target = collection;
  if (__builtin_expect(target != NULL && target->kind == HEY_JSON, 1)) {
    return hey_llvm_json_get_str_borrowed_into(collection, key, tmp);
  }
  if (target != NULL && target->kind != HEY_ARRAY && target->kind != HEY_BYTES) {
    const HeyValue *rs, *re;
    if (!hey_range_values(target, &rs, &re)) {
      return hey_llvm_json_get_str_borrowed_into(collection, key, tmp);
    }
  }
  HeyValue key_view = hey_str_borrowed_key_value(key);
  HeyValue receiver = *collection;
  if (hey_index_value_in_range(&receiver, &key_view)) {
    HeyValue fallback = hey_json_get_borrowed(&receiver, &key_view);
    hey_value_release(fallback);
  }
  hey_str_borrowed_key_release(&key_view);
  return (HeyValue *)&hey_borrowed_index_nil;
}

HeyValue *hey_llvm_index_read_str_borrowed_value(HeyValue *collection, const HeyStr *key) {
  return hey_llvm_index_read_str_borrowed_into(collection, key, NULL);
}

HeyValue *hey_llvm_json_put_str_value(HeyValue *collection, const HeyStr *key, HeyValue *value) {
  if (!collection || !key || !value) return hey_llvm_box_value(hey_nil());
  const char *kdata = hey_str_data(key);
  size_t klen = hey_str_length(key);
  if ((collection->kind == HEY_JSON || collection->kind == HEY_NIL) &&
      (klen == 0 || kdata[0] != HEY_MAP_INT_KEY_MARK)) {
    HEY_VALUE_SEMANTICS_VIOLATION_SITE(collection);  /* falsification-site put_key */
    HEY_VALUE_SEMANTICS_VIOLATION_SITE(value);
    return hey_llvm_box_value(hey_json_put_str_range_owned(hey_value_clone(*collection), kdata, klen, hey_value_clone(*value)));
  }
  HeyValue key_view = hey_str_borrowed_key_value(key);
  HeyValue *out = hey_llvm_json_put_value(collection, &key_view, value);
  hey_str_borrowed_key_release(&key_view);
  return out;
}

__attribute__((noinline)) static HeyValue *hey_llvm_json_put_str_value_take_receiver_slow(
    HeyValue *collection, const HeyStr *key, HeyValue *value) {
  if (!collection || !key || !value || collection->box_refs || collection == value) {
    HeyValue *result = hey_llvm_json_put_str_value(collection, key, value);
    hey_llvm_release_value_ptr(collection);
    return result;
  }
  const char *kdata = hey_str_data(key);
  size_t klen = hey_str_length(key);
  if ((collection->kind == HEY_JSON || collection->kind == HEY_NIL) &&
      (klen == 0 || kdata[0] != HEY_MAP_INT_KEY_MARK)) {
    HEY_VALUE_SEMANTICS_VIOLATION_SITE(value);
    hey_box_assert_sole(collection, __func__);
    HeyValue field = hey_value_clone(*value);
    HeyValue incoming = *collection;
    hey_box_store(collection, hey_nil());
    hey_box_store(collection, hey_json_put_str_range_owned(incoming, kdata, klen, field));
    return collection;
  }
  HeyValue key_view = hey_str_borrowed_key_value(key);
  HeyValue *out = hey_llvm_json_put_value_owned(collection, &key_view, value);
  hey_str_borrowed_key_release(&key_view);
  return out;
}

HeyValue *hey_llvm_json_put_str_value_take_receiver(HeyValue *collection, const HeyStr *key, HeyValue *value) {
  if (__builtin_expect(collection != NULL && key != NULL && value != NULL &&
                       collection->box_refs == 0 && collection != value &&
                       collection->kind == HEY_JSON && collection->as.json_value != NULL, 1)) {
    const char *kdata = hey_str_data(key);
    size_t klen = hey_str_length(key);
    HeyJsonObject *obj = collection->as.json_value;
    int unique = __builtin_expect(atomic_load_explicit(&hey_concurrent_user_threads, memory_order_relaxed) == 0, 1)
                     ? hey_rc_count_is_unique((size_t)obj->refs)
                     : hey_rc_object_is_unique(obj);
    if (__builtin_expect((klen == 0 || kdata[0] != HEY_MAP_INT_KEY_MARK) && !hey_json_object_is_flat(obj) && unique, 1)) {
      HeyValue *existing = hey_json_find_value_range(obj, kdata ? kdata : "", klen);
      if (__builtin_expect(existing != NULL &&
                           hey_value_kind_is_immediate(existing->kind) &&
                           hey_value_kind_is_immediate(value->kind), 1)) {
        hey_alloc_count(HEY_SHARD_JSON_PUT_KEY_FAST);
        HeyValue v = *value;
        v.box_refs = 0;
        *existing = v;
        return collection;
      }
    }
  }
  return hey_llvm_json_put_str_value_take_receiver_slow(collection, key, value);
}

__attribute__((noinline)) static HeyValue *hey_llvm_json_put_str_value_take_both_slow(
    HeyValue *collection, const HeyStr *key, HeyValue *value) {
  HeyValue *result = hey_llvm_json_put_str_value_take_receiver(collection, key, value);
  hey_llvm_release_value_ptr(value);
  return result;
}

HeyValue *hey_llvm_json_put_str_value_take_both(HeyValue *collection, const HeyStr *key, HeyValue *value) {
  if (__builtin_expect(collection != NULL && key != NULL && value != NULL &&
                       collection->box_refs == 0 && collection != value &&
                       collection->kind == HEY_JSON && collection->as.json_value != NULL, 1)) {
    const char *kdata = hey_str_data(key);
    size_t klen = hey_str_length(key);
    HeyJsonObject *obj = collection->as.json_value;
    int unique = __builtin_expect(atomic_load_explicit(&hey_concurrent_user_threads, memory_order_relaxed) == 0, 1)
                     ? hey_rc_count_is_unique((size_t)obj->refs)
                     : hey_rc_object_is_unique(obj);
    if (__builtin_expect((klen == 0 || kdata[0] != HEY_MAP_INT_KEY_MARK) && !hey_json_object_is_flat(obj) && unique, 1)) {
      HeyValue *existing = hey_json_find_value_range(obj, kdata ? kdata : "", klen);
      if (__builtin_expect(existing != NULL, 1)) {
        HEY_RC_ASSERT_LIVE("json_object", "hey_json_object_set_take", obj);
        hey_rc_assert_acyclic(obj, *value, "hey_json_object_set_take");
        hey_alloc_count(HEY_SHARD_JSON_PUT_KEY_FAST);
        HeyValue nv;
        if (__builtin_expect(value->box_refs == 0u, 1)) {
          nv = hey_value_kind_is_immediate(value->kind) ? *value : hey_value_for_storage(*value);
          nv.box_refs = 0;
          hey_box_cell_retire(value);
        } else {
          nv = hey_value_kind_is_immediate(value->kind) ? *value : hey_value_for_storage(hey_value_clone(*value));
          nv.box_refs = 0;
          if (value->box_refs < HEY_IMMORTAL_REFS32) hey_llvm_release_value_ptr(value);
        }
        HeyValue old = *existing;
        *existing = nv;
        if (!hey_value_kind_is_immediate(old.kind)) hey_value_release(old);
        return collection;
      }
    }
  }
  return hey_llvm_json_put_str_value_take_both_slow(collection, key, value);
}

static inline void hey_split_array_push_str(HeyJsonArray *array, HeyStr owned_piece) {
  if (array->count == hey_json_array_capacity(array)) {
    size_t capacity = hey_json_array_capacity(array);
    hey_json_array_resize_storage(array, capacity ? capacity * 2 : 4, HEY_ARRAY_REPR_BOXED);
  }
  array->storage.items[array->count++] = hey_string_from_str_owned(owned_piece);
  hey_alloc_count(HEY_SHARD_ARRAY_APPENDS);
}

HeyValue *hey_llvm_split_str_value(const HeyStr *text, const HeyStr *separator) {
  if (!text || !separator) {
    hey_runtime_error("split expects string, string");
    return hey_llvm_box_value(hey_json_empty_array());
  }
  const char *haystack = hey_str_data(text);
  const char *sep = hey_str_data(separator);
  size_t hay_len = hey_str_length(text), sep_len = hey_str_length(separator);
  size_t init_cap = sep_len == 0 ? hay_len : 4;
  HeyJsonArray *array;
  if (init_cap > 0 && init_cap <= (HEY_SMALL_MAX_BYTES - sizeof(HeyJsonArray)) / sizeof(HeyValue)) {
    size_t bytes = sizeof(HeyJsonArray) + init_cap * sizeof(HeyValue);
    array = (HeyJsonArray *)hey_region_carve_object(bytes);
    size_t region_flag = array ? HEY_JSON_ARRAY_REGION_FLAG : 0;
    if (!array) {
      array = (HeyJsonArray *)hey_small_take(bytes);
      hey_alloc_note_xmalloc(bytes);
    }
    array->refs = 1;
    array->count = 0;
    array->capacity = init_cap | region_flag | HEY_JSON_ARRAY_INLINE_FLAG | hey_json_array_repr_bits(HEY_ARRAY_REPR_BOXED);
    array->storage.items = (HeyValue *)(void *)(array + 1);
  } else {
    array = hey_json_array_new();
  }
  if (sep_len == 0) {
    for (size_t i = 0; i < hay_len; i++) hey_split_array_push_str(array, hey_str_from_bytes(haystack + i, 1));
  } else if (sep_len == 1) {
    unsigned char delim = (unsigned char)sep[0];
    size_t offset = 0;
    while (offset <= hay_len) {
      const char *hit = (const char *)memchr(haystack + offset, delim, hay_len - offset);
      if (!hit) break;
      size_t piece_len = (size_t)(hit - (haystack + offset));
      HeyStr owned_piece;
      if (piece_len <= HEY_STR_INLINE_MAX) {
        owned_piece = hey_str_empty();
        owned_piece.length = (uint32_t)piece_len;
        if (piece_len) memcpy(owned_piece.bytes, haystack + offset, piece_len);
      } else {
        owned_piece = hey_str_from_bytes(haystack + offset, piece_len);
      }
      hey_split_array_push_str(array, owned_piece);
      offset += piece_len + 1;
    }
    size_t tail_len = hay_len - offset;
    HeyStr owned_tail;
    if (tail_len <= HEY_STR_INLINE_MAX) {
      owned_tail = hey_str_empty();
      owned_tail.length = (uint32_t)tail_len;
      if (tail_len) memcpy(owned_tail.bytes, haystack + offset, tail_len);
    } else {
      owned_tail = hey_str_from_bytes(haystack + offset, tail_len);
    }
    hey_split_array_push_str(array, owned_tail);
  } else {
    size_t offset = 0;
    long match;
    while ((match = hey_find_bytes((const unsigned char *)haystack + offset, hay_len - offset,
                                   (const unsigned char *)sep, sep_len)) >= 0) {
      HeyStr piece = hey_str_slice(text, offset, (size_t)match);
      hey_split_array_push_str(array, hey_str_to_owned(&piece));
      offset += (size_t)match + sep_len;
    }
    HeyStr tail = hey_str_slice(text, offset, hay_len - offset);
    hey_split_array_push_str(array, hey_str_to_owned(&tail));
  }
  return hey_llvm_box_value(hey_json_array_value_take(array));
}

__attribute__((noinline)) static int64_t hey_llvm_parse_fixed_str_i64_slow(const char *p, const char *end, int64_t scale) {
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
    if (whole_fits) whole_fits = hey_fixed_digit_push(&whole, (unsigned long)(*p - '0'));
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
  int fits = whole_fits && hey_fixed_compose(whole, factor, frac, negative, &out);
  if (excess) hey_runtime_error("parse_fixed has too many fractional digits for scale");
  if (invalid) hey_runtime_fail(HEY_FAILURE_CONVERSION, "parse_fixed found invalid fixed-point text");
  if (!fits && !excess && !invalid) hey_runtime_fail(HEY_FAILURE_CONVERSION, "parse_fixed found a value outside the 64-bit range");
  return (int64_t)out;
}

HEY_ALWAYS_INLINE int64_t hey_llvm_parse_fixed_str_i64(const HeyStr *text, int64_t scale) {
  static const unsigned long pow10_tbl[10] = {
    1UL, 10UL, 100UL, 1000UL, 10000UL, 100000UL, 1000000UL, 10000000UL, 100000000UL, 1000000000UL
  };
  if (__builtin_expect(!text || scale < 0 || scale > 9, 0)) {
    hey_runtime_error("parse_fixed expects string, non-negative integer scale <= 9");
    return 0;
  }
  const char *p = hey_str_data(text);
  size_t len = hey_str_length(text);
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
          if (__builtin_expect(fdigits >= scale, 0)) return hey_llvm_parse_fixed_str_i64_slow(p, end, scale);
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
  return hey_llvm_parse_fixed_str_i64_slow(p, end, scale);
}

HeyStr hey_llvm_format_fixed_str(int64_t value, int64_t scale) {
  if (scale < 0 || scale > 9) {
    hey_runtime_error("format_fixed expects integer value and scale 0..9");
    return hey_str_empty();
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
  return hey_str_from_bytes(cursor, (size_t)(end - cursor));
}

/* Opens a record taken from its last holder for in-place reuse by the
 * put chain that rebuilds it (MIR record reuse of `{...r, k: v}`). It
 * accepts exactly what the map spread accepts, a JSON object, and raises the
 * spread's own error otherwise, so reuse never changes behaviour. The box
 * passes through; uniqueness is still decided by each insert's refs == 1 test.
 * `count` is the rebuilt construction's entry count, like a literal seed. */
__attribute__((noinline)) static HeyValue *hey_llvm_json_reuse_open_take_slow(HeyValue *record) {
  if (!record || record->kind != HEY_JSON) {
    hey_runtime_error("merge expects two JSON objects or two JSON arrays");
    hey_llvm_release_value_ptr(record);
    return hey_llvm_box_value(hey_nil());
  }
  HeyValue shallow = hey_value_clone(*record);
  shallow.box_refs = 0;
  hey_llvm_release_value_ptr(record);
  return hey_llvm_box_value(shallow);
}

HEY_ALWAYS_INLINE HeyValue *hey_llvm_json_reuse_open_take(HeyValue *record, long count) {
  (void)count;
  if (__builtin_expect(record && record->kind == HEY_JSON && record->box_refs == 0u, 1)) {
    return record;
  }
  return hey_llvm_json_reuse_open_take_slow(record);
}

/* Opens an array taken from its last holder for in-place append/spread reuse
 * (`[...xs, ...]`). Preserves spread's exact runtime error on non-arrays. When
 * the incoming box cell is shared (`box_refs > 0`), detaches a fresh sole box
 * cell with a COW-shared backing reference so every trailing `_owned` append or
 * spread satisfies `hey_box_assert_sole` and unshares through
 * `hey_rc_cow_unshare_array` (`hey_rc_count_is_unique`). */
HeyValue *hey_llvm_json_array_reuse_open_take(HeyValue *array_box) {
  if (!array_box || array_box->kind != HEY_ARRAY) {
    hey_runtime_error("merge expects two JSON objects or two JSON arrays");
    hey_llvm_release_value_ptr(array_box);
    return hey_llvm_box_value(hey_nil());
  }
  if (array_box->box_refs) {
    HeyValue shallow = hey_value_clone(*array_box);
    hey_llvm_release_value_ptr(array_box);
    return hey_llvm_box_value(shallow);
  }
  return array_box;
}

/* ARRAY arm of _owned_take; hey_json_push consumes the value on both paths (error path releases the collection and returns nil), so nothing is left to free. */

/* Structured range construction (MIR4206 operators 22 and 23) over borrowed
 * bounds. A closed range is the half-open range ending one past its stop, the
 * same construction the source C backend uses, including its bound errors. */
HeyValue *hey_llvm_range_closed_value(HeyValue *start, HeyValue *stop) {
  return hey_llvm_box_value(hey_range_closed(start ? hey_value_clone(*start) : hey_nil(), stop ? hey_value_clone(*stop) : hey_nil()));
}

HeyValue *hey_llvm_range_closed_i64_value(long start, long stop) {
  return hey_llvm_box_value(hey_range_closed(hey_int(start), hey_int(stop)));
}

HeyValue *hey_llvm_range_half_open_value(HeyValue *start, HeyValue *stop) {
  return hey_llvm_box_value(hey_range_until(start ? hey_value_clone(*start) : hey_nil(), stop ? hey_value_clone(*stop) : hey_nil()));
}

/* The private iterator owns [iterable, cursor, length]. Cursor and length are
 * exact language Ints; the immutable iterable snapshot is evaluated once.
 * Begin borrows its input and retains one snapshot; advance borrows state; current returns one owned
 * element credit. The caller's ordinary owner frame retires the state. */
HeyValue *hey_llvm_for_begin_value(HeyValue *iterable) {
  HeyValue taken = hey_nil();
  HeyValue length = hey_nil();
  HeyValue result = hey_nil();
  void *slots[] = {&taken, &length, &result};
  HeyFrameCleanup frame;
  hey_frame_cleanup_push(&frame, slots, "VVV", 3);
  if (iterable) taken = hey_value_clone(*iterable);
  if (taken.kind == HEY_STRING) {
    HeyValue characters = hey_text_code_points(hey_string_value_data(&taken), hey_string_length(&taken));
    hey_value_release(taken);
    taken = characters;
  }
  length = hey_json_len_value_borrowed(&taken);
  result = hey_json_empty_array();
  HeyValue incoming = result; result = hey_nil();
  HeyValue field = taken; taken = hey_nil();
  result = hey_json_push(incoming, field);
  incoming = result; result = hey_nil();
  result = hey_json_push(incoming, hey_int(-1));
  incoming = result; result = hey_nil();
  field = length; length = hey_nil();
  result = hey_json_push(incoming, field);
  hey_json_array_ensure_boxed(result.as.array_value);
  HeyValue *boxed = hey_llvm_box_value(result); result = hey_nil();
  hey_frame_cleanup_pop(&frame);
  return boxed;
}

int64_t hey_llvm_for_advance_i64(HeyValue *state) {
  if (!state || state->kind != HEY_ARRAY || !state->as.array_value || state->as.array_value->count != 3) return 0;
  HeyJsonArray *arr = state->as.array_value;
  if (hey_json_array_repr(arr) != HEY_ARRAY_REPR_BOXED || !arr->storage.items) hey_json_array_ensure_boxed(arr);
  HeyValue *values = arr->storage.items;
  if (values[1].kind == HEY_INT && values[2].kind == HEY_INT) {
    long cur = values[1].as.int_value;
    long lim = values[2].as.int_value;
    if (cur >= lim) return 0;
    long next_i = 0;
    if (!__builtin_add_overflow(cur, 1L, &next_i)) {
      values[1].as.int_value = next_i;
      return next_i < lim;
    }
  }
  if (!hey_value_is_int(values[1]) || !hey_value_is_int(values[2])) return 0;
  if (hey_int_compare_any(values[1], values[2]) >= 0) return 0;
  HeyValue next = hey_int_add_any(hey_value_clone(values[1]), hey_int(1));
  hey_value_release(values[1]);
  values[1] = next;
  return hey_int_compare_any(values[1], values[2]) < 0;
}

HeyValue *hey_llvm_for_current_value(HeyValue *state) {
  if (!state || state->kind != HEY_ARRAY || !state->as.array_value || state->as.array_value->count != 3) return hey_llvm_box_value(hey_nil());
  HeyJsonArray *arr = state->as.array_value;
  if (hey_json_array_repr(arr) != HEY_ARRAY_REPR_BOXED || !arr->storage.items) hey_json_array_ensure_boxed(arr);
  HeyValue *values = arr->storage.items;
  if (values[0].kind == HEY_ARRAY && values[1].kind == HEY_INT && values[0].as.array_value != NULL) {
    HeyJsonArray *src = values[0].as.array_value;
    long idx = values[1].as.int_value;
    if (idx >= 0 && (size_t)idx < src->count) {
      return hey_llvm_box_value(hey_json_array_clone_elem(src, (size_t)idx));
    }
  }
  return hey_llvm_box_value(hey_json_get_borrowed(&values[0], &values[1]));
}

/* ---- Direct unboxed homogeneous HeyJsonArray MIR/LLVM entrypoints ([000.92]) --------------------------------- */
/* hey_array_fast_bypass, hey_concurrent_user_threads, and hey_alloc_stats are defined in hey_rt_alloc.c (rt_core). */

__attribute__((noinline)) static int64_t hey_llvm_array_get_i64_slow(HeyValue *collection, int64_t index) {
  if (collection != NULL && collection->kind == HEY_ARRAY && collection->as.array_value != NULL) {
    HeyJsonArray *array = collection->as.array_value;
    if (index >= 0 && (uint64_t)index < (uint64_t)array->count) {
      HeyArrayRepr repr = hey_json_array_repr(array);
      if (repr == HEY_ARRAY_REPR_BOXED) return (int64_t)hey_llvm_value_to_i64(&array->storage.items[(size_t)index]);
      if (repr == HEY_ARRAY_REPR_F64) return (int64_t)array->storage.f64_items[(size_t)index];
    }
  }
#if LONG_MAX < INT64_MAX
  if (index < (int64_t)LONG_MIN || index > (int64_t)LONG_MAX) {
    HeyValue key = hey_i64_to_value(index);
    HeyValue *boxed = hey_llvm_index_read_value(collection, &key);
    hey_value_release(key);
    int64_t out = (int64_t)hey_llvm_value_to_i64(boxed);
    hey_llvm_release_value_ptr(boxed);
    return out;
  }
#endif
  return (int64_t)hey_rt_index_read_index_i64(collection, (long)index);
}

int64_t hey_llvm_array_get_i64(HeyValue *collection, int64_t index) {
  if (__builtin_expect(collection != NULL && ((uintptr_t)collection & 1u) == 0u &&
                       collection->kind == HEY_ARRAY && collection->as.array_value != NULL, 1)) {
    HeyJsonArray *array = collection->as.array_value;
    if (__builtin_expect((uint64_t)index < (uint64_t)array->count &&
                         hey_json_array_repr(array) == HEY_ARRAY_REPR_I64, 1)) {
      return array->storage.i64_items[(size_t)index];
    }
  }
  return hey_llvm_array_get_i64_slow(collection, index);
}

__attribute__((noinline)) static double hey_llvm_array_get_f64_slow(HeyValue *collection, int64_t index) {
  if (collection != NULL && collection->kind == HEY_ARRAY && collection->as.array_value != NULL) {
    HeyJsonArray *array = collection->as.array_value;
    if (index >= 0 && (uint64_t)index < (uint64_t)array->count) {
      HeyArrayRepr repr = hey_json_array_repr(array);
      if (repr == HEY_ARRAY_REPR_I64) return (double)array->storage.i64_items[(size_t)index];
      if (repr == HEY_ARRAY_REPR_BOXED) return hey_rt_value_to_f64(&array->storage.items[(size_t)index]);
    }
  }
#if LONG_MAX < INT64_MAX
  if (index < (int64_t)LONG_MIN || index > (int64_t)LONG_MAX) {
    HeyValue key = hey_i64_to_value(index);
    HeyValue *boxed = hey_llvm_index_read_value(collection, &key);
    hey_value_release(key);
    double out = hey_rt_value_to_f64(boxed);
    hey_llvm_release_value_ptr(boxed);
    return out;
  }
#endif
  return hey_rt_index_read_index_f64(collection, (long)index);
}

double hey_llvm_array_get_f64(HeyValue *collection, int64_t index) {
  if (__builtin_expect(collection != NULL && ((uintptr_t)collection & 1u) == 0u &&
                       collection->kind == HEY_ARRAY && collection->as.array_value != NULL, 1)) {
    HeyJsonArray *array = collection->as.array_value;
    if (__builtin_expect((uint64_t)index < (uint64_t)array->count &&
                         hey_json_array_repr(array) == HEY_ARRAY_REPR_F64, 1)) {
      return array->storage.f64_items[(size_t)index];
    }
  }
  return hey_llvm_array_get_f64_slow(collection, index);
}

__attribute__((noinline)) static int64_t hey_llvm_array_get_bool_slow(HeyValue *collection, int64_t index) {
  HeyValue key = hey_i64_to_value(index);
  HeyValue *boxed = hey_llvm_index_read_value(collection, &key);
  hey_value_release(key);
  int64_t out = hey_llvm_checked_bool_i64(boxed);
  hey_llvm_release_value_ptr(boxed);
  return out;
}

int64_t hey_llvm_array_get_bool(HeyValue *collection, int64_t index) {
  if (__builtin_expect(collection != NULL && ((uintptr_t)collection & 1u) == 0u &&
                       collection->kind == HEY_ARRAY && collection->as.array_value != NULL, 1)) {
    HeyJsonArray *array = collection->as.array_value;
    if (__builtin_expect((uint64_t)index < (uint64_t)array->count, 1)) {
      HeyArrayRepr repr = hey_json_array_repr(array);
      if (__builtin_expect(repr == HEY_ARRAY_REPR_BOOL, 1)) {
        return array->storage.bool_items[(size_t)index] ? 1 : 0;
      }
      if (repr == HEY_ARRAY_REPR_BOXED) {
        HeyValue *elem = &array->storage.items[(size_t)index];
        if (elem->kind == HEY_BOOL) return elem->as.bool_value ? 1 : 0;
      }
    }
  }
  return hey_llvm_array_get_bool_slow(collection, index);
}

HeyValue *hey_llvm_array_set_i64(HeyValue *collection, int64_t index, int64_t value) {
  if (!collection) return hey_llvm_box_value(hey_nil());
  HEY_VALUE_SEMANTICS_VIOLATION_SITE(collection);  /* falsification-site array_set */
  HeyValue receiver = *collection;
  if (__builtin_expect(receiver.kind == HEY_ARRAY, 1)) {
    hey_alloc_count(HEY_SHARD_JSON_PUTS);
    HeyJsonArray *source = receiver.as.array_value;
    if (__builtin_expect(!source || index < 0 || (uint64_t)index >= (uint64_t)source->count, 0)) {
      hey_llvm_list_put_outside();
      return hey_llvm_box_value(hey_nil());
    }
    hey_rc_write_decision(0);
    HeyJsonArray *copy = hey_json_array_clone(source);
    hey_json_array_set_i64(copy, (size_t)index, value);
    return hey_llvm_box_value(hey_json_array_value_take(copy));
  }
  HeyValue key = hey_i64_to_value(index);
  HeyValue val = hey_i64_to_value(value);
  HeyValue *out = hey_llvm_json_put_value(collection, &key, &val);
  hey_value_release(key);
  hey_value_release(val);
  return out;
}

__attribute__((noinline)) static HeyValue *hey_llvm_array_set_i64_take_receiver_slow(HeyValue *collection, int64_t index, int64_t value) {
  if (collection && collection->box_refs > 0u && collection->kind == HEY_ARRAY && collection->as.array_value != NULL) {
    HeyJsonArray *source = collection->as.array_value;
    if (__builtin_expect(!hey_array_fast_bypass &&
                         atomic_load_explicit(&hey_concurrent_user_threads, memory_order_relaxed) == 0 &&
                         hey_json_array_repr(source) == HEY_ARRAY_REPR_I64 &&
                         (uint64_t)index < (uint64_t)source->count, 1)) {
      hey_fast_json_puts++;
      HeyJsonArray *copy = hey_json_array_clone(source);
      copy->storage.i64_items[(size_t)index] = value;
      hey_llvm_release_value_ptr(collection);
      return hey_llvm_box_value(hey_json_array_value_take(copy));
    }
  }
  if (!collection || collection->box_refs || collection->kind != HEY_ARRAY) {
    HeyValue *result = hey_llvm_array_set_i64(collection, index, value);
    hey_llvm_release_value_ptr(collection);
    return result;
  }
  hey_box_assert_sole(collection, __func__);
  hey_alloc_count(HEY_SHARD_JSON_PUTS);
  HeyJsonArray *source = collection->as.array_value;
  if (__builtin_expect(!source || index < 0 || (uint64_t)index >= (uint64_t)source->count, 0)) {
    hey_llvm_list_put_outside();
    hey_llvm_release_value_ptr(collection);
    return hey_llvm_box_value(hey_nil());
  }
  if (__builtin_expect(hey_rc_write_decision(hey_rc_array_is_unique(source)), 1)) {
    hey_json_array_set_i64(source, (size_t)index, value);
    return collection;
  }
  HeyJsonArray *copy = hey_json_array_clone(source);
  hey_json_array_release(source);
  collection->as.array_value = copy;
  hey_json_array_set_i64(copy, (size_t)index, value);
  return collection;
}

HeyValue *hey_llvm_array_set_i64_take_receiver(HeyValue *collection, int64_t index, int64_t value) {
  if (__builtin_expect(!hey_array_fast_bypass &&
                       atomic_load_explicit(&hey_concurrent_user_threads, memory_order_relaxed) == 0 &&
                       collection != NULL && ((uintptr_t)collection & 1u) == 0u &&
                       collection->box_refs == 0 && collection->kind == HEY_ARRAY &&
                       collection->as.array_value != NULL, 1)) {
    HeyJsonArray *arr = collection->as.array_value;
    if (__builtin_expect(hey_rc_count_is_unique((size_t)arr->refs) && (uint64_t)index < (uint64_t)arr->count &&
                         hey_json_array_repr(arr) == HEY_ARRAY_REPR_I64, 1)) {
      hey_fast_json_puts++;
      arr->storage.i64_items[(size_t)index] = value;
      return collection;
    }
  }
  return hey_llvm_array_set_i64_take_receiver_slow(collection, index, value);
}

HeyValue *hey_llvm_array_set_f64(HeyValue *collection, int64_t index, double value) {
  if (!collection) return hey_llvm_box_value(hey_nil());
  HEY_VALUE_SEMANTICS_VIOLATION_SITE(collection);  /* falsification-site array_set */
  HeyValue receiver = *collection;
  if (__builtin_expect(receiver.kind == HEY_ARRAY, 1)) {
    hey_alloc_count(HEY_SHARD_JSON_PUTS);
    HeyJsonArray *source = receiver.as.array_value;
    if (__builtin_expect(!source || index < 0 || (uint64_t)index >= (uint64_t)source->count, 0)) {
      hey_llvm_list_put_outside();
      return hey_llvm_box_value(hey_nil());
    }
    if (__builtin_expect(!isfinite(value), 0)) {
      hey_llvm_fail_float_not_finite();
      return hey_llvm_box_value(hey_nil());
    }
    HeyValue cloned = hey_value_clone(receiver);
    int inplace = 0;
    HeyJsonArray *copy = hey_json_array_for_write(cloned, &inplace);
    if (!inplace) hey_value_release(cloned);
    hey_json_array_set_f64_finite(copy, (size_t)index, value);
    return hey_llvm_box_value(hey_json_array_value_take(copy));
  }
  HeyValue val = hey_float(value);
  HeyValue key = hey_i64_to_value(index);
  HeyValue *out = hey_llvm_json_put_value(collection, &key, &val);
  hey_value_release(key);
  hey_value_release(val);
  return out;
}

__attribute__((noinline)) static HeyValue *hey_llvm_array_set_f64_take_receiver_slow(HeyValue *collection, int64_t index, double value) {
  if (!collection || collection->box_refs || collection->kind != HEY_ARRAY) {
    HeyValue *result = hey_llvm_array_set_f64(collection, index, value);
    hey_llvm_release_value_ptr(collection);
    return result;
  }
  hey_box_assert_sole(collection, __func__);
  hey_alloc_count(HEY_SHARD_JSON_PUTS);
  HeyJsonArray *source = collection->as.array_value;
  if (__builtin_expect(!source || index < 0 || (uint64_t)index >= (uint64_t)source->count, 0)) {
    hey_llvm_list_put_outside();
    hey_llvm_release_value_ptr(collection);
    return hey_llvm_box_value(hey_nil());
  }
  if (__builtin_expect(!isfinite(value), 0)) {
    hey_llvm_fail_float_not_finite();
    hey_llvm_release_value_ptr(collection);
    return hey_llvm_box_value(hey_nil());
  }
  if (__builtin_expect(hey_rc_write_decision(hey_rc_array_is_unique(source)), 1)) {
    hey_json_array_set_f64_finite(source, (size_t)index, value);
    return collection;
  }
  HeyJsonArray *copy = hey_json_array_clone(source);
  hey_json_array_release(source);
  collection->as.array_value = copy;
  hey_json_array_set_f64_finite(copy, (size_t)index, value);
  return collection;
}

HeyValue *hey_llvm_array_set_f64_take_receiver(HeyValue *collection, int64_t index, double value) {
  if (__builtin_expect(!hey_array_fast_bypass &&
                       atomic_load_explicit(&hey_concurrent_user_threads, memory_order_relaxed) == 0 &&
                       isfinite(value) &&
                       collection != NULL && ((uintptr_t)collection & 1u) == 0u &&
                       collection->box_refs == 0 && collection->kind == HEY_ARRAY &&
                       collection->as.array_value != NULL, 1)) {
    HeyJsonArray *arr = collection->as.array_value;
    if (__builtin_expect(hey_rc_count_is_unique((size_t)arr->refs) && (uint64_t)index < (uint64_t)arr->count &&
                         hey_json_array_repr(arr) == HEY_ARRAY_REPR_F64, 1)) {
      hey_fast_json_puts++;
      arr->storage.f64_items[(size_t)index] = value;
      return collection;
    }
  }
  return hey_llvm_array_set_f64_take_receiver_slow(collection, index, value);
}

HeyValue *hey_llvm_array_set_bool(HeyValue *collection, int64_t index, int64_t value) {
  if (!collection) return hey_llvm_box_value(hey_nil());
  HEY_VALUE_SEMANTICS_VIOLATION_SITE(collection);  /* falsification-site array_set */
  HeyValue receiver = *collection;
  if (__builtin_expect(receiver.kind == HEY_ARRAY, 1)) {
    hey_alloc_count(HEY_SHARD_JSON_PUTS);
    HeyJsonArray *source = receiver.as.array_value;
    if (__builtin_expect(!source || index < 0 || (uint64_t)index >= (uint64_t)source->count, 0)) {
      hey_llvm_list_put_outside();
      return hey_llvm_box_value(hey_nil());
    }
    HeyValue cloned = hey_value_clone(receiver);
    int inplace = 0;
    HeyJsonArray *copy = hey_json_array_for_write(cloned, &inplace);
    if (!inplace) hey_value_release(cloned);
    hey_json_array_set_take(copy, (size_t)index, hey_bool(value != 0));
    return hey_llvm_box_value(hey_json_array_value_take(copy));
  }
  HeyValue key = hey_i64_to_value(index);
  HeyValue val = hey_bool(value != 0);
  HeyValue *out = hey_llvm_json_put_value(collection, &key, &val);
  hey_value_release(key);
  return out;
}

__attribute__((noinline)) static HeyValue *hey_llvm_array_set_bool_take_receiver_slow(HeyValue *collection, int64_t index, int64_t value) {
  if (!collection || collection->box_refs || collection->kind != HEY_ARRAY) {
    HeyValue *result = hey_llvm_array_set_bool(collection, index, value);
    hey_llvm_release_value_ptr(collection);
    return result;
  }
  hey_box_assert_sole(collection, __func__);
  hey_alloc_count(HEY_SHARD_JSON_PUTS);
  HeyJsonArray *source = collection->as.array_value;
  if (__builtin_expect(!source || index < 0 || (uint64_t)index >= (uint64_t)source->count, 0)) {
    hey_llvm_list_put_outside();
    hey_llvm_release_value_ptr(collection);
    return hey_llvm_box_value(hey_nil());
  }
  if (__builtin_expect(hey_rc_write_decision(hey_rc_array_is_unique(source)), 1)) {
    hey_json_array_set_take(source, (size_t)index, hey_bool(value != 0));
    return collection;
  }
  HeyJsonArray *copy = hey_json_array_clone(source);
  hey_json_array_release(source);
  collection->as.array_value = copy;
  hey_json_array_set_take(copy, (size_t)index, hey_bool(value != 0));
  return collection;
}

HeyValue *hey_llvm_array_set_bool_take_receiver(HeyValue *collection, int64_t index, int64_t value) {
  if (__builtin_expect(!hey_array_fast_bypass &&
                       atomic_load_explicit(&hey_concurrent_user_threads, memory_order_relaxed) == 0 &&
                       collection != NULL && ((uintptr_t)collection & 1u) == 0u &&
                       collection->box_refs == 0 && collection->kind == HEY_ARRAY &&
                       collection->as.array_value != NULL, 1)) {
    HeyJsonArray *arr = collection->as.array_value;
    if (__builtin_expect(hey_rc_count_is_unique((size_t)arr->refs) && (uint64_t)index < (uint64_t)arr->count, 1)) {
      HeyArrayRepr repr = hey_json_array_repr(arr);
      if (__builtin_expect(repr == HEY_ARRAY_REPR_BOOL, 1)) {
        hey_fast_json_puts++;
        arr->storage.bool_items[(size_t)index] = value ? 1u : 0u;
        return collection;
      }
      if (repr == HEY_ARRAY_REPR_BOXED) {
        HeyValue *elem = &arr->storage.items[(size_t)index];
        if (elem->kind == HEY_BOOL || elem->kind == HEY_NIL ||
            elem->kind == HEY_INT || elem->kind == HEY_FLOAT) {
          hey_fast_json_puts++;
          elem->kind = HEY_BOOL;
          elem->as.bool_value = (value != 0);
          return collection;
        }
      }
    }
  }
  return hey_llvm_array_set_bool_take_receiver_slow(collection, index, value);
}

HeyValue *hey_llvm_array_push_i64(HeyValue *collection, int64_t value) {
  if (!collection) return hey_llvm_box_value(hey_nil());
  HEY_VALUE_SEMANTICS_VIOLATION_SITE(collection);  /* falsification-site array_push */
  if (__builtin_expect(collection->kind == HEY_ARRAY, 1)) {
    HeyValue cloned = hey_value_clone(*collection);
    if (!cloned.as.array_value) cloned.as.array_value = hey_json_array_new();
    cloned = hey_rc_cow_unshare_array(cloned);
    hey_json_array_append_i64(cloned.as.array_value, value);
    return hey_llvm_box_value(cloned);
  }
  return hey_llvm_box_value(hey_json_push(hey_value_clone(*collection), hey_i64_to_value(value)));
}

__attribute__((noinline)) static HeyValue *hey_llvm_array_push_i64_owned_slow(HeyValue *collection, int64_t value) {
  if (!collection || collection->box_refs) {
    HeyValue *result = hey_llvm_array_push_i64(collection, value);
    hey_llvm_release_value_ptr(collection);
    return result;
  }
  hey_box_assert_sole(collection, __func__);
  if (__builtin_expect(collection->kind == HEY_ARRAY, 1)) {
    if (!collection->as.array_value) collection->as.array_value = hey_json_array_new();
    HeyJsonArray *arr = collection->as.array_value;
    if (__builtin_expect(hey_rc_write_decision(hey_rc_array_is_unique(arr)), 1)) {
      hey_json_array_append_i64(arr, value);
      return collection;
    }
    HeyJsonArray *copy = hey_json_array_clone(arr);
    hey_json_array_release(arr);
    collection->as.array_value = copy;
    hey_json_array_append_i64(copy, value);
    return collection;
  }
  HeyValue incoming = *collection;
  hey_box_store(collection, hey_nil());
  hey_box_store(collection, hey_json_push(incoming, hey_i64_to_value(value)));
  return collection;
}

HeyValue *hey_llvm_array_push_i64_owned(HeyValue *collection, int64_t value) {
  if (__builtin_expect(!hey_array_fast_bypass &&
                       atomic_load_explicit(&hey_concurrent_user_threads, memory_order_relaxed) == 0 &&
                       collection != NULL && ((uintptr_t)collection & 1u) == 0u &&
                       collection->box_refs == 0 && collection->kind == HEY_ARRAY &&
                       collection->as.array_value != NULL, 1)) {
    HeyJsonArray *arr = collection->as.array_value;
    if (__builtin_expect(hey_rc_count_is_unique((size_t)arr->refs) && hey_json_array_repr(arr) == HEY_ARRAY_REPR_I64 &&
                         arr->storage.i64_items != NULL && arr->count < hey_json_array_capacity(arr), 1)) {
      hey_fast_array_appends++;
      arr->storage.i64_items[arr->count++] = value;
      return collection;
    }
  }
  return hey_llvm_array_push_i64_owned_slow(collection, value);
}

HeyValue *hey_llvm_array_push_i64_take_receiver(HeyValue *collection, int64_t value) {
  if (!collection || collection->box_refs) {
    HeyValue *result = hey_llvm_array_push_i64(collection, value);
    hey_llvm_release_value_ptr(collection);
    return result;
  }
  return hey_llvm_array_push_i64_owned(collection, value);
}

HeyValue *hey_llvm_array_push_str(HeyValue *collection, const HeyStr *value) {
  if (!collection || !value) return hey_llvm_box_value(hey_nil());
  HEY_VALUE_SEMANTICS_VIOLATION_SITE(collection);
  HeyValue sv = {0};
  hey_value_set_str_consume(&sv, hey_str_to_owned(value));
  if (__builtin_expect(collection->kind == HEY_ARRAY, 1)) {
    HeyValue cloned = hey_value_clone(*collection);
    if (!cloned.as.array_value) cloned.as.array_value = hey_json_array_new();
    cloned = hey_rc_cow_unshare_array(cloned);
    hey_json_array_append_take(cloned.as.array_value, sv);
    return hey_llvm_box_value(cloned);
  }
  return hey_llvm_box_value(hey_json_push(hey_value_clone(*collection), sv));
}

__attribute__((noinline)) static HeyValue *hey_llvm_array_push_str_owned_slow(HeyValue *collection, const HeyStr *value) {
  if (!collection || !value || collection->box_refs) {
    HeyValue *result = hey_llvm_array_push_str(collection, value);
    hey_llvm_release_value_ptr(collection);
    return result;
  }
  hey_box_assert_sole(collection, __func__);
  HeyValue sv = {0};
  hey_value_set_str_consume(&sv, hey_str_to_owned(value));
  if (__builtin_expect(collection->kind == HEY_ARRAY, 1)) {
    if (!collection->as.array_value) collection->as.array_value = hey_json_array_new();
    HeyJsonArray *arr = collection->as.array_value;
    if (__builtin_expect(hey_rc_write_decision(hey_rc_array_is_unique(arr)), 1)) {
      hey_json_array_append_take(arr, sv);
      return collection;
    }
    HeyJsonArray *copy = hey_json_array_clone(arr);
    hey_json_array_release(arr);
    collection->as.array_value = copy;
    hey_json_array_append_take(copy, sv);
    return collection;
  }
  HeyValue incoming = *collection;
  hey_box_store(collection, hey_nil());
  hey_box_store(collection, hey_json_push(incoming, sv));
  return collection;
}

HeyValue *hey_llvm_array_push_str_owned(HeyValue *collection, const HeyStr *value) {
  if (__builtin_expect(!hey_array_fast_bypass &&
                       atomic_load_explicit(&hey_concurrent_user_threads, memory_order_relaxed) == 0 &&
                       collection != NULL && value != NULL && ((uintptr_t)collection & 1u) == 0u &&
                       collection->box_refs == 0 && collection->kind == HEY_ARRAY &&
                       collection->as.array_value != NULL, 1)) {
    HeyJsonArray *arr = collection->as.array_value;
    if (__builtin_expect(hey_rc_count_is_unique((size_t)arr->refs) && hey_json_array_repr(arr) == HEY_ARRAY_REPR_BOXED &&
                         arr->storage.items != NULL && arr->count < hey_json_array_capacity(arr), 1)) {
      HeyValue sv = {0};
      hey_value_set_str_consume(&sv, hey_str_to_owned(value));
      hey_fast_array_appends++;
      arr->storage.items[arr->count++] = sv;
      return collection;
    }
  }
  return hey_llvm_array_push_str_owned_slow(collection, value);
}

HeyValue *hey_llvm_array_push_str_take_receiver(HeyValue *collection, const HeyStr *value) {
  if (!collection || !value || collection->box_refs) {
    HeyValue *result = hey_llvm_array_push_str(collection, value);
    hey_llvm_release_value_ptr(collection);
    return result;
  }
  return hey_llvm_array_push_str_owned(collection, value);
}

int64_t hey_llvm_value_equal_str_i64(HeyValue *left, const HeyStr *right) {
  if (__builtin_expect(!left || !right || left->kind != HEY_STRING, 0)) return 0;
  HeyStr ls = hey_value_to_heystr_borrowed(left);
  return hey_str_eq(&ls, right) ? 1 : 0;
}

int64_t hey_llvm_value_not_equal_str_i64(HeyValue *left, const HeyStr *right) {
  return hey_llvm_value_equal_str_i64(left, right) ? 0 : 1;
}

HeyValue *hey_llvm_array_push_f64(HeyValue *collection, double value) {
  if (!collection) return hey_llvm_box_value(hey_nil());
  HEY_VALUE_SEMANTICS_VIOLATION_SITE(collection);  /* falsification-site array_push */
  if (__builtin_expect(!isfinite(value), 0)) {
    hey_llvm_fail_float_not_finite();
    return hey_llvm_box_value(hey_nil());
  }
  if (__builtin_expect(collection->kind == HEY_ARRAY, 1)) {
    HeyValue cloned = hey_value_clone(*collection);
    if (!cloned.as.array_value) cloned.as.array_value = hey_json_array_new();
    cloned = hey_rc_cow_unshare_array(cloned);
    hey_json_array_append_f64_finite(cloned.as.array_value, value);
    return hey_llvm_box_value(cloned);
  }
  return hey_llvm_box_value(hey_json_push(hey_value_clone(*collection), hey_f64_to_value_unchecked(value)));
}

__attribute__((noinline)) static HeyValue *hey_llvm_array_push_f64_owned_slow(HeyValue *collection, double value) {
  if (!collection || collection->box_refs) {
    HeyValue *result = hey_llvm_array_push_f64(collection, value);
    hey_llvm_release_value_ptr(collection);
    return result;
  }
  hey_box_assert_sole(collection, __func__);
  if (__builtin_expect(!isfinite(value), 0)) {
    hey_llvm_fail_float_not_finite();
    hey_value_release(*collection);
    hey_box_store(collection, hey_nil());
    return collection;
  }
  if (__builtin_expect(collection->kind == HEY_ARRAY, 1)) {
    if (!collection->as.array_value) collection->as.array_value = hey_json_array_new();
    HeyJsonArray *arr = collection->as.array_value;
    if (__builtin_expect(hey_rc_write_decision(hey_rc_array_is_unique(arr)), 1)) {
      hey_json_array_append_f64_finite(arr, value);
      return collection;
    }
    HeyJsonArray *copy = hey_json_array_clone(arr);
    hey_json_array_release(arr);
    collection->as.array_value = copy;
    hey_json_array_append_f64_finite(copy, value);
    return collection;
  }
  HeyValue incoming = *collection;
  hey_box_store(collection, hey_nil());
  hey_box_store(collection, hey_json_push(incoming, hey_f64_to_value_unchecked(value)));
  return collection;
}

HeyValue *hey_llvm_array_push_f64_owned(HeyValue *collection, double value) {
  if (__builtin_expect(!hey_array_fast_bypass &&
                       atomic_load_explicit(&hey_concurrent_user_threads, memory_order_relaxed) == 0 &&
                       isfinite(value) &&
                       collection != NULL && ((uintptr_t)collection & 1u) == 0u &&
                       collection->box_refs == 0 && collection->kind == HEY_ARRAY &&
                       collection->as.array_value != NULL, 1)) {
    HeyJsonArray *arr = collection->as.array_value;
    if (__builtin_expect(hey_rc_count_is_unique((size_t)arr->refs) && hey_json_array_repr(arr) == HEY_ARRAY_REPR_F64 &&
                         arr->storage.f64_items != NULL && arr->count < hey_json_array_capacity(arr), 1)) {
      hey_fast_array_appends++;
      arr->storage.f64_items[arr->count++] = value;
      return collection;
    }
  }
  return hey_llvm_array_push_f64_owned_slow(collection, value);
}

HeyValue *hey_llvm_array_push_f64_take_receiver(HeyValue *collection, double value) {
  if (!collection || collection->box_refs) {
    HeyValue *result = hey_llvm_array_push_f64(collection, value);
    hey_llvm_release_value_ptr(collection);
    return result;
  }
  if (__builtin_expect(!isfinite(value), 0)) {
    hey_llvm_fail_float_not_finite();
    hey_llvm_release_value_ptr(collection);
    return hey_llvm_box_value(hey_nil());
  }
  return hey_llvm_array_push_f64_owned(collection, value);
}

HeyValue *hey_llvm_array_push_bool(HeyValue *collection, int64_t value) {
  if (!collection) return hey_llvm_box_value(hey_nil());
  HEY_VALUE_SEMANTICS_VIOLATION_SITE(collection);  /* falsification-site array_push */
  HeyValue bv = hey_bool(value != 0);
  if (__builtin_expect(collection->kind == HEY_ARRAY, 1)) {
    HeyValue cloned = hey_value_clone(*collection);
    if (!cloned.as.array_value) cloned.as.array_value = hey_json_array_new();
    cloned = hey_rc_cow_unshare_array(cloned);
    hey_json_array_append_take(cloned.as.array_value, bv);
    return hey_llvm_box_value(cloned);
  }
  return hey_llvm_box_value(hey_json_push(hey_value_clone(*collection), bv));
}

__attribute__((noinline)) static HeyValue *hey_llvm_array_push_bool_owned_slow(HeyValue *collection, int64_t value) {
  if (!collection || collection->box_refs) {
    HeyValue *result = hey_llvm_array_push_bool(collection, value);
    hey_llvm_release_value_ptr(collection);
    return result;
  }
  hey_box_assert_sole(collection, __func__);
  HeyValue bv = hey_bool(value != 0);
  if (__builtin_expect(collection->kind == HEY_ARRAY, 1)) {
    if (!collection->as.array_value) collection->as.array_value = hey_json_array_new();
    HeyJsonArray *arr = collection->as.array_value;
    if (__builtin_expect(hey_rc_write_decision(hey_rc_array_is_unique(arr)), 1)) {
      hey_json_array_append_take(arr, bv);
      return collection;
    }
    HeyJsonArray *copy = hey_json_array_clone(arr);
    hey_json_array_release(arr);
    collection->as.array_value = copy;
    hey_json_array_append_take(copy, bv);
    return collection;
  }
  HeyValue incoming = *collection;
  hey_box_store(collection, hey_nil());
  hey_box_store(collection, hey_json_push(incoming, bv));
  return collection;
}

HeyValue *hey_llvm_array_push_bool_owned(HeyValue *collection, int64_t value) {
  if (__builtin_expect(!hey_array_fast_bypass &&
                       atomic_load_explicit(&hey_concurrent_user_threads, memory_order_relaxed) == 0 &&
                       collection != NULL && ((uintptr_t)collection & 1u) == 0u &&
                       collection->box_refs == 0 && collection->kind == HEY_ARRAY &&
                       collection->as.array_value != NULL, 1)) {
    HeyJsonArray *arr = collection->as.array_value;
    if (__builtin_expect(hey_rc_count_is_unique((size_t)arr->refs) && hey_json_array_repr(arr) == HEY_ARRAY_REPR_BOOL &&
                         arr->storage.bool_items != NULL && arr->count < hey_json_array_capacity(arr), 1)) {
      hey_fast_array_appends++;
      arr->storage.bool_items[arr->count++] = value ? 1u : 0u;
      return collection;
    }
  }
  return hey_llvm_array_push_bool_owned_slow(collection, value);
}

HeyValue *hey_llvm_array_push_bool_take_receiver(HeyValue *collection, int64_t value) {
  if (!collection || collection->box_refs) {
    HeyValue *result = hey_llvm_array_push_bool(collection, value);
    hey_llvm_release_value_ptr(collection);
    return result;
  }
  return hey_llvm_array_push_bool_owned(collection, value);
}

/* Track C2: persistent owned-HeyString self-append accumulator (Phase 2).
   For a compiler-LICENSED unique self-append accumulator (`let s=''`, every
   reassignment `set s = s + piece`, name-safe), the emitter holds a persistent
   owned HeyString box in the slot and lowers `set s = s + piece` here instead of
   through hey_llvm_concat_string. Mirrors the json_push_*_owned discipline EXACTLY:
   hey_add CONSUMES its left operand `*s` and -- for a sole-owned full-window
   HEY_STRING -- repurposes that backing IN PLACE via the geometric fast path
   (`if (left.kind == HEY_STRING && right.kind == HEY_STRING) {`, in hey_add in hey_rt_bigint.c). hey_box_store overwrites *s WITHOUT releasing the old value
   (already consumed by hey_add) and PRESERVES box_refs, so there is no double-free
   and no UAF. The box is freed exactly once at scope end (epilogue), never here. */

/* HeyValue-piece overload: the piece is a boxed str value the caller still owns,
   so clone it (borrow) before feeding hey_add, which consumes what we hand it. */

HeyValue *hey_llvm_json_delete_value(HeyValue *collection, HeyValue *key) {
  if (!collection || !key) return hey_llvm_box_value(hey_nil());
  HEY_VALUE_SEMANTICS_VIOLATION_SITE(collection);  /* falsification-site delete */
  return hey_llvm_box_value(hey_json_delete(hey_value_clone(*collection), hey_value_clone(*key)));
}

/* hey_llvm_says/print/warn_value live in hey_rt_errors.c (rt_core);
 * hey_llvm_crypto_* lives in pal_crypto.c; hey_llvm_net_* live in pal_net_tls.c. */

HEY_RT_INTERNAL HeyValue hey_io_target_value(const char *kind, HeyValue a, HeyValue b) {
  HeyJsonObject *object = hey_json_object_new();
  hey_json_object_set_take(object, "io", hey_string(kind));
  if (strcmp(kind, "file") == 0) {
    hey_json_object_set_take(object, "path", hey_value_clone(a));
    hey_json_object_set_take(object, "mode", b.kind == HEY_NIL ? hey_string("r") : hey_value_clone(b));
  } else if (strcmp(kind, "pipe") == 0) {
    hey_json_object_set_take(object, "command", hey_value_clone(a));
    hey_json_object_set_take(object, "mode", b.kind == HEY_NIL ? hey_string("r") : hey_value_clone(b));
  } else if (strcmp(kind, "socket") == 0) {
    hey_json_object_set_take(object, "host", hey_value_clone(a));
    hey_json_object_set_take(object, "port", hey_value_clone(b));
  } else if (strcmp(kind, "buffer") == 0) {
    hey_json_object_set_take(object, "contents", hey_string(""));
  }
  return hey_json_value_take(object);
}

HeyValue *hey_llvm_to_s_borrowed_value(HeyValue *value) {
  /* The semantic builtin consumes its payload. Clone the borrowed caller's
   * payload first, then put its owned result in an independent owning box. */
  return hey_llvm_box_value(hey_to_s_builtin(value ? hey_value_clone(*value) : hey_nil()));
}

HeyStr hey_llvm_to_s_value_string(HeyValue *value) {
  if (!value) return hey_str_from_bytes("nil", 3u);
  if (value->kind == HEY_STRING) {
    return hey_value_to_heystr_owned(value);
  }
  if (value->kind == HEY_INT) {
    char buf[32];
    long v = value->as.int_value;
    char *p = buf + sizeof(buf);
    uint64_t uv = (v < 0) ? (uint64_t)(-(v + 1)) + 1u : (uint64_t)v;
    do {
      *--p = (char)('0' + (uv % 10u));
      uv /= 10u;
    } while (uv != 0u);
    if (v < 0) *--p = '-';
    return hey_str_from_bytes(p, (size_t)((buf + sizeof(buf)) - p));
  }
  if (value->kind == HEY_BOOL) {
    return value->as.bool_value ? hey_str_from_bytes("true", 4u) : hey_str_from_bytes("false", 5u);
  }
  if (value->kind == HEY_NIL) {
    return hey_str_from_bytes("nil", 3u);
  }
  /* The semantic conversion consumes its input and returns an owning String.
   * Clone the borrowed payload, then move that result credit into the value ABI. */
  HeyValue converted = hey_to_s_builtin(hey_value_clone(*value));
  HeyStr out = hey_value_to_heystr_owned(&converted);
  hey_value_release(converted);
  return out;
}

/* The semantic two-argument conversion consumes both inputs. This physical
 * entry borrows both caller carriers, so the shared validator receives clones
 * and observes the base's original tag before any numeric conversion. */
long hey_llvm_value_to_i_boxed_base64(HeyValue *value, HeyValue *base) {
  HeyValue converted = hey_to_i_base_builtin(value ? hey_value_clone(*value) : hey_nil(),
                                            base ? hey_value_clone(*base) : hey_nil());
  long result = converted.kind == HEY_INT ? converted.as.int_value : 0;
  hey_value_release(converted);
  return result;
}

long hey_llvm_value_to_i_base64(HeyValue *value, long base) {
  if (base != 0 && (base < 2 || base > 36)) {
    hey_runtime_error("to_i base must be 0 or an integer between 2 and 36");
    return 0;
  }
  if (!value) return 0;
  HeyValue viewed = *value;
  if (viewed.kind != HEY_STRING) {
    hey_runtime_error("to_i with a base expects a string");
    return 0;
  }
  return hey_text_to_i64_strict(hey_string_value_data(&viewed), hey_string_value_length(&viewed), (int)base);
}

HeyValue *hey_llvm_int_cast_borrowed_value(HeyValue *value) {
  return hey_llvm_box_value(hey_to_i_builtin(value ? hey_value_clone(*value) : hey_nil()));
}

HeyValue *hey_llvm_int_cast_base_borrowed_value(HeyValue *value, HeyValue *base) {
  return hey_llvm_box_value(hey_to_i_base_builtin(value ? hey_value_clone(*value) : hey_nil(),
                                                  base ? hey_value_clone(*base) : hey_nil()));
}

int64_t hey_llvm_str_to_i64(const HeyStr *text) {
  if (!text) return 0;
  return (int64_t)hey_text_to_i64_strict(hey_str_data(text), hey_str_length(text), 10);
}

int64_t hey_llvm_str_to_i_base_i64(const HeyStr *text, int64_t base) {
  if (base != 0 && (base < 2 || base > 36)) {
    hey_runtime_error("to_i base must be 0 or an integer between 2 and 36");
    return 0;
  }
  if (!text) return 0;
  return (int64_t)hey_text_to_i64_strict(hey_str_data(text), hey_str_length(text), (int)base);
}

HeyValue *hey_llvm_str_to_mi(const HeyStr *text) {
  if (!text) return hey_mi_encode_inline(0);
  return hey_value_to_mi_consume(hey_text_to_int_strict(hey_str_data(text), hey_str_length(text), 10));
}

HeyValue *hey_llvm_str_to_i_base_mi(const HeyStr *text, int64_t base) {
  if (base != 0 && (base < 2 || base > 36)) {
    hey_runtime_error("to_i base must be 0 or an integer between 2 and 36");
    return hey_mi_encode_inline(0);
  }
  if (!text) return hey_mi_encode_inline(0);
  return hey_value_to_mi_consume(hey_text_to_int_strict(hey_str_data(text), hey_str_length(text), (int)base));
}

HeyValue *hey_llvm_int_cast_mi(HeyValue *value) {
  if (!value) return hey_mi_encode_inline(0);
  if (value->kind == HEY_INT) {
    int64_t v = (int64_t)value->as.int_value;
    if (__builtin_expect(hey_i64_fits_mi(v), 1)) return hey_mi_encode_inline(v);
    return hey_value_to_mi_consume(hey_int(value->as.int_value));
  }
  if (value->kind == HEY_BOOL) return hey_mi_encode_inline(value->as.bool_value ? 1 : 0);
  if (value->kind == HEY_STRING) {
    return hey_value_to_mi_consume(hey_text_to_int_strict(hey_string_value_data(value), hey_string_value_length(value), 10));
  }
  if (value->kind == HEY_FLOAT) {
    return hey_value_to_mi_consume(hey_int_from_double_trunc(value->as.float_value));
  }
  return hey_value_to_mi_consume(hey_to_i_builtin(hey_value_clone(*value)));
}

HeyValue *hey_llvm_int_cast_base_i64_mi(HeyValue *value, int64_t base) {
  if (base != 0 && (base < 2 || base > 36)) {
    hey_runtime_error("to_i base must be 0 or an integer between 2 and 36");
    return hey_mi_encode_inline(0);
  }
  if (!value) return hey_mi_encode_inline(0);
  if (value->kind != HEY_STRING) {
    hey_runtime_error("to_i with a base expects a string");
    return hey_mi_encode_inline(0);
  }
  return hey_value_to_mi_consume(hey_text_to_int_strict(hey_string_value_data(value), hey_string_value_length(value), (int)base));
}

HeyValue *hey_llvm_int_cast_base_mi(HeyValue *value, HeyValue *base) {
  return hey_value_to_mi_consume(hey_to_i_base_builtin(value ? hey_value_clone(*value) : hey_nil(),
                                                       base ? hey_value_clone(*base) : hey_nil()));
}

HEY_RT_INTERNAL void hey_value_prepare_global_share(HeyValue *value) {
  if (!value || ((uintptr_t)value & 1u) != 0u) return;
  if (value->kind == HEY_STRING) {
    if (hey_value_str_is_owned_sds(value)) {
      hey_string_backing_mark_shared(hey_sds_header(hey_string_value_data(value)));
    }
    return;
  }
  if (value->kind == HEY_JSON && value->as.json_value) {
    HeyJsonObject *obj = value->as.json_value;
    uint32_t refs = __atomic_load_n(&obj->refs, __ATOMIC_ACQUIRE);
    if (refs >= HEY_IMMORTAL_REFS32 || (refs & HEY_RC_SHARED_ATOMIC_BIT32) != 0u) return;
    if (hey_json_object_is_flat(obj)) {
      const HeyFlatRecordDesc *desc = hey_json_flat_desc(obj);
      if (!obj->shape_id) {
        obj->shape_id = hey_shaped_keys_shape_id(desc->keys, obj->count);
      }
      if ((desc->flags & 1u) != 0u) {
        for (uint32_t i = 0; i < obj->count; i++) {
          if (desc->slot_kinds[i] == HEY_FLAT_SLOT_VALUE) {
            HeyValue *child = (HeyValue *)(void *)((unsigned char *)obj + desc->offsets[i]);
            if (child->kind == HEY_JSON || child->kind == HEY_ARRAY || child->kind == HEY_STRING ||
                child->kind == HEY_CALLABLE || child->kind == HEY_ACTOR_DEFINITION) {
              hey_value_prepare_global_share(child);
            }
          }
        }
      }
    } else if (!hey_json_object_is_shaped(obj)) {
      if (!obj->index && obj->count >= HEY_JSON_INDEX_THRESHOLD) hey_json_index_build(obj);
      if (!obj->shape_id) hey_json_object_refresh_shape(obj);
      for (uint32_t i = 0; i < obj->count; i++) {
        if (!obj->keys_borrowed && obj->entries[i].key) {
          hey_string_backing_mark_shared(hey_sds_header(obj->entries[i].key));
        }
        HeyValue *child = &obj->entries[i].value;
        if (child->kind == HEY_JSON || child->kind == HEY_ARRAY || child->kind == HEY_STRING ||
            child->kind == HEY_CALLABLE || child->kind == HEY_ACTOR_DEFINITION) {
          hey_value_prepare_global_share(child);
        }
      }
    } else {
      if (!obj->shape_id) {
        obj->shape_id = hey_shaped_keys_shape_id(hey_json_shaped_keys(obj), obj->count);
      }
      HeyValue *vals = hey_json_shaped_values(obj);
      for (uint32_t i = 0; i < obj->count; i++) {
        if (vals[i].kind == HEY_JSON || vals[i].kind == HEY_ARRAY || vals[i].kind == HEY_STRING ||
            vals[i].kind == HEY_CALLABLE || vals[i].kind == HEY_ACTOR_DEFINITION) {
          hey_value_prepare_global_share(&vals[i]);
        }
      }
    }
    __atomic_fetch_or(&obj->refs, HEY_RC_SHARED_ATOMIC_BIT32, __ATOMIC_RELEASE);
  } else if (value->kind == HEY_ARRAY && value->as.array_value) {
    HeyJsonArray *arr = value->as.array_value;
    size_t refs = __atomic_load_n(&arr->refs, __ATOMIC_ACQUIRE);
    if (refs >= HEY_IMMORTAL_REFS_SZ || (refs & HEY_RC_SHARED_ATOMIC_BIT_SZ) != 0u) return;
    HeyArrayRepr arr_repr = hey_json_array_repr(arr);
    if (arr_repr == HEY_ARRAY_REPR_RECORD && arr->storage.rec_buf) {
      /* P0-B1: materialize before setting HEY_RC_SHARED_ATOMIC_BIT_SZ so concurrent borrow-reads
       * never widen in place and every element object receives atomic RC. */
      hey_json_array_ensure_boxed(arr);
      arr_repr = hey_json_array_repr(arr);
    }
    if (arr_repr == HEY_ARRAY_REPR_BOXED && arr->storage.items) {
      for (size_t i = 0; i < arr->count; i++) {
        HeyValue *elem = &arr->storage.items[i];
        if (elem->kind == HEY_JSON || elem->kind == HEY_ARRAY || elem->kind == HEY_STRING ||
            elem->kind == HEY_CALLABLE || elem->kind == HEY_ACTOR_DEFINITION) {
          hey_value_prepare_global_share(elem);
        }
      }
    }
    __atomic_fetch_or(&arr->refs, HEY_RC_SHARED_ATOMIC_BIT_SZ, __ATOMIC_RELEASE);
  } else if ((value->kind == HEY_CALLABLE || value->kind == HEY_ACTOR_DEFINITION) && value->as.callable_value) {
    hey_value_prepare_global_share(&value->as.callable_value->environment);
  }
}

HeyValue *hey_llvm_bool_borrowed_value(HeyValue *value) {
  return hey_llvm_box_value(hey_bool(value ? hey_truthy(*value) : 0));
}

long hey_llvm_bool_cast_i64(HeyValue *value) {
  return value ? (long)hey_truthy(*value) : 0L;
}

/* NUMERIC conversion only -- `if <cond>` must lower through hey_llvm_truthy_i64: strings/arrays/objects/bytes/callables convert to 0 here but are TRUTHY in Hey. */
long hey_llvm_value_to_i64(HeyValue *value) {
  HeyValue viewed;
  if (!value) return 0;
  if (value->kind == HEY_INT) return value->as.int_value;  /* an Int is never a borrow; skip the peek */
  /* R5b: a live borrow reads through to the field it borrows; operands are BORROWED, and releasing the view would free the exact node's own field storage. */
  viewed = *value;
  value = &viewed;
  if (value->kind == HEY_INT) return value->as.int_value;
  if (value->kind == HEY_BOOL) return value->as.bool_value ? 1 : 0;
  if (value->kind == HEY_FLOAT) return (long)value->as.float_value;
  if (value->kind == HEY_STRING) return hey_text_to_i64_strict(hey_string_value_data(value), hey_string_value_length(value), 10);
  /* A big Int has no i64 value: a site that needs one fails fast instead of reading a made-up number. */
  if (value->kind == HEY_BIGINT) hey_runtime_error("integer does not fit in 64 bits where a 64-bit integer is required");
  return 0;
}

/* hey_llvm_value_to_i64(hey_llvm_json_dot_property_value(object, name)) without minting the box: an own
 * JSON field converts in place; anything else takes the same dot_property path and releases its box. */
long hey_llvm_dot_property_i64(HeyValue *object, const char *name) {
  if (!object || !name) return 0;
  if (object->kind == HEY_JSON) {
    HeyValue *own = hey_json_find_value(object->as.json_value, name);
    if (own) return hey_llvm_value_to_i64(own);
  }
  HeyValue *boxed = hey_llvm_json_dot_property_value(object, name);
  long out = hey_llvm_value_to_i64(boxed);
  hey_llvm_release_value_ptr(boxed);
  return out;
}

/* =========================================================================
 * Per-call-site shape_id inline-cache (IC) field reads & writes
 *
 * Read / overwrite IC encoding (bit 63 == 0):
 *   bits 63..32: ic_tag = (shape_id << 1) | is_shaped   (>= 2u when shape_id != 0)
 *   bits 31..0 : slot_index (0..count-1) or HEY_IC_ABSENT_SLOT (0xffffffffu)
 *
 * Append-transition IC encoding (bit 63 == 1, general unshaped records only):
 *   bit  63    : 1
 *   bits 62..32: parent_shape_id (1..0x3fffffff)
 *   bits 31..0 : child_shape_id  (1..0x3fffffff)
 * ========================================================================= */
#define HEY_IC_ABSENT_SLOT 0xffffffffu
#define HEY_IC_APPEND_BIT  ((uint64_t)1u << 63)
#define HEY_IC_FLAT_BIT    ((uint64_t)1u << 62)

static const HeyValue hey_immortal_nil_box = { .kind = HEY_NIL, .box_refs = HEY_IMMORTAL_REFS32 };

static inline uint32_t hey_json_object_ic_tag(const HeyJsonObject *obj) {
  if (hey_json_object_is_flat(obj)) return 0u;
  return (obj->shape_id << 1) | ((obj->capacity & HEY_JSON_SHAPED_FLAG) != 0);
}

static HeyValue *hey_json_find_value_slot_range(HeyJsonObject *object, const char *key, size_t length, uint32_t *slot_out) {
  if (!object || !key) return NULL;
  if (hey_json_object_is_shaped(object)) {
    const char *const *keys = hey_json_shaped_keys(object);
    for (uint32_t i = 0; i < object->count; i++) {
      if (hey_json_shaped_key_equal(keys[i], key, length)) {
        if (slot_out) *slot_out = i;
        return &hey_json_shaped_values(object)[i];
      }
    }
    return NULL;
  }
  if (hey_json_object_is_flat(object)) {
    int slot = hey_json_flat_find_slot_range(object, key, length);
    if (slot < 0) return NULL;
    if (slot_out) *slot_out = (uint32_t)slot;
    return hey_json_flat_slot_value_into(object, (uint32_t)slot, hey_flat_tls_scratch_next());
  }
  if (object->keys_borrowed && !object->index && (length == 0 || memchr(key, '\0', length) == NULL)) {
    for (uint32_t i = 0; i < object->count; i++) {
      const char *stored = object->entries[i].key;
      if (stored && hey_json_shaped_key_equal(stored, key, length)) {
        if (slot_out) *slot_out = i;
        return &object->entries[i].value;
      }
    }
    return NULL;
  }
  HeyJsonPair *pair = hey_json_find_pair_range(object, key, length);
  if (!pair) return NULL;
  if (slot_out) *slot_out = (uint32_t)(pair - object->entries);
  return &pair->value;
}

/* Exact match against the 15 bare-dot receiver accessors handled by
 * hey_json_dot_property_fallback_counted. When an absent key on a HEY_JSON
 * receiver is NOT one of these 15 names, dot_property returns nil (0 for i64)
 * unconditionally, so caching HEY_IC_ABSENT_SLOT is 100% semantics-preserving. */
static inline int hey_json_is_builtin_dot_property(const char *key, size_t key_len) {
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

static inline int hey_ic_borrowed_accessor_len(const char *key, size_t key_len) {
  return (key_len == 6 && memcmp(key, "length", 6) == 0) ||
         (key_len == 3 && memcmp(key, "len", 3) == 0) ||
         (key_len == 5 && memcmp(key, "count", 5) == 0) ||
         (key_len == 4 && memcmp(key, "size", 4) == 0);
}

__attribute__((noinline)) static HeyValue *hey_llvm_field_borrow_ic_slow(
    const HeyValue *collection, const char *key, size_t key_len,
    _Atomic uint64_t *ic) {
  uintptr_t caller_pc = (uintptr_t)__builtin_return_address(0);
  if (!collection || !key) return (HeyValue *)&hey_immortal_nil_box;
  if (collection->kind == HEY_JSON) {
    HeyJsonObject *obj = collection->as.json_value;
    if (!obj) return (HeyValue *)&hey_immortal_nil_box;
    if (__builtin_expect(hey_opt_profile_enabled, 0) && ic) {
      hey_opt_note_ic_miss((uintptr_t)ic, caller_pc, obj->shape_id, key, key_len);
    }
    uint32_t slot = 0;
    HeyValue *own = hey_json_find_value_slot_range(obj, key, key_len, &slot);
    if (ic && obj->shape_id > 0 && obj->shape_id <= HEY_SHAPE_MAX_CACHED_ID && !hey_json_object_is_flat(obj)) {
      uint32_t tag = hey_json_object_ic_tag(obj);
      uint32_t cached_slot = own ? slot : HEY_IC_ABSENT_SLOT;
      atomic_store_explicit(ic, ((uint64_t)tag << 32) | (uint64_t)cached_slot, memory_order_relaxed);
    }
    return own ? own : (HeyValue *)&hey_immortal_nil_box;
  }
  if (__builtin_expect(hey_opt_profile_enabled, 0) && ic) {
    hey_opt_note_ic_miss((uintptr_t)ic, caller_pc, 0, key, key_len);
  }
  return hey_llvm_json_plain_property_borrowed_value((HeyValue *)collection, key);
}

HeyValue *hey_llvm_field_borrow_ic_into(const HeyValue *collection, const char *key, size_t key_len, _Atomic uint64_t *ic, HeyValue *tmp) {
  if (__builtin_expect(collection && collection->kind == HEY_JSON, 1)) {
    HeyJsonObject *obj = collection->as.json_value;
    if (__builtin_expect(obj && hey_json_object_is_flat(obj), 0)) {
      if (!key) return (HeyValue *)&hey_immortal_nil_box;
      int slot = hey_json_flat_find_slot_range(obj, key, key_len);
      if (slot >= 0) {
        return hey_json_flat_slot_value_into(obj, (uint32_t)slot, tmp ? tmp : hey_flat_tls_scratch_next());
      }
      return (HeyValue *)&hey_immortal_nil_box;
    }
    if (__builtin_expect(ic != NULL, 1)) {
      uint64_t cached = atomic_load_explicit(ic, memory_order_relaxed);
      uint32_t want_tag = (uint32_t)(cached >> 32);
      if (__builtin_expect(obj && (want_tag & 1u) != 0u && hey_json_object_ic_tag(obj) == want_tag, 1)) {
        uint32_t slot = (uint32_t)cached;
        if (__builtin_expect(slot != HEY_IC_ABSENT_SLOT, 1)) {
          return &hey_json_shaped_values(obj)[slot];
        }
        return (HeyValue *)&hey_immortal_nil_box;
      }
      if (__builtin_expect(obj && want_tag != 0u && hey_json_object_ic_tag(obj) == want_tag, 0)) {
        uint32_t slot = (uint32_t)cached;
        if (slot < obj->count) return &obj->entries[slot].value;
        if (slot == HEY_IC_ABSENT_SLOT) return (HeyValue *)&hey_immortal_nil_box;
      }
    }
  }
  return hey_llvm_field_borrow_ic_slow(collection, key, key_len, ic);
}

HeyValue *hey_llvm_field_borrow_ic(const HeyValue *collection, const char *key, size_t key_len, _Atomic uint64_t *ic) {
  return hey_llvm_field_borrow_ic_into(collection, key, key_len, ic, NULL);
}

__attribute__((noinline)) static HeyValue *hey_llvm_field_borrow_flat_ic_slow(
    const HeyValue *collection, const char *key, size_t key_len,
    _Atomic uint64_t *ic, _Atomic uint64_t *fic, HeyValue *tmp) {
  if (collection && collection->kind == HEY_JSON && collection->as.json_value && key && hey_json_object_is_flat(collection->as.json_value)) {
    HeyJsonObject *obj = collection->as.json_value;
    int slot = hey_json_flat_find_slot_range(obj, key, key_len);
    if (slot >= 0) {
      const HeyFlatRecordDesc *desc = hey_json_flat_desc(obj);
      uint8_t sk = desc->slot_kinds[slot];
      uint32_t lid = __atomic_load_n(&desc->layout_id, __ATOMIC_RELAXED);
      if (fic && lid != 0u && sk != HEY_FLAT_SLOT_NIL) {
        uint64_t packed = ((uint64_t)lid << 32) | ((uint64_t)sk << 16) | (uint64_t)desc->offsets[slot];
        atomic_store_explicit(fic, packed, memory_order_relaxed);
      }
      return hey_json_flat_slot_value_into(obj, (uint32_t)slot, tmp ? tmp : hey_flat_tls_scratch_next());
    }
    return (HeyValue *)&hey_immortal_nil_box;
  }
  return hey_llvm_field_borrow_ic_into(collection, key, key_len, ic, tmp);
}

HeyValue *hey_llvm_field_borrow_flat_ic_into(const HeyValue *collection, const char *key, size_t key_len, _Atomic uint64_t *ic, _Atomic uint64_t *fic, HeyValue *tmp) {
  if (__builtin_expect(collection && collection->kind == HEY_JSON, 1)) {
    HeyJsonObject *obj = collection->as.json_value;
    if (__builtin_expect(obj && ic && hey_json_object_is_shaped(obj), 1)) {
      uint64_t cached = atomic_load_explicit(ic, memory_order_relaxed);
      uint32_t want_tag = (uint32_t)(cached >> 32);
      if (__builtin_expect(want_tag == ((obj->shape_id << 1) | 1u), 1)) {
        uint32_t slot = (uint32_t)cached;
        if (__builtin_expect(slot != HEY_IC_ABSENT_SLOT, 1)) {
          return &hey_json_shaped_values(obj)[slot];
        }
      }
    }
  }
  return hey_llvm_field_borrow_flat_ic_slow(collection, key, key_len, ic, fic, tmp);
}

__attribute__((noinline)) static HeyValue *hey_llvm_field_get_ic_slow(
    const HeyValue *collection, const char *key, size_t key_len,
    _Atomic uint64_t *ic) {
  uintptr_t caller_pc = (uintptr_t)__builtin_return_address(0);
  if (!collection || !key) return hey_llvm_box_value(hey_nil());
  if (collection->kind == HEY_JSON && collection->as.json_value) {
    HeyJsonObject *obj = collection->as.json_value;
    if (__builtin_expect(hey_opt_profile_enabled, 0) && ic) {
      hey_opt_note_ic_miss((uintptr_t)ic, caller_pc, obj->shape_id, key, key_len);
    }
    uint32_t slot = 0;
    HeyValue *own = hey_json_find_value_slot_range(obj, key, key_len, &slot);
    if (own) {
      if (ic && obj->shape_id > 0 && obj->shape_id <= HEY_SHAPE_MAX_CACHED_ID && !hey_json_object_is_flat(obj)) {
        uint32_t tag = hey_json_object_ic_tag(obj);
        atomic_store_explicit(ic, ((uint64_t)tag << 32) | (uint64_t)slot, memory_order_relaxed);
      }
      if (own->kind == HEY_INT) return hey_llvm_box_int(own->as.int_value);
      return hey_llvm_box_value(hey_value_clone(*own));
    }
    if (!hey_json_is_builtin_dot_property(key, key_len) &&
        key[key_len] == '\0' && (key_len == 0 || memchr(key, '\0', key_len) == NULL)) {
      if (ic && obj->shape_id > 0 && obj->shape_id <= HEY_SHAPE_MAX_CACHED_ID && !hey_json_object_is_flat(obj)) {
        uint32_t tag = hey_json_object_ic_tag(obj);
        atomic_store_explicit(ic, ((uint64_t)tag << 32) | (uint64_t)HEY_IC_ABSENT_SLOT, memory_order_relaxed);
      }
      return hey_llvm_box_value(hey_nil());
    }
  } else {
    if (collection->kind != HEY_JSON) {
      if (hey_ic_borrowed_accessor_len(key, key_len)) {
        return hey_llvm_box_value(hey_json_len_value_borrowed(collection));
      }
      if (key_len == 4 && memcmp(key, "type", 4) == 0) {
        return hey_llvm_box_value(hey_string(hey_type_name_borrowed(collection)));
      }
    }
    if (__builtin_expect(hey_opt_profile_enabled, 0) && ic) {
      hey_opt_note_ic_miss((uintptr_t)ic, caller_pc, 0, key, key_len);
    }
  }
  return hey_llvm_box_value(hey_json_dot_property_fallback(hey_value_clone(*collection), key));
}

HEY_ALWAYS_INLINE HeyValue *hey_llvm_field_get_ic(const HeyValue *collection, const char *key, size_t key_len, _Atomic uint64_t *ic) {
  if (__builtin_expect(collection && collection->kind == HEY_JSON && ic != NULL, 1)) {
    HeyJsonObject *obj = collection->as.json_value;
    uint64_t cached = atomic_load_explicit(ic, memory_order_relaxed);
    uint32_t want_tag = (uint32_t)(cached >> 32);
    if (__builtin_expect(obj && want_tag != 0u && hey_json_object_ic_tag(obj) == want_tag, 1)) {
      uint32_t slot = (uint32_t)cached;
      if (__builtin_expect(slot < obj->count, 1)) {
        HeyValue *own = __builtin_expect((want_tag & 1u) != 0u, 1)
                            ? &hey_json_shaped_values(obj)[slot]
                            : &obj->entries[slot].value;
        if (__builtin_expect(!hey_alloc_stats_enabled && own->kind == HEY_INT, 1)) return hey_llvm_box_int(own->as.int_value);
        return hey_llvm_box_value(hey_value_clone(*own));
      }
      if (slot == HEY_IC_ABSENT_SLOT) return hey_llvm_box_value(hey_nil());
    }
  }
  return hey_llvm_field_get_ic_slow(collection, key, key_len, ic);
}

__attribute__((noinline)) static long hey_llvm_field_dot_i64_ic_slow(
    const HeyValue *object, const char *key, size_t key_len,
    _Atomic uint64_t *ic, uintptr_t caller_pc) {
  if (!object || !key) return 0;
  if (object->kind == HEY_JSON && object->as.json_value) {
    HeyJsonObject *obj = object->as.json_value;
    if (__builtin_expect(hey_opt_profile_enabled, 0) && ic) {
      hey_opt_note_ic_miss((uintptr_t)ic, caller_pc, obj->shape_id, key, key_len);
    }
    uint32_t slot = 0;
    HeyValue *own = hey_json_find_value_slot_range(obj, key, key_len, &slot);
    if (own) {
      if (ic && obj->shape_id > 0 && obj->shape_id <= HEY_SHAPE_MAX_CACHED_ID && !hey_json_object_is_flat(obj)) {
        uint32_t tag = hey_json_object_ic_tag(obj);
        atomic_store_explicit(ic, ((uint64_t)tag << 32) | (uint64_t)slot, memory_order_relaxed);
      }
      return hey_llvm_value_to_i64(own);
    }
    if (!hey_json_is_builtin_dot_property(key, key_len) &&
        key[key_len] == '\0' && (key_len == 0 || memchr(key, '\0', key_len) == NULL)) {
      if (ic && obj->shape_id > 0 && obj->shape_id <= HEY_SHAPE_MAX_CACHED_ID && !hey_json_object_is_flat(obj)) {
        uint32_t tag = hey_json_object_ic_tag(obj);
        atomic_store_explicit(ic, ((uint64_t)tag << 32) | (uint64_t)HEY_IC_ABSENT_SLOT, memory_order_relaxed);
      }
      return 0;
    }
  } else if (__builtin_expect(hey_opt_profile_enabled, 0) && ic) {
    hey_opt_note_ic_miss((uintptr_t)ic, caller_pc, 0, key, key_len);
  }
  return hey_llvm_dot_property_i64((HeyValue *)object, key);
}

long hey_llvm_field_dot_i64_ic(const HeyValue *object, const char *key, size_t key_len, _Atomic uint64_t *ic) {
  if (__builtin_expect(object && object->kind == HEY_JSON && ic != NULL, 1)) {
    HeyJsonObject *obj = object->as.json_value;
    uint64_t cached = atomic_load_explicit(ic, memory_order_relaxed);
    uint32_t want_tag = (uint32_t)(cached >> 32);
    if (__builtin_expect(obj && want_tag >= 2u && hey_json_object_ic_tag(obj) == want_tag, 1)) {
      uint32_t slot = (uint32_t)cached;
      if (__builtin_expect(slot < obj->count, 1)) {
        HeyValue *own = (want_tag & 1u) ? &hey_json_shaped_values(obj)[slot] : &obj->entries[slot].value;
        return own->kind == HEY_INT ? own->as.int_value : hey_llvm_value_to_i64(own);
      }
      if (slot == HEY_IC_ABSENT_SLOT) return 0;
    }
  } else if (object && key && object->kind != HEY_JSON && hey_ic_borrowed_accessor_len(key, key_len)) {
    HeyValue lv = hey_json_len_value_borrowed(object);
    long out = hey_llvm_value_to_i64(&lv);
    hey_value_release(lv);
    return out;
  }
  return hey_llvm_field_dot_i64_ic_slow(object, key, key_len, ic, (uintptr_t)__builtin_return_address(0));
}

int64_t hey_llvm_field_dot_i64_flat_ic(const HeyValue *object, const char *key, size_t key_len, _Atomic uint64_t *ic, _Atomic uint64_t *fic) {
  if (object && object->kind == HEY_JSON && object->as.json_value && key && hey_json_object_is_flat(object->as.json_value)) {
    HeyJsonObject *obj = object->as.json_value;
    int slot = hey_json_flat_find_slot_range(obj, key, key_len);
    if (slot >= 0) {
      const HeyFlatRecordDesc *desc = hey_json_flat_desc(obj);
      uint8_t sk = desc->slot_kinds[slot];
      if (sk == HEY_FLAT_SLOT_I64) {
        uint32_t lid = __atomic_load_n(&desc->layout_id, __ATOMIC_RELAXED);
        if (fic && lid != 0u) {
          uint64_t packed = ((uint64_t)lid << 32) | ((uint64_t)sk << 16) | (uint64_t)desc->offsets[slot];
          atomic_store_explicit(fic, packed, memory_order_relaxed);
        }
        int64_t iv;
        memcpy(&iv, (const unsigned char *)obj + desc->offsets[slot], sizeof(iv));
        return iv;
      }
      HeyValue tmp;
      HeyValue *own = hey_json_flat_slot_value_into(obj, (uint32_t)slot, &tmp);
      return (int64_t)hey_llvm_value_to_i64(own);
    }
    if (!hey_json_is_builtin_dot_property(key, key_len) &&
        key[key_len] == '\0' && (key_len == 0 || memchr(key, '\0', key_len) == NULL)) {
      return 0;
    }
  }
  return (int64_t)hey_llvm_field_dot_i64_ic(object, key, key_len, ic);
}

double hey_llvm_field_dot_f64_flat_ic(const HeyValue *object, const char *key, size_t key_len, _Atomic uint64_t *ic, _Atomic uint64_t *fic) {
  if (object && object->kind == HEY_JSON && object->as.json_value && key && hey_json_object_is_flat(object->as.json_value)) {
    HeyJsonObject *obj = object->as.json_value;
    int slot = hey_json_flat_find_slot_range(obj, key, key_len);
    if (slot >= 0) {
      const HeyFlatRecordDesc *desc = hey_json_flat_desc(obj);
      uint8_t sk = desc->slot_kinds[slot];
      if (sk == HEY_FLAT_SLOT_F64) {
        uint32_t lid = __atomic_load_n(&desc->layout_id, __ATOMIC_RELAXED);
        if (fic && lid != 0u) {
          uint64_t packed = ((uint64_t)lid << 32) | ((uint64_t)sk << 16) | (uint64_t)desc->offsets[slot];
          atomic_store_explicit(fic, packed, memory_order_relaxed);
        }
        double fv;
        memcpy(&fv, (const unsigned char *)obj + desc->offsets[slot], sizeof(fv));
        return fv;
      }
      HeyValue tmp;
      HeyValue *own = hey_json_flat_slot_value_into(obj, (uint32_t)slot, &tmp);
      return hey_llvm_to_f_f64(own);
    }
    if (!hey_json_is_builtin_dot_property(key, key_len) &&
        key[key_len] == '\0' && (key_len == 0 || memchr(key, '\0', key_len) == NULL)) {
      return 0.0;
    }
  }
  HeyValue *boxed = hey_llvm_field_get_ic(object, key, key_len, ic);
  double out = hey_llvm_to_f_f64(boxed);
  hey_llvm_release_value_ptr(boxed);
  return out;
}

int64_t hey_llvm_field_dot_bool_flat_ic(const HeyValue *object, const char *key, size_t key_len, _Atomic uint64_t *ic, _Atomic uint64_t *fic) {
  if (object && object->kind == HEY_JSON && object->as.json_value && key && hey_json_object_is_flat(object->as.json_value)) {
    HeyJsonObject *obj = object->as.json_value;
    int slot = hey_json_flat_find_slot_range(obj, key, key_len);
    if (slot >= 0) {
      const HeyFlatRecordDesc *desc = hey_json_flat_desc(obj);
      uint8_t sk = desc->slot_kinds[slot];
      if (sk == HEY_FLAT_SLOT_BOOL) {
        uint32_t lid = __atomic_load_n(&desc->layout_id, __ATOMIC_RELAXED);
        if (fic && lid != 0u) {
          uint64_t packed = ((uint64_t)lid << 32) | ((uint64_t)sk << 16) | (uint64_t)desc->offsets[slot];
          atomic_store_explicit(fic, packed, memory_order_relaxed);
        }
        return *((const unsigned char *)obj + desc->offsets[slot]) != 0 ? 1 : 0;
      }
      HeyValue tmp;
      HeyValue *own = hey_json_flat_slot_value_into(obj, (uint32_t)slot, &tmp);
      return hey_truthy(*own) ? 1 : 0;
    }
    if (!hey_json_is_builtin_dot_property(key, key_len) &&
        key[key_len] == '\0' && (key_len == 0 || memchr(key, '\0', key_len) == NULL)) {
      return 0;
    }
  }
  HeyValue *boxed = hey_llvm_field_get_ic(object, key, key_len, ic);
  int64_t out = boxed && hey_truthy(*boxed) ? 1 : 0;
  hey_llvm_release_value_ptr(boxed);
  return out;
}

HeyValue *hey_llvm_field_get_flat_ic(const HeyValue *collection, const char *key, size_t key_len, _Atomic uint64_t *ic, _Atomic uint64_t *fic) {
  if (collection && collection->kind == HEY_JSON && collection->as.json_value && key && hey_json_object_is_flat(collection->as.json_value)) {
    HeyJsonObject *obj = collection->as.json_value;
    int slot = hey_json_flat_find_slot_range(obj, key, key_len);
    if (slot >= 0) {
      const HeyFlatRecordDesc *desc = hey_json_flat_desc(obj);
      uint8_t sk = desc->slot_kinds[slot];
      uint32_t lid = __atomic_load_n(&desc->layout_id, __ATOMIC_RELAXED);
      if (fic && lid != 0u) {
        uint64_t packed = ((uint64_t)lid << 32) | ((uint64_t)sk << 16) | (uint64_t)desc->offsets[slot];
        atomic_store_explicit(fic, packed, memory_order_relaxed);
      }
      if (sk == HEY_FLAT_SLOT_I64) {
        int64_t iv;
        memcpy(&iv, (const unsigned char *)obj + desc->offsets[slot], sizeof(iv));
        return hey_llvm_box_int((long)iv);
      }
      if (sk == HEY_FLAT_SLOT_F64) {
        double fv;
        memcpy(&fv, (const unsigned char *)obj + desc->offsets[slot], sizeof(fv));
        return hey_llvm_box_value(hey_float(fv));
      }
      if (sk == HEY_FLAT_SLOT_BOOL) {
        return hey_llvm_box_value(hey_bool(*((const unsigned char *)obj + desc->offsets[slot]) != 0));
      }
      if (sk == HEY_FLAT_SLOT_NIL) {
        return hey_llvm_box_value(hey_nil());
      }
      HeyValue *own = (HeyValue *)(void *)((unsigned char *)obj + desc->offsets[slot]);
      return hey_llvm_box_value(hey_value_clone(*own));
    }
  }
  return hey_llvm_field_get_ic(collection, key, key_len, ic);
}

/* =========================================================================
 * Track B (Pos 991.3): ThinLTO C fast-path helpers for Flat Record Arrays
 *   1) hey_llvm_array_push_flat_record_begin -- direct AoS slot push
 *   2) hey_llvm_array_borrow_record_field_ic_into -- zero-alloc arr[i].field
 *   3) hey_llvm_array_get_record_field_i64_ic -- direct i64 arr[i].field
 *   4) hey_llvm_array_get_record_field_val_ic -- direct boxed arr[i].field
 * ========================================================================= */
__attribute__((noinline)) static unsigned char *hey_llvm_array_push_flat_record_begin_slow(
    HeyValue *collection, HeyFlatRecordDesc *desc, HeyJsonObject **out_fallback_obj, int64_t take_receiver) {
  if (out_fallback_obj) *out_fallback_obj = NULL;
  hey_rt_containers_ensure_ops();
  hey_flat_desc_ensure_ids(desc);
  if (take_receiver && collection && desc && out_fallback_obj &&
      collection->box_refs == 0u && collection->kind == HEY_ARRAY &&
      collection->as.array_value != NULL &&
      desc->count > 0u && desc->count <= HEY_RECORD_ARRAY_MAX_FIELDS) {
    HeyJsonArray *arr = collection->as.array_value;
    HEY_RC_ASSERT_LIVE("json_array", "hey_llvm_array_push_flat_record_begin", arr);
    if (hey_rc_array_is_unique(arr)) {
      HeyArrayRepr repr = hey_json_array_repr(arr);
      if (repr == HEY_ARRAY_REPR_RECORD && arr->storage.rec_buf != NULL &&
          arr->storage.rec_buf->desc == desc) {
        (void)hey_rc_write_decision(1);
        size_t cap = hey_json_array_capacity(arr);
        if (arr->count == cap) {
          hey_record_array_grow(arr, cap ? cap * 2 : 4);
        }
        HeyRecordArrayBuf *buf = arr->storage.rec_buf;
        unsigned char *slot = hey_record_array_data(buf) + arr->count * (size_t)buf->elem_bytes;
        hey_record_array_zero_managed_slot(buf, slot);
        arr->count++;
        hey_alloc_count(HEY_SHARD_ARRAY_APPENDS);
        return slot;
      }
      if (repr == HEY_ARRAY_REPR_EMPTY) {
        uint32_t sid = __atomic_load_n(&desc->shape_id, __ATOMIC_RELAXED);
        uint32_t lid = __atomic_load_n(&desc->layout_id, __ATOMIC_RELAXED);
        if (sid != 0u) {
          (void)hey_rc_write_decision(1);
          size_t cap = hey_json_array_capacity(arr);
          hey_record_array_alloc_buf(arr, cap ? cap : 4u, desc, desc->keys, sid, lid, desc->count,
                                     (uint32_t)(desc->total_bytes - HEY_JSON_SHAPED_VALUES_OFFSET),
                                     (desc->flags & 1u) != 0u ? 1u : 0u);
          HeyRecordArrayBuf *buf = arr->storage.rec_buf;
          unsigned char *slot = hey_record_array_data(buf);
          hey_record_array_zero_managed_slot(buf, slot);
          arr->count = 1;
          hey_alloc_count(HEY_SHARD_ARRAY_APPENDS);
          return slot;
        }
      }
    }
  }
  size_t bytes = (size_t)desc->total_bytes;
  HeyJsonObject *obj = (HeyJsonObject *)hey_region_carve_object(bytes);
  uint32_t region_flag = obj ? HEY_JSON_SHAPED_REGION_FLAG : 0u;
  if (!obj) {
    obj = (HeyJsonObject *)hey_small_take(bytes);
    hey_alloc_note_xmalloc(bytes);
  }
  obj->refs = 1u;
  obj->count = desc->count;
  obj->capacity = desc->count | HEY_JSON_FLAT_FLAG | region_flag;
  obj->shape_id = __atomic_load_n(&desc->shape_id, __ATOMIC_RELAXED);
  obj->entries = (HeyJsonPair *)(void *)desc;
  hey_flat_zero_value_slots(obj, desc);
  if (out_fallback_obj) *out_fallback_obj = obj;
  return (unsigned char *)obj + HEY_JSON_SHAPED_VALUES_OFFSET;
}

HEY_ALWAYS_INLINE unsigned char *hey_llvm_array_push_flat_record_begin(
    HeyValue *collection, HeyFlatRecordDesc *desc, HeyJsonObject **out_fallback_obj, int64_t take_receiver) {
  if (__builtin_expect(take_receiver != 0 && collection != NULL && desc != NULL && out_fallback_obj != NULL &&
                       collection->box_refs == 0u && collection->kind == HEY_ARRAY &&
                       collection->as.array_value != NULL &&
                       !hey_rc_assert_enabled && !hey_alloc_stats_enabled, 1)) {
    HeyJsonArray *arr = collection->as.array_value;
    if (__builtin_expect(hey_rc_count_is_unique(arr->refs) &&
                         hey_json_array_repr(arr) == HEY_ARRAY_REPR_RECORD &&
                         arr->storage.rec_buf != NULL &&
                         arr->storage.rec_buf->desc == desc &&
                         arr->count < hey_json_array_capacity(arr), 1)) {
      HeyRecordArrayBuf *buf = arr->storage.rec_buf;
      unsigned char *slot = hey_record_array_data(buf) + arr->count * (size_t)buf->elem_bytes;
      if (__builtin_expect(buf->has_managed != 0u, 0)) {
        hey_record_array_zero_managed_slot(buf, slot);
      }
      arr->count++;
      *out_fallback_obj = NULL;
      return slot;
    }
  }
  return hey_llvm_array_push_flat_record_begin_slow(collection, desc, out_fallback_obj, take_receiver);
}

__attribute__((noinline)) static HeyValue *hey_llvm_array_push_flat_record_finish_slow(
    HeyValue *collection, HeyJsonObject *fallback_obj, int64_t take_receiver) {
  HeyValue field = hey_json_value_take(fallback_obj);
  if (!collection) {
    hey_value_release(field);
    return hey_llvm_box_value(hey_nil());
  }
  if (!take_receiver || collection->box_refs != 0u) {
    HeyValue result = hey_json_push(hey_value_clone(*collection), field);
    if (take_receiver) hey_llvm_release_value_ptr(collection);
    return hey_llvm_box_value(result);
  }
  hey_box_assert_sole(collection, __func__);
  HeyValue incoming = *collection;
  hey_box_store(collection, hey_nil());
  hey_box_store(collection, hey_json_push(incoming, field));
  return collection;
}

HEY_ALWAYS_INLINE HeyValue *hey_llvm_array_push_flat_record_finish(
    HeyValue *collection, HeyJsonObject *fallback_obj, int64_t take_receiver) {
  if (__builtin_expect(fallback_obj == NULL, 1)) return collection;
  return hey_llvm_array_push_flat_record_finish_slow(collection, fallback_obj, take_receiver);
}

static inline int hey_record_array_find_slot(const HeyRecordArrayBuf *buf, const char *key, size_t key_len,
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
          *sk_out = HEY_FLAT_SLOT_VALUE;
          *foff_out = (uint16_t)(cached & 0xffffu);
          return 1;
        }
      }
    }
  }
  const char *const *keys = buf->keys;
  for (uint32_t k = 0; k < buf->field_count; k++) {
    const char *kk = keys[k];
    if (kk == key || (kk && hey_json_key_equal_range(kk, strlen(kk), key, key_len))) {
      uint8_t sk;
      uint16_t foff;
      if (buf->desc) {
        sk = buf->desc->slot_kinds[k];
        foff = (uint16_t)(buf->desc->offsets[k] - HEY_JSON_SHAPED_VALUES_OFFSET);
        if (ric && buf->layout_id > 0u && buf->layout_id < 0x80000000u) {
          uint64_t packed = ((uint64_t)buf->layout_id << 32) | ((uint64_t)sk << 16) | (uint64_t)foff;
          atomic_store_explicit(ric, packed, memory_order_relaxed);
        }
      } else {
        sk = HEY_FLAT_SLOT_VALUE;
        foff = (uint16_t)(k * sizeof(HeyValue));
        if (ric && buf->shape_id > 0u && buf->shape_id < 0x80000000u) {
          uint64_t packed = ((uint64_t)(buf->shape_id | 0x80000000u) << 32) |
                            ((uint64_t)HEY_FLAT_SLOT_VALUE << 16) | (uint64_t)foff;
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

__attribute__((noinline)) static HeyValue *hey_llvm_array_borrow_record_field_ic_into_slow(
    HeyValue *collection, int64_t index, const char *key, size_t key_len,
    _Atomic uint64_t *ic, _Atomic uint64_t *ric, HeyValue *tmp, int64_t check_bounds) {
  if (collection != NULL && collection->kind == HEY_ARRAY &&
      collection->as.array_value != NULL && index >= 0 &&
      (uint64_t)index < (uint64_t)collection->as.array_value->count &&
      hey_json_array_repr(collection->as.array_value) == HEY_ARRAY_REPR_RECORD &&
      collection->as.array_value->storage.rec_buf != NULL && key != NULL) {
    const HeyRecordArrayBuf *buf = collection->as.array_value->storage.rec_buf;
    uint8_t sk = 0u;
    uint16_t foff = 0u;
    if (hey_record_array_find_slot(buf, key, key_len, &sk, &foff, ric)) {
      unsigned char *fp = hey_record_array_data(buf) + (size_t)index * (size_t)buf->elem_bytes + (size_t)foff;
      if (sk == HEY_FLAT_SLOT_VALUE) return (HeyValue *)(void *)fp;
      memset(tmp, 0, sizeof(*tmp));
      tmp->box_refs = HEY_IMMORTAL_REFS32;
      if (sk == HEY_FLAT_SLOT_I64) {
        int64_t iv;
        memcpy(&iv, fp, sizeof(iv));
        tmp->kind = HEY_INT;
        tmp->as.int_value = (long)iv;
      } else if (sk == HEY_FLAT_SLOT_F64) {
        double fv;
        memcpy(&fv, fp, sizeof(fv));
        tmp->kind = HEY_FLOAT;
        tmp->as.float_value = fv;
      } else if (sk == HEY_FLAT_SLOT_BOOL) {
        tmp->kind = HEY_BOOL;
        tmp->as.bool_value = (*fp != 0u) ? 1 : 0;
      } else {
        tmp->kind = HEY_NIL;
      }
      return tmp;
    }
    if (!hey_json_is_builtin_dot_property(key, key_len) &&
        key[key_len] == '\0' && (key_len == 0 || memchr(key, '\0', key_len) == NULL)) {
      memset(tmp, 0, sizeof(*tmp));
      tmp->kind = HEY_NIL;
      tmp->box_refs = HEY_IMMORTAL_REFS32;
      return tmp;
    }
  }
  HeyValue elem_tmp;
  HeyValue *elem = check_bounds
                     ? hey_llvm_index_read_index_borrowed_into(collection, (long)index, &elem_tmp)
                     : hey_llvm_json_get_index_borrowed_into(collection, (long)index, &elem_tmp);
  return hey_llvm_field_borrow_flat_ic_into(elem, key, key_len, ic, NULL, tmp);
}

HEY_ALWAYS_INLINE HeyValue *hey_llvm_array_borrow_record_field_ic_into(
    HeyValue *collection, int64_t index, const char *key, size_t key_len,
    _Atomic uint64_t *ic, _Atomic uint64_t *ric, HeyValue *tmp, int64_t check_bounds) {
  if (__builtin_expect(collection != NULL && collection->kind == HEY_ARRAY &&
                       collection->as.array_value != NULL && index >= 0 &&
                       (uint64_t)index < (uint64_t)collection->as.array_value->count &&
                       hey_json_array_repr(collection->as.array_value) == HEY_ARRAY_REPR_RECORD &&
                       collection->as.array_value->storage.rec_buf != NULL && ric != NULL, 1)) {
    const HeyRecordArrayBuf *buf = collection->as.array_value->storage.rec_buf;
    uint64_t cached = atomic_load_explicit(ric, memory_order_relaxed);
    uint32_t want = (uint32_t)(cached >> 32);
    if (__builtin_expect(buf->layout_id != 0u && want == buf->layout_id, 1)) {
      uint8_t sk = (uint8_t)((cached >> 16) & 0xffu);
      size_t foff = (size_t)(cached & 0xffffu);
      unsigned char *fp = hey_record_array_data(buf) + (size_t)index * (size_t)buf->elem_bytes + foff;
      if (sk == HEY_FLAT_SLOT_VALUE) return (HeyValue *)(void *)fp;
      tmp->box_refs = HEY_IMMORTAL_REFS32;
      if (sk == HEY_FLAT_SLOT_I64) {
        int64_t iv;
        memcpy(&iv, fp, sizeof(iv));
        tmp->kind = HEY_INT;
        tmp->as.int_value = (long)iv;
        return tmp;
      }
      if (sk == HEY_FLAT_SLOT_F64) {
        double fv;
        memcpy(&fv, fp, sizeof(fv));
        tmp->kind = HEY_FLOAT;
        tmp->as.float_value = fv;
        return tmp;
      }
      if (sk == HEY_FLAT_SLOT_BOOL) {
        tmp->kind = HEY_BOOL;
        tmp->as.bool_value = (*fp != 0u) ? 1 : 0;
        return tmp;
      }
      if (sk == HEY_FLAT_SLOT_NIL) {
        tmp->kind = HEY_NIL;
        return tmp;
      }
    }
  }
  return hey_llvm_array_borrow_record_field_ic_into_slow(collection, index, key, key_len, ic, ric, tmp, check_bounds);
}

__attribute__((noinline)) static int64_t hey_llvm_array_get_record_field_i64_ic_slow(
    HeyValue *collection, int64_t index, const char *key, size_t key_len,
    _Atomic uint64_t *ic, _Atomic uint64_t *ric, int64_t check_bounds) {
  if (collection != NULL && collection->kind == HEY_ARRAY &&
      collection->as.array_value != NULL && index >= 0 &&
      (uint64_t)index < (uint64_t)collection->as.array_value->count &&
      hey_json_array_repr(collection->as.array_value) == HEY_ARRAY_REPR_RECORD &&
      collection->as.array_value->storage.rec_buf != NULL && key != NULL) {
    const HeyRecordArrayBuf *buf = collection->as.array_value->storage.rec_buf;
    uint8_t sk = 0u;
    uint16_t foff = 0u;
    if (hey_record_array_find_slot(buf, key, key_len, &sk, &foff, ric)) {
      unsigned char *fp = hey_record_array_data(buf) + (size_t)index * (size_t)buf->elem_bytes + (size_t)foff;
      if (sk == HEY_FLAT_SLOT_I64) {
        int64_t iv;
        memcpy(&iv, fp, sizeof(iv));
        return iv;
      }
      if (sk == HEY_FLAT_SLOT_F64) {
        double fv;
        memcpy(&fv, fp, sizeof(fv));
        return (int64_t)fv;
      }
      if (sk == HEY_FLAT_SLOT_BOOL) return (*fp != 0u) ? 1 : 0;
      if (sk == HEY_FLAT_SLOT_NIL) return 0;
      return (int64_t)hey_llvm_value_to_i64((HeyValue *)(void *)fp);
    }
    if (!hey_json_is_builtin_dot_property(key, key_len) &&
        key[key_len] == '\0' && (key_len == 0 || memchr(key, '\0', key_len) == NULL)) {
      return 0;
    }
    HeyValue mat = hey_json_array_materialize_record_elem(collection->as.array_value, (size_t)index);
    void *mslots[] = {&mat};
    HeyFrameCleanup mframe;
    hey_frame_cleanup_push(&mframe, mslots, "V", 1);
    int64_t out = (int64_t)hey_llvm_field_dot_i64_ic(&mat, key, key_len, ic);
    hey_value_release(mat);
    mat = hey_nil();
    hey_frame_cleanup_pop(&mframe);
    return out;
  }
  HeyValue elem_tmp;
  HeyValue *elem = check_bounds
                     ? hey_llvm_index_read_index_borrowed_into(collection, (long)index, &elem_tmp)
                     : hey_llvm_json_get_index_borrowed_into(collection, (long)index, &elem_tmp);
  return hey_llvm_field_dot_i64_flat_ic(elem, key, key_len, ic, NULL);
}

HEY_ALWAYS_INLINE int64_t hey_llvm_array_get_record_field_i64_ic(
    HeyValue *collection, int64_t index, const char *key, size_t key_len,
    _Atomic uint64_t *ic, _Atomic uint64_t *ric, int64_t check_bounds) {
  if (__builtin_expect(collection != NULL && collection->kind == HEY_ARRAY &&
                       collection->as.array_value != NULL && index >= 0 &&
                       (uint64_t)index < (uint64_t)collection->as.array_value->count &&
                       hey_json_array_repr(collection->as.array_value) == HEY_ARRAY_REPR_RECORD &&
                       collection->as.array_value->storage.rec_buf != NULL && ric != NULL, 1)) {
    const HeyRecordArrayBuf *buf = collection->as.array_value->storage.rec_buf;
    uint64_t cached = atomic_load_explicit(ric, memory_order_relaxed);
    uint32_t want = (uint32_t)(cached >> 32);
    if (__builtin_expect(buf->layout_id != 0u && want == buf->layout_id &&
                         ((cached >> 16) & 0xffu) == HEY_FLAT_SLOT_I64, 1)) {
      unsigned char *fp = hey_record_array_data(buf) + (size_t)index * (size_t)buf->elem_bytes + (size_t)(cached & 0xffffu);
      int64_t iv;
      memcpy(&iv, fp, sizeof(iv));
      return iv;
    }
  }
  return hey_llvm_array_get_record_field_i64_ic_slow(collection, index, key, key_len, ic, ric, check_bounds);
}

__attribute__((noinline)) static HeyValue *hey_llvm_array_get_record_field_val_ic_slow(
    HeyValue *collection, int64_t index, const char *key, size_t key_len,
    _Atomic uint64_t *ic, _Atomic uint64_t *ric, int64_t check_bounds) {
  if (collection != NULL && collection->kind == HEY_ARRAY &&
      collection->as.array_value != NULL && index >= 0 &&
      (uint64_t)index < (uint64_t)collection->as.array_value->count &&
      hey_json_array_repr(collection->as.array_value) == HEY_ARRAY_REPR_RECORD &&
      collection->as.array_value->storage.rec_buf != NULL && key != NULL) {
    const HeyRecordArrayBuf *buf = collection->as.array_value->storage.rec_buf;
    uint8_t sk = 0u;
    uint16_t foff = 0u;
    if (hey_record_array_find_slot(buf, key, key_len, &sk, &foff, ric)) {
      unsigned char *fp = hey_record_array_data(buf) + (size_t)index * (size_t)buf->elem_bytes + (size_t)foff;
      if (sk == HEY_FLAT_SLOT_I64) {
        int64_t iv;
        memcpy(&iv, fp, sizeof(iv));
        return hey_llvm_box_int((long)iv);
      }
      if (sk == HEY_FLAT_SLOT_F64) {
        double fv;
        memcpy(&fv, fp, sizeof(fv));
        return hey_llvm_box_value(hey_float(fv));
      }
      if (sk == HEY_FLAT_SLOT_BOOL) return hey_llvm_box_value(hey_bool(*fp != 0u));
      if (sk == HEY_FLAT_SLOT_NIL) return hey_llvm_box_value(hey_nil());
      return hey_llvm_box_value(hey_value_clone(*(HeyValue *)(void *)fp));
    }
    if (!hey_json_is_builtin_dot_property(key, key_len) &&
        key[key_len] == '\0' && (key_len == 0 || memchr(key, '\0', key_len) == NULL)) {
      return hey_llvm_box_value(hey_nil());
    }
    HeyValue mat = hey_json_array_materialize_record_elem(collection->as.array_value, (size_t)index);
    void *mslots[] = {&mat};
    HeyFrameCleanup mframe;
    hey_frame_cleanup_push(&mframe, mslots, "V", 1);
    HeyValue *out = hey_llvm_field_get_ic(&mat, key, key_len, ic);
    hey_value_release(mat);
    mat = hey_nil();
    hey_frame_cleanup_pop(&mframe);
    return out;
  }
  HeyValue elem_tmp;
  HeyValue *elem = check_bounds
                     ? hey_llvm_index_read_index_borrowed_into(collection, (long)index, &elem_tmp)
                     : hey_llvm_json_get_index_borrowed_into(collection, (long)index, &elem_tmp);
  return hey_llvm_field_get_flat_ic(elem, key, key_len, ic, NULL);
}

HEY_ALWAYS_INLINE HeyValue *hey_llvm_array_get_record_field_val_ic(
    HeyValue *collection, int64_t index, const char *key, size_t key_len,
    _Atomic uint64_t *ic, _Atomic uint64_t *ric, int64_t check_bounds) {
  if (__builtin_expect(collection != NULL && collection->kind == HEY_ARRAY &&
                       collection->as.array_value != NULL && index >= 0 &&
                       (uint64_t)index < (uint64_t)collection->as.array_value->count &&
                       hey_json_array_repr(collection->as.array_value) == HEY_ARRAY_REPR_RECORD &&
                       collection->as.array_value->storage.rec_buf != NULL && ric != NULL, 1)) {
    const HeyRecordArrayBuf *buf = collection->as.array_value->storage.rec_buf;
    uint64_t cached = atomic_load_explicit(ric, memory_order_relaxed);
    uint32_t want = (uint32_t)(cached >> 32);
    if (__builtin_expect(buf->layout_id != 0u && want == buf->layout_id, 1)) {
      uint8_t sk = (uint8_t)((cached >> 16) & 0xffu);
      unsigned char *fp = hey_record_array_data(buf) + (size_t)index * (size_t)buf->elem_bytes + (size_t)(cached & 0xffffu);
      if (sk == HEY_FLAT_SLOT_I64) {
        int64_t iv;
        memcpy(&iv, fp, sizeof(iv));
        return hey_llvm_box_int((long)iv);
      }
      if (sk == HEY_FLAT_SLOT_F64) {
        double fv;
        memcpy(&fv, fp, sizeof(fv));
        return hey_llvm_box_value(hey_f64_to_value_unchecked(fv));
      }
      if (sk == HEY_FLAT_SLOT_BOOL) return hey_llvm_box_value(hey_bool(*fp != 0u));
    }
  }
  return hey_llvm_array_get_record_field_val_ic_slow(collection, index, key, key_len, ic, ric, check_bounds);
}

static inline unsigned char *hey_json_flat_owned_slot_ic_fast(
    HeyValue *object, _Atomic uint64_t *ic, uint8_t want_sk) {
  if (__builtin_expect(hey_rc_assert_enabled || hey_alloc_stats_enabled, 0)) return NULL;
  if (__builtin_expect(!object || object->box_refs != 0u || object->kind != HEY_JSON || !ic, 0)) return NULL;
  HeyJsonObject *record = object->as.json_value;
  if (__builtin_expect(!record || !hey_json_object_is_flat(record) || !hey_rc_object_is_unique(record), 0)) return NULL;
  uint64_t cached = atomic_load_explicit(ic, memory_order_relaxed);
  if (__builtin_expect((cached & (HEY_IC_APPEND_BIT | HEY_IC_FLAT_BIT)) == HEY_IC_FLAT_BIT, 1)) {
    uint32_t want_lid = (uint32_t)((cached >> 32) & 0x3fffffffu);
    uint8_t sk = (uint8_t)((cached >> 16) & 0xffu);
    const HeyFlatRecordDesc *desc = hey_json_flat_desc(record);
    if (__builtin_expect(desc && __atomic_load_n(&desc->layout_id, __ATOMIC_RELAXED) == want_lid && sk == want_sk, 1)) {
      return (unsigned char *)record + (cached & 0xffffu);
    }
  }
  return NULL;
}

static inline HeyValue *hey_json_owned_slot_ic_fast(
    HeyValue *object, const char *key, _Atomic uint64_t *ic, int *was_shaped_out) {
  if (__builtin_expect(hey_rc_assert_enabled || hey_alloc_stats_enabled, 0)) return NULL;
  if (__builtin_expect(!object || object->box_refs != 0 || object->kind != HEY_JSON || !key || !ic, 0)) return NULL;
  HeyJsonObject *record = object->as.json_value;
  if (__builtin_expect(!record || !hey_rc_object_is_unique(record), 0)) return NULL;
  uint64_t cached = atomic_load_explicit(ic, memory_order_relaxed);
  if ((cached & (HEY_IC_APPEND_BIT | HEY_IC_FLAT_BIT)) == 0) {
    uint32_t want_tag = (uint32_t)(cached >> 32);
    if (__builtin_expect(want_tag >= 2u && hey_json_object_ic_tag(record) == want_tag, 1)) {
      uint32_t slot = (uint32_t)cached;
      if (__builtin_expect(slot < record->count, 1)) {
        int shaped = (int)(want_tag & 1u);
        *was_shaped_out = shaped;
        return shaped ? &hey_json_shaped_values(record)[slot] : &record->entries[slot].value;
      }
    }
    return NULL;
  }
  if ((cached & HEY_IC_APPEND_BIT) == 0) return NULL;
  uint32_t want_parent = (uint32_t)((cached >> 32) & 0x7fffffffu);
  uint32_t child_shape = (uint32_t)cached;
  if (__builtin_expect(want_parent != 0 && !hey_json_object_is_shaped(record) && !hey_json_object_is_flat(record) &&
                       record->shape_id == want_parent && !record->index &&
                       record->count < record->capacity &&
                       record->count + 1u < HEY_JSON_INDEX_THRESHOLD &&
                       (record->count == 0 || record->keys_borrowed), 1)) {
    HeyJsonPair *pair = &record->entries[record->count++];
    pair->key = (char *)key;
    pair->value = hey_nil();
    record->keys_borrowed = 1;
    record->shape_id = child_shape;
    *was_shaped_out = 0;
    return &pair->value;
  }
  return NULL;
}

__attribute__((noinline)) static HeyValue hey_json_put_key_static_ic_slow(
    HeyValue collection, const char *key, size_t key_len, HeyValue value, _Atomic uint64_t *ic) {
  const char *safe_key = key ? key : "";
  if (collection.kind == HEY_JSON && collection.as.json_value) {
    hey_alloc_count(HEY_SHARD_JSON_PUT_KEY_FAST);
    collection = hey_rc_cow_unshare_object(collection);
    HeyJsonObject *obj = collection.as.json_value;
    uint32_t prev_shape = obj->shape_id;
    uint32_t prev_count = obj->count;
    hey_json_object_set_take_keyed(obj, safe_key, key_len, value, 1);
    if (ic && hey_json_object_is_flat(obj)) {
      int fslot = hey_json_flat_find_slot_range(obj, safe_key, key_len);
      if (fslot >= 0) {
        const HeyFlatRecordDesc *fdesc = hey_json_flat_desc(obj);
        uint32_t lid = __atomic_load_n(&fdesc->layout_id, __ATOMIC_RELAXED);
        uint8_t sk = fdesc->slot_kinds[fslot];
        if (lid > 0u && lid <= 0x3fffffffu &&
            (sk == HEY_FLAT_SLOT_I64 || sk == HEY_FLAT_SLOT_F64 || sk == HEY_FLAT_SLOT_BOOL)) {
          uint64_t packed = HEY_IC_FLAT_BIT | ((uint64_t)lid << 32) | ((uint64_t)sk << 16) | (uint64_t)fdesc->offsets[fslot];
          atomic_store_explicit(ic, packed, memory_order_relaxed);
        }
      }
    } else if (ic && prev_shape > 0 && prev_shape <= HEY_SHAPE_MAX_CACHED_ID &&
        obj->shape_id > 0 && obj->shape_id <= HEY_SHAPE_MAX_CACHED_ID && !hey_json_object_is_flat(obj)) {
      if (obj->count == prev_count) {
        uint32_t slot = 0;
        if (hey_json_find_value_slot_range(obj, safe_key, key_len, &slot)) {
          uint32_t tag = hey_json_object_ic_tag(obj);
          atomic_store_explicit(ic, ((uint64_t)tag << 32) | (uint64_t)slot, memory_order_relaxed);
        }
      } else if (obj->count == prev_count + 1u && !hey_json_object_is_shaped(obj) &&
                 obj->keys_borrowed && !obj->index && obj->count < HEY_JSON_INDEX_THRESHOLD) {
        atomic_store_explicit(ic, HEY_IC_APPEND_BIT | ((uint64_t)prev_shape << 32) | (uint64_t)obj->shape_id,
                              memory_order_relaxed);
      }
    }
    return collection;
  }
  return hey_json_put_key(collection, safe_key, value);
}

__attribute__((noinline)) static HeyValue *hey_llvm_json_put_key_i64_owned_ic_slow(
    HeyValue *object, const char *key, size_t key_len, long value, _Atomic uint64_t *ic) {
  if (!object) return hey_llvm_box_value(hey_nil());
  object = hey_box_cow_unshare(object);
  hey_box_assert_sole(object, __func__);
  hey_box_store(object, hey_json_put_key_static_ic_slow(*object, key, key_len, hey_int(value), ic));
  return object;
}

HEY_ALWAYS_INLINE HeyValue *hey_llvm_json_put_key_i64_owned_ic(
    HeyValue *object, const char *key, size_t key_len, long value, _Atomic uint64_t *ic) {
  unsigned char *fslot = hey_json_flat_owned_slot_ic_fast(object, ic, HEY_FLAT_SLOT_I64);
  if (__builtin_expect(fslot != NULL, 1)) {
    int64_t iv = (int64_t)value;
    memcpy(fslot, &iv, sizeof(iv));
    return object;
  }
  int was_shaped = 0;
  HeyValue *slot = hey_json_owned_slot_ic_fast(object, key, ic, &was_shaped);
  if (__builtin_expect(slot != NULL, 1)) {
    if (!was_shaped) hey_json_owned_overwrite_count();
    hey_json_owned_overwrite(slot, hey_int(value));
    return object;
  }
  return hey_llvm_json_put_key_i64_owned_ic_slow(object, key, key_len, value, ic);
}

__attribute__((noinline)) static HeyValue *hey_llvm_json_put_key_f64_owned_ic_slow(
    HeyValue *object, const char *key, size_t key_len, double value, _Atomic uint64_t *ic) {
  if (!object) return hey_llvm_box_value(hey_nil());
  HeyValue fv = hey_float(value);
  object = hey_box_cow_unshare(object);
  hey_box_assert_sole(object, __func__);
  hey_box_store(object, hey_json_put_key_static_ic_slow(*object, key, key_len, fv, ic));
  return object;
}

HEY_ALWAYS_INLINE HeyValue *hey_llvm_json_put_key_f64_owned_ic(
    HeyValue *object, const char *key, size_t key_len, double value, _Atomic uint64_t *ic) {
  if (__builtin_expect(isfinite(value), 1)) {
    unsigned char *fslot = hey_json_flat_owned_slot_ic_fast(object, ic, HEY_FLAT_SLOT_F64);
    if (__builtin_expect(fslot != NULL, 1)) {
      memcpy(fslot, &value, sizeof(value));
      return object;
    }
    int was_shaped = 0;
    HeyValue *slot = hey_json_owned_slot_ic_fast(object, key, ic, &was_shaped);
    if (__builtin_expect(slot != NULL, 1)) {
      if (!was_shaped) hey_json_owned_overwrite_count();
      hey_json_owned_overwrite(slot, hey_f64_to_value_unchecked(value));
      return object;
    }
  }
  return hey_llvm_json_put_key_f64_owned_ic_slow(object, key, key_len, value, ic);
}

__attribute__((noinline)) static HeyValue *hey_llvm_json_put_key_value_owned_take_ic_slow(
    HeyValue *object, const char *key, size_t key_len, HeyValue *value, _Atomic uint64_t *ic) {
  if (__builtin_expect(object && value && value != object && hey_box_is_sole(object), 1)) {
    HEY_VALUE_SEMANTICS_VIOLATION_SITE(value);
    unsigned int vrefs = value->box_refs;
    if (__builtin_expect(vrefs == 0u || (vrefs >= HEY_IMMORTAL_REFS32 && value->kind == HEY_INT), 1)) {
      HeyValue taken = *value;
      taken.box_refs = 0u;
      if (vrefs == 0u) hey_box_cell_retire(value);
      hey_box_assert_sole(object, __func__);
      hey_box_store(object, hey_json_put_key_static_ic_slow(*object, key, key_len, taken, ic));
      return object;
    }
  }
  if (!object || !value) {
    if (value && value != object) hey_llvm_release_value_ptr(value);
    return object ? object : hey_llvm_box_value(hey_nil());
  }
  HEY_VALUE_SEMANTICS_VIOLATION_SITE(value);
  if (value == object) {
    HeyValue cloned = hey_value_clone(*value);
    cloned.box_refs = 0u;
    object = hey_box_cow_unshare(object);
    hey_box_assert_sole(object, __func__);
    if (object != value) hey_llvm_release_value_ptr(value);
    hey_box_store(object, hey_json_put_key_static_ic_slow(*object, key, key_len, cloned, ic));
    return object;
  }
  object = hey_box_cow_unshare(object);
  HeyValue taken = {0};
  if (!hey_box_is_sole(value)) {
    taken = hey_value_clone(*value);
    taken.box_refs = 0u;
    hey_llvm_release_value_ptr(value);
  } else {
    taken = *value;
    taken.box_refs = 0u;
    hey_box_cell_retire(value);
  }
  hey_box_assert_sole(object, __func__);
  hey_box_store(object, hey_json_put_key_static_ic_slow(*object, key, key_len, taken, ic));
  return object;
}

HEY_ALWAYS_INLINE HeyValue *hey_llvm_json_put_key_value_owned_take_ic(
    HeyValue *object, const char *key, size_t key_len, HeyValue *value, _Atomic uint64_t *ic) {
  if (__builtin_expect(object && value && value != object && object->box_refs == 0u &&
                       !hey_rc_assert_enabled && !hey_alloc_stats_enabled, 1)) {
    unsigned int vrefs = value->box_refs;
    if (__builtin_expect(vrefs == 0u || (vrefs >= HEY_IMMORTAL_REFS32 && value->kind == HEY_INT), 1)) {
      if (__builtin_expect(object->kind == HEY_JSON && object->as.json_value != NULL && ic != NULL, 1)) {
        HeyJsonObject *record = object->as.json_value;
        if (__builtin_expect(hey_rc_object_is_unique(record), 1)) {
          uint64_t cached = atomic_load_explicit(ic, memory_order_relaxed);
          if (__builtin_expect((cached & (HEY_IC_APPEND_BIT | HEY_IC_FLAT_BIT)) == HEY_IC_FLAT_BIT, 1)) {
            if (__builtin_expect(hey_json_object_is_flat(record), 1)) {
              uint32_t want_lid = (uint32_t)((cached >> 32) & 0x3fffffffu);
              uint8_t sk = (uint8_t)((cached >> 16) & 0xffu);
              const HeyFlatRecordDesc *desc = hey_json_flat_desc(record);
              if (__builtin_expect(desc && __atomic_load_n(&desc->layout_id, __ATOMIC_RELAXED) == want_lid, 1)) {
                unsigned char *fslot = (unsigned char *)record + (cached & 0xffffu);
                if (sk == HEY_FLAT_SLOT_I64 && value->kind == HEY_INT) {
                  int64_t iv = (int64_t)value->as.int_value;
                  if (vrefs == 0u) hey_box_cell_retire(value);
                  memcpy(fslot, &iv, sizeof(iv));
                  return object;
                }
                if (sk == HEY_FLAT_SLOT_F64 && value->kind == HEY_FLOAT) {
                  double fv = value->as.float_value;
                  if (vrefs == 0u) hey_box_cell_retire(value);
                  memcpy(fslot, &fv, sizeof(fv));
                  return object;
                }
                if (sk == HEY_FLAT_SLOT_BOOL && value->kind == HEY_BOOL) {
                  unsigned char bv = value->as.bool_value ? 1u : 0u;
                  if (vrefs == 0u) hey_box_cell_retire(value);
                  *fslot = bv;
                  return object;
                }
              }
            }
          } else {
            int was_shaped = 0;
            HeyValue *slot = hey_json_owned_slot_ic_fast(object, key, ic, &was_shaped);
            if (__builtin_expect(slot != NULL, 1)) {
              HeyValue taken = *value;
              taken.box_refs = 0u;
              if (!was_shaped) hey_json_owned_overwrite_count();
              if (vrefs == 0u) hey_box_cell_retire(value);
              hey_json_owned_overwrite(slot, taken);
              return object;
            }
          }
        }
      }
    }
  }
  return hey_llvm_json_put_key_value_owned_take_ic_slow(object, key, key_len, value, ic);
}

__attribute__((noinline)) static HeyValue *hey_llvm_json_put_key_bool_owned_ic_slow(
    HeyValue *object, const char *key, size_t key_len, int64_t value, _Atomic uint64_t *ic) {
  if (!object) return hey_llvm_box_value(hey_nil());
  HeyValue bv = hey_bool(value != 0);
  object = hey_box_cow_unshare(object);
  hey_box_assert_sole(object, __func__);
  hey_box_store(object, hey_json_put_key_static_ic_slow(*object, key, key_len, bv, ic));
  return object;
}

HEY_ALWAYS_INLINE HeyValue *hey_llvm_json_put_key_bool_owned_ic(
    HeyValue *object, const char *key, size_t key_len, int64_t value, _Atomic uint64_t *ic) {
  unsigned char *fslot = hey_json_flat_owned_slot_ic_fast(object, ic, HEY_FLAT_SLOT_BOOL);
  if (__builtin_expect(fslot != NULL, 1)) {
    *fslot = value ? 1u : 0u;
    return object;
  }
  int was_shaped = 0;
  HeyValue *slot = hey_json_owned_slot_ic_fast(object, key, ic, &was_shaped);
  if (__builtin_expect(slot != NULL, 1)) {
    if (!was_shaped) hey_json_owned_overwrite_count();
    hey_json_owned_overwrite(slot, hey_bool(value != 0));
    return object;
  }
  return hey_llvm_json_put_key_bool_owned_ic_slow(object, key, key_len, value, ic);
}

HeyValue *hey_llvm_json_put_key_str_owned_ic(HeyValue *object, const char *key, size_t key_len, const HeyStr *value, _Atomic uint64_t *ic) {
  if (!object || !value) return hey_llvm_box_value(hey_nil());
  object = hey_box_cow_unshare(object);
  HeyValue sv = {0};
  hey_value_set_str_consume(&sv, hey_str_to_owned(value));
  int was_shaped = 0;
  HeyValue *slot = hey_json_owned_slot_ic_fast(object, key, ic, &was_shaped);
  if (__builtin_expect(slot != NULL, 1)) {
    if (!was_shaped) hey_json_owned_overwrite_count();
    hey_json_owned_overwrite(slot, sv);
    return object;
  }
  hey_box_assert_sole(object, __func__);
  hey_box_store(object, hey_json_put_key_static_ic_slow(*object, key, key_len, sv, ic));
  return object;
}

HeyValue *hey_llvm_json_put_key_value_owned_ic(HeyValue *object, const char *key, size_t key_len, HeyValue *value, _Atomic uint64_t *ic) {
  if (!object || !value) return hey_llvm_box_value(hey_nil());
  HEY_VALUE_SEMANTICS_VIOLATION_SITE(value);
  int same_self = (value == object);
  object = hey_box_cow_unshare(object);
  int was_shaped = 0;
  HeyValue *slot = (!same_self && value != object) ? hey_json_owned_slot_ic_fast(object, key, ic, &was_shaped) : NULL;
  if (__builtin_expect(slot != NULL, 1)) {
    if (!was_shaped) hey_json_owned_overwrite_count();
    hey_json_owned_overwrite(slot, hey_value_clone(*value));
    return object;
  }
  hey_box_assert_sole(object, __func__);
  hey_box_store(object, hey_json_put_key_static_ic_slow(*object, key, key_len, hey_value_clone(*value), ic));
  return object;
}

/* f64 twin of hey_llvm_value_to_i64: the unbox coercion for a boxed value reaching an unboxed
   double context. FLOAT reads through; INT/BOOL widen; a numeric string parses; everything else
   is 0.0. Mirrors value_to_i64's borrow-peek and kind order so the two ABIs stay symmetric. */
HEY_RT_INTERNAL double hey_rt_value_to_f64(HeyValue *value) {
  HeyValue viewed;
  if (!value) return 0.0;
  viewed = *value;
  value = &viewed;
  if (value->kind == HEY_FLOAT) return value->as.float_value;
  if (value->kind == HEY_INT) return (double)value->as.int_value;
  if (value->kind == HEY_BOOL) return value->as.bool_value ? 1.0 : 0.0;
if (value->kind == HEY_STRING) {
  char scratch[13], *heap = NULL;
  HeyStr vs = hey_value_to_heystr_borrowed(value);
  const char *text = hey_str_cstr(&vs, scratch, sizeof scratch, &heap);
  double converted = strtod(text, NULL);
  free(heap);
  return converted;
}
  return 0.0;
}

/* Allocation-free equivalent of to_i64(json_get_index_value(a,i)): element is BORROWED (nothing to free), coercion delegated to hey_llvm_value_to_i64. */
HEY_RT_INTERNAL long hey_rt_json_get_index_i64(HeyValue *collection, long index) {
  long range_start = 0, range_stop = 0;
  if (collection && hey_range_bounds(collection, &range_start, &range_stop)) {
    long length = range_stop > range_start ? range_stop - range_start : 0;
    long norm = index < 0 ? length + index : index;
    return (norm >= 0 && norm < length) ? range_start + norm : 0;
  }
  if (!collection || collection->kind != HEY_ARRAY || !collection->as.array_value ||
      index < 0 || (size_t)index >= collection->as.array_value->count) {
    return 0;
  }
  HeyJsonArray *array = collection->as.array_value;
  HeyArrayRepr repr = hey_json_array_repr(array);
  if (repr == HEY_ARRAY_REPR_I64) {
#if LONG_MAX >= INT64_MAX
    return (long)array->storage.i64_items[(size_t)index];
#else
    int64_t v = array->storage.i64_items[(size_t)index];
    if (v < (int64_t)LONG_MIN || v > (int64_t)LONG_MAX) {
      hey_runtime_error("integer does not fit in 64 bits where a 64-bit integer is required");
      return 0;
    }
    return (long)v;
#endif
  }
  if (repr == HEY_ARRAY_REPR_F64) {
    return (long)array->storage.f64_items[(size_t)index];
  }
  if (repr == HEY_ARRAY_REPR_BOOL) {
    HeyValue bv = hey_bool(array->storage.bool_items[(size_t)index] != 0);
    return hey_llvm_value_to_i64(&bv);
  }
  if (repr == HEY_ARRAY_REPR_RECORD) return 0;
  return hey_llvm_value_to_i64(&array->storage.items[(size_t)index]);
}

/* The subscript read twins of the two reads above: a List or Bytes position outside the value fails the unit with
 * kind index (hey_llvm_index_read_index_value); every other read answers what they answer. */
HEY_RT_INTERNAL long hey_rt_index_read_index_i64(HeyValue *collection, long index) {
  if (!hey_index_position_in_range(collection, index)) return 0;
  return hey_rt_json_get_index_i64(collection, index);
}

HEY_RT_INTERNAL double hey_rt_index_read_index_f64(HeyValue *collection, long index) {
  if (!hey_index_position_in_range(collection, index)) return 0.0;
  return hey_rt_json_get_index_f64(collection, index);
}

/* MILESTONE C: the double twin of hey_rt_json_get_index_i64 -- the cold path of the inline
   guarded f64 element read. Element is BORROWED (nothing to free), coercion via value_to_f64. */
HEY_RT_INTERNAL double hey_rt_json_get_index_f64(HeyValue *collection, long index) {
  long range_start = 0, range_stop = 0;
  if (collection && hey_range_bounds(collection, &range_start, &range_stop)) {
    long length = range_stop > range_start ? range_stop - range_start : 0;
    return (index >= 0 && index < length) ? (double)(range_start + index) : 0.0;
  }
  if (!collection || collection->kind != HEY_ARRAY || !collection->as.array_value ||
      index < 0 || (size_t)index >= collection->as.array_value->count) {
    return 0.0;
  }
  HeyJsonArray *array = collection->as.array_value;
  HeyArrayRepr repr = hey_json_array_repr(array);
  if (repr == HEY_ARRAY_REPR_F64) return array->storage.f64_items[(size_t)index];
  if (repr == HEY_ARRAY_REPR_I64) return (double)array->storage.i64_items[(size_t)index];
  if (repr == HEY_ARRAY_REPR_BOOL) {
    HeyValue bv = hey_bool(array->storage.bool_items[(size_t)index] != 0);
    return hey_rt_value_to_f64(&bv);
  }
  if (repr == HEY_ARRAY_REPR_RECORD) {
    HeyValue mv = hey_json_array_materialize_record_elem(array, (size_t)index);
    double out = hey_rt_value_to_f64(&mv);
    hey_value_release(mv);
    return out;
  }
  return hey_rt_value_to_f64(&array->storage.items[(size_t)index]);
}

/* ---- MIR Runtime Checked & Lazy-MI Cleanup Helpers ---- */

HeyValue *hey_mir_rt_check_bytes(HeyValue *val) {
  if (__builtin_expect(val != NULL && ((uintptr_t)val & 1u) == 0u && val->kind == HEY_BYTES, 1)) return val;
  hey_runtime_fail(HEY_FAILURE_CONVERSION, "expected Bytes");
  return NULL;
}

HeyValue *hey_mir_rt_check_array(HeyValue *val) {
  if (__builtin_expect(val != NULL && ((uintptr_t)val & 1u) == 0u && val->kind == HEY_ARRAY, 1)) return val;
  hey_runtime_fail(HEY_FAILURE_CONVERSION, "expected Array");
  return NULL;
}

HeyValue *hey_mir_rt_check_object(HeyValue *val) {
  if (__builtin_expect(val != NULL && ((uintptr_t)val & 1u) == 0u && val->kind == HEY_JSON, 1)) return val;
  hey_runtime_fail(HEY_FAILURE_CONVERSION, "expected Object");
  return NULL;
}

HeyValue *hey_mir_rt_check_range(HeyValue *val) {
  if (__builtin_expect(val != NULL && ((uintptr_t)val & 1u) == 0u && val->kind == HEY_JSON, 1)) return val;
  hey_runtime_fail(HEY_FAILURE_CONVERSION, "expected Range");
  return NULL;
}

double hey_mir_rt_check_f64_finite(double val) {
  if (__builtin_expect(__builtin_fabs(val) < __builtin_inf(), 1)) {
    return val;
  }
  hey_llvm_fail_float_not_finite();
  return 0.0;
}

double hey_mir_rt_check_f64_div(double d) {
  if (__builtin_expect(d != 0.0, 1)) {
    return d;
  }
  hey_llvm_fail_float_zero_divisor();
  return 1.0;
}

void hey_mir_rt_extract_range_i64(HeyValue *r, int64_t *out_start, int64_t *out_stop) {
  int64_t sv = (int64_t)hey_llvm_json_get_key_i64(r, HEY_SDS("start"));
  int64_t er = (int64_t)hey_llvm_json_get_key_i64(r, HEY_SDS("stop"));
  HeyValue *exp = hey_llvm_json_plain_property_borrowed_value(r, "exclusive");
  int64_t exi = hey_llvm_truthy_i64(exp);
  *out_start = sv;
  *out_stop = (exi != 0) ? er : (er == INT64_MAX ? INT64_MAX : er + 1);
}

void hey_mir_rt_unbox_range_i64(HeyValue *val, int64_t *out_start, int64_t *out_stop) {
  HeyValue *r = hey_mir_rt_check_range(val);
  if (!r) {
    *out_start = 0;
    *out_stop = 0;
    return;
  }
  hey_mir_rt_extract_range_i64(r, out_start, out_stop);
}

__attribute__((noinline)) void hey_mir_rt_bounds_fail(long index, long count) {
  hey_index_outside_fail(index, count >= 0 ? (size_t)count : 0U, "Range");
}

int64_t hey_mir_rt_range_index_i64(int64_t start, int64_t stop_excl, int64_t index) {
  uint64_t len = stop_excl > start ? (uint64_t)stop_excl - (uint64_t)start : 0ULL;
  uint64_t norm = index < 0 ? len + (uint64_t)index : (uint64_t)index;
  if (__builtin_expect(norm < len, 1)) {
    return (int64_t)((uint64_t)start + norm);
  }
  hey_mir_rt_bounds_fail((long)index, (long)len);
  return 0;
}

__attribute__((noinline)) static void hey_mir_rt_lazy_mi_cf_pop_slow(HeyFrameCleanup *cf) {
  hey_frame_cleanup_pop(cf);
}

void hey_mir_rt_lazy_mi_cf_pop(HeyFrameCleanup *cf, uint8_t *pushed) {
  if (__builtin_expect(*pushed != 0, 0)) {
    hey_mir_rt_lazy_mi_cf_pop_slow(cf);
  }
}

void hey_mir_rt_lazy_mi_cslot_clear(HeyValue **cslot, uint8_t *pushed) {
  if (__builtin_expect(*pushed != 0, 0)) {
    *cslot = NULL;
  }
}

__attribute__((noinline)) static void hey_mir_rt_lazy_mi_cslot_store_slow(
    HeyValue *val, HeyValue **cslot, uint8_t *pushed,
    HeyFrameCleanup *cf, void *const *cslots, const char *kinds, int64_t scount) {
  uintptr_t w = (uintptr_t)val;
  if ((w & 1u) == 0u && w != 0u) {
    if (!*pushed) {
      hey_frame_cleanup_push(cf, cslots, kinds, (long)scount);
      *pushed = 1u;
    }
    *cslot = val;
  } else if (*pushed) {
    *cslot = NULL;
  }
}

void hey_mir_rt_lazy_mi_cslot_store(HeyValue *val, HeyValue **cslot, uint8_t *pushed,
                                    HeyFrameCleanup *cf, void *const *cslots,
                                    const char *kinds, int64_t scount) {
  if (__builtin_expect((((uintptr_t)val & 1u) != 0u) && (*pushed == 0), 1)) return;
  hey_mir_rt_lazy_mi_cslot_store_slow(val, cslot, pushed, cf, cslots, kinds, scount);
}

void hey_mir_rt_lazy_mi_cslot_clear_idx(int64_t slot_idx, HeyValue **cslot_buf, uint8_t *pushed) {
  if (__builtin_expect(*pushed != 0, 0)) {
    cslot_buf[slot_idx] = NULL;
  }
}

__attribute__((noinline)) static void hey_mir_rt_lazy_mi_cslot_store_idx_slow(
    HeyValue *val, int64_t slot_idx, HeyValue **cslot_buf, uint8_t *pushed,
    HeyFrameCleanup *cf, void **cslots, const char *kinds, int64_t scount) {
  uintptr_t w = (uintptr_t)val;
  if ((w & 1u) == 0u && w != 0u) {
    if (!*pushed) {
      for (int64_t i = 0; i < scount; i++) {
        cslot_buf[i] = NULL;
        cslots[i] = &cslot_buf[i];
      }
      hey_frame_cleanup_push(cf, cslots, kinds, (long)scount);
      *pushed = 1u;
    }
    cslot_buf[slot_idx] = val;
  } else if (*pushed) {
    cslot_buf[slot_idx] = NULL;
  }
}

void hey_mir_rt_lazy_mi_cslot_store_idx(HeyValue *val, int64_t slot_idx, HeyValue **cslot_buf,
                                        uint8_t *pushed, HeyFrameCleanup *cf, void **cslots,
                                        const char *kinds, int64_t scount) {
  if (__builtin_expect((((uintptr_t)val & 1u) != 0u) && (*pushed == 0), 1)) return;
  hey_mir_rt_lazy_mi_cslot_store_idx_slow(val, slot_idx, cslot_buf, pushed, cf, cslots, kinds, scount);
}

static pthread_mutex_t hey_cagg_init_mutex = PTHREAD_MUTEX_INITIALIZER;
static HeyValue ***hey_cagg_slots = NULL;
static size_t hey_cagg_slots_count = 0;
static size_t hey_cagg_slots_cap = 0;

static void hey_cagg_set_immortal_recursive(HeyValue *val, int immortal) {
  if (!val) return;
  if (immortal && val->kind == HEY_STRING) {
    if (hey_value_str_is_owned_sds(val)) {
      HeyStringBacking *b = hey_sds_header(hey_string_value_data(val));
      if (!hey_string_backing_is_permanent(b)) {
        atomic_fetch_or_explicit(&b->refs, HEY_STR_IMMORTAL_REFS, memory_order_release);
      }
    }
    return;
  }
  if (val->kind == HEY_JSON && val->as.json_value) {
    HeyJsonObject *obj = val->as.json_value;
    if (hey_json_object_is_flat(obj)) {
      const HeyFlatRecordDesc *desc = hey_json_flat_desc(obj);
      if ((desc->flags & 1u) != 0u) {
        for (uint32_t i = 0; i < obj->count; i++) {
          if (desc->slot_kinds[i] == HEY_FLAT_SLOT_VALUE) {
            HeyValue *sv = (HeyValue *)(void *)((unsigned char *)obj + desc->offsets[i]);
            hey_cagg_set_immortal_recursive(sv, immortal);
          }
        }
      }
    } else if (!hey_json_object_is_shaped(obj)) {
      for (uint32_t i = 0; i < obj->count; i++) {
        if (immortal && !obj->keys_borrowed && obj->entries[i].key) {
          HeyStringBacking *kb = hey_sds_header(obj->entries[i].key);
          if (!hey_string_backing_is_permanent(kb)) {
            atomic_fetch_or_explicit(&kb->refs, HEY_STR_IMMORTAL_REFS, memory_order_release);
          }
        }
        hey_cagg_set_immortal_recursive(&obj->entries[i].value, immortal);
      }
    } else {
      HeyValue *vals = hey_json_shaped_values(obj);
      for (uint32_t i = 0; i < obj->count; i++) {
        hey_cagg_set_immortal_recursive(&vals[i], immortal);
      }
    }
    __atomic_store_n(&obj->refs, immortal ? HEY_IMMORTAL_REFS32 : 1u, __ATOMIC_RELAXED);
  } else if (val->kind == HEY_ARRAY && val->as.array_value) {
    HeyJsonArray *arr = val->as.array_value;
    HeyArrayRepr imm_repr = hey_json_array_repr(arr);
    if (immortal && imm_repr == HEY_ARRAY_REPR_RECORD && arr->storage.rec_buf) {
      hey_json_array_ensure_boxed(arr);
      imm_repr = hey_json_array_repr(arr);
    }
    if (imm_repr == HEY_ARRAY_REPR_BOXED && arr->storage.items) {
      for (size_t i = 0; i < arr->count; i++) {
        hey_cagg_set_immortal_recursive(&arr->storage.items[i], immortal);
      }
    } else if (imm_repr == HEY_ARRAY_REPR_RECORD && arr->storage.rec_buf && arr->storage.rec_buf->has_managed) {
      const HeyRecordArrayBuf *buf = arr->storage.rec_buf;
      unsigned char *base = hey_record_array_data(buf);
      if (buf->desc) {
        const HeyFlatRecordDesc *desc = buf->desc;
        for (size_t i = 0; i < arr->count; i++) {
          unsigned char *row = base + i * (size_t)buf->elem_bytes;
          for (uint32_t k = 0; k < buf->field_count; k++) {
            if (desc->slot_kinds[k] == HEY_FLAT_SLOT_VALUE) {
              hey_cagg_set_immortal_recursive((HeyValue *)(void *)(row + desc->offsets[k] - HEY_JSON_SHAPED_VALUES_OFFSET), immortal);
            }
          }
        }
      } else {
        HeyValue *vals = (HeyValue *)(void *)base;
        size_t total = arr->count * (size_t)buf->field_count;
        for (size_t i = 0; i < total; i++) hey_cagg_set_immortal_recursive(&vals[i], immortal);
      }
    }
    __atomic_store_n(&arr->refs, immortal ? HEY_IMMORTAL_REFS_SZ : (size_t)1u, __ATOMIC_RELAXED);
  } else if (immortal && (val->kind == HEY_CALLABLE || val->kind == HEY_ACTOR_DEFINITION) && val->as.callable_value) {
    atomic_fetch_or_explicit(&val->as.callable_value->refs, HEY_IMMORTAL_REFS_SZ, memory_order_release);
    hey_cagg_set_immortal_recursive(&val->as.callable_value->environment, 1);
  }
}

HEY_RT_INTERNAL void hey_value_share_immortal(HeyValue *value) {
  if (!value) return;
  hey_value_prepare_global_share(value);
  hey_cagg_set_immortal_recursive(value, 1);
}

static uint32_t hey_cagg_read_u32(const uint8_t *p, size_t *pos, size_t len, int *ok) {
  if (*pos + 4u > len) { *ok = 0; return 0u; }
  size_t i = *pos;
  *pos = i + 4u;
  return (uint32_t)p[i] | ((uint32_t)p[i + 1] << 8) | ((uint32_t)p[i + 2] << 16) | ((uint32_t)p[i + 3] << 24);
}

static int64_t hey_cagg_read_i64_le(const uint8_t *p, size_t *pos, size_t len, int *ok) {
  if (*pos + 8u > len) { *ok = 0; return 0; }
  size_t i = *pos;
  *pos = i + 8u;
  uint64_t u = (uint64_t)p[i] | ((uint64_t)p[i + 1] << 8) | ((uint64_t)p[i + 2] << 16) | ((uint64_t)p[i + 3] << 24) |
               ((uint64_t)p[i + 4] << 32) | ((uint64_t)p[i + 5] << 40) | ((uint64_t)p[i + 6] << 48) | ((uint64_t)p[i + 7] << 56);
  return (int64_t)u;
}

static double hey_cagg_read_f64_be(const uint8_t *p, size_t *pos, size_t len, int *ok) {
  if (*pos + 8u > len) { *ok = 0; return 0.0; }
  size_t i = *pos;
  *pos = i + 8u;
  uint64_t u = ((uint64_t)p[i] << 56) | ((uint64_t)p[1 + i] << 48) | ((uint64_t)p[2 + i] << 40) | ((uint64_t)p[3 + i] << 32) |
               ((uint64_t)p[4 + i] << 24) | ((uint64_t)p[5 + i] << 16) | ((uint64_t)p[6 + i] << 8) | (uint64_t)p[7 + i];
  union { uint64_t u; double d; } pun = { u };
  return pun.d;
}

static HeyValue hey_cagg_decode_val(const uint8_t *p, size_t *pos, size_t len, int *ok);

static HeyValue hey_cagg_decode_typed_array(uint8_t akind, uint32_t cnt, const uint8_t *p, size_t *pos, size_t len, int *ok) {
  HeyValue *abox = hey_llvm_json_array_literal_seed_value((long)cnt);
  for (uint32_t i = 0; i < cnt && *ok; i++) {
    if (*pos >= len) { *ok = 0; break; }
    uint8_t etag = p[(*pos)++];
    if (akind == 1u && etag == 3u) {
      abox = hey_llvm_array_push_i64_owned(abox, hey_cagg_read_i64_le(p, pos, len, ok));
    } else if (akind == 2u && etag == 4u) {
      abox = hey_llvm_array_push_f64_owned(abox, hey_cagg_read_f64_be(p, pos, len, ok));
    } else if (akind == 3u && (etag == 1u || etag == 2u)) {
      abox = hey_llvm_array_push_bool_owned(abox, etag == 2u ? 1 : 0);
    } else {
      *ok = 0;
    }
  }
  HeyValue out = *abox;
  out.box_refs = 0;
  hey_box_cell_retire(abox);
  return out;
}

static HeyValue hey_cagg_decode_val(const uint8_t *p, size_t *pos, size_t len, int *ok) {
  if (!*ok || *pos >= len) { *ok = 0; return hey_nil(); }
  uint8_t tag = p[(*pos)++];
  if (tag == 0u) return hey_nil();
  if (tag == 1u) return hey_bool(0);
  if (tag == 2u) return hey_bool(1);
  if (tag == 3u) return hey_i64_to_value(hey_cagg_read_i64_le(p, pos, len, ok));
  if (tag == 4u) return hey_float(hey_cagg_read_f64_be(p, pos, len, ok));
  if (tag == 5u) {
    uint32_t slen = hey_cagg_read_u32(p, pos, len, ok);
    if (!*ok || *pos + (size_t)slen > len) { *ok = 0; return hey_nil(); }
    const char *s = (const char *)(p + *pos);
    *pos += (size_t)slen;
    return hey_string_from_range(s, (size_t)slen);
  }
  if (tag == 6u) {
    if (*pos >= len) { *ok = 0; return hey_nil(); }
    uint8_t akind = p[(*pos)++];
    uint32_t cnt = hey_cagg_read_u32(p, pos, len, ok);
    if (!*ok) return hey_nil();
    if (akind >= 1u && akind <= 3u) return hey_cagg_decode_typed_array(akind, cnt, p, pos, len, ok);
    HeyJsonArray *arr = hey_json_array_new();
    for (uint32_t i = 0; i < cnt && *ok; i++) hey_json_array_append_take(arr, hey_cagg_decode_val(p, pos, len, ok));
    return hey_json_array_value_take(arr);
  }
  if (tag == 7u) {
    uint32_t cnt = hey_cagg_read_u32(p, pos, len, ok);
    HeyJsonObject *obj = hey_json_object_new();
    for (uint32_t i = 0; i < cnt && *ok; i++) {
      uint32_t klen = hey_cagg_read_u32(p, pos, len, ok);
      if (!*ok || *pos + (size_t)klen > len) { *ok = 0; break; }
      const char *kptr = (const char *)(p + *pos);
      *pos += (size_t)klen;
      hey_json_object_set_take_range(obj, kptr, (size_t)klen, hey_cagg_decode_val(p, pos, len, ok));
    }
    return hey_json_value_take(obj);
  }
  *ok = 0;
  return hey_nil();
}

__attribute__((noinline)) void *hey_mir_rt_cagg_init(void *slot_ptr, const void *desc, int64_t len) {
  if (!slot_ptr) return NULL;
  HeyValue **slot = (HeyValue **)slot_ptr;
  pthread_mutex_lock(&hey_cagg_init_mutex);
  HeyValue *existing = __atomic_load_n(slot, __ATOMIC_ACQUIRE);
  if (existing) {
    pthread_mutex_unlock(&hey_cagg_init_mutex);
    return existing;
  }
  HeyRegionSuspend saved_region = hey_region_suspend_begin();
  size_t pos = 0;
  int ok = (desc != NULL && len > 0);
  HeyValue built = hey_cagg_decode_val((const uint8_t *)desc, &pos, len > 0 ? (size_t)len : 0u, &ok);
  HeyValue *box = hey_llvm_box_value(built);
  hey_value_prepare_global_share(box);
  hey_cagg_set_immortal_recursive(box, 1);
  __atomic_store_n(&box->box_refs, HEY_IMMORTAL_REFS32, __ATOMIC_RELAXED);
  hey_region_suspend_end(saved_region);
  if (hey_cagg_slots_count == hey_cagg_slots_cap) {
    size_t next_cap = hey_cagg_slots_cap ? hey_cagg_slots_cap * 2u : 64u;
    HeyValue ***grown = (HeyValue ***)realloc(hey_cagg_slots, next_cap * sizeof(HeyValue **));
    if (grown) {
      hey_cagg_slots = grown;
      hey_cagg_slots_cap = next_cap;
    }
  }
  if (hey_cagg_slots_count < hey_cagg_slots_cap) {
    hey_rt_containers_ensure_ops();
    hey_cagg_slots[hey_cagg_slots_count++] = slot;
  }
  __atomic_store_n(slot, box, __ATOMIC_RELEASE);
  pthread_mutex_unlock(&hey_cagg_init_mutex);
  return box;
}

void *hey_mir_rt_cagg_load(void *cagg, int64_t len) {
  void *cached = __atomic_load_n((void **)cagg, __ATOMIC_ACQUIRE);
  if (__builtin_expect(cached != NULL, 1)) return cached;
  return hey_mir_rt_cagg_init(cagg, (const unsigned char *)cagg + 8, len);
}

int64_t hey_mir_rt_pre_arr(HeyValue *c, int64_t elem_kind, int64_t mut, int64_t *out_cnt, void **out_items) {
  if (__builtin_expect(c == NULL || ((uintptr_t)c & 1u) != 0u, 0)) return 0;
  if (mut) {
    if (__builtin_expect(hey_array_fast_bypass ||
                         atomic_load_explicit(&hey_concurrent_user_threads, memory_order_relaxed) != 0 ||
                         c->box_refs != 0, 0)) {
      return 0;
    }
  }
  if (__builtin_expect(c->kind != HEY_ARRAY || c->as.array_value == NULL, 0)) return 0;
  HeyJsonArray *arr = c->as.array_value;
  HeyArrayRepr want = elem_kind == 0 ? HEY_ARRAY_REPR_I64
                    : (elem_kind == 1 ? HEY_ARRAY_REPR_F64 : HEY_ARRAY_REPR_BOOL);
  if (__builtin_expect(hey_json_array_repr(arr) != want || (mut && !hey_rc_array_is_unique(arr)), 0)) return 0;
  *out_cnt = (int64_t)arr->count;
  *out_items = arr->storage.raw_data;
  return 1;
}

int64_t hey_mir_rt_pre_arr_ensure_unique(HeyValue *c, int64_t elem_kind, int64_t mut, int64_t *out_cnt, void **out_items) {
  if (__builtin_expect(c == NULL || ((uintptr_t)c & 1u) != 0u, 0)) return 0;
  if (mut) {
    if (__builtin_expect(hey_array_fast_bypass ||
                         atomic_load_explicit(&hey_concurrent_user_threads, memory_order_relaxed) != 0 ||
                         c->box_refs != 0, 0)) {
      return 0;
    }
  }
  if (__builtin_expect(c->kind != HEY_ARRAY || c->as.array_value == NULL, 0)) return 0;
  HeyJsonArray *arr = c->as.array_value;
  HeyArrayRepr want = elem_kind == 0 ? HEY_ARRAY_REPR_I64
                    : (elem_kind == 1 ? HEY_ARRAY_REPR_F64 : HEY_ARRAY_REPR_BOOL);
  if (__builtin_expect(hey_json_array_repr(arr) != want, 0)) return 0;
  if (mut && !hey_rc_array_is_unique(arr)) {
    hey_box_assert_sole(c, __func__);
    HeyJsonArray *copy = hey_json_array_clone(arr);
    hey_json_array_release(arr);
    c->as.array_value = copy;
    arr = copy;
  }
  *out_cnt = (int64_t)arr->count;
  *out_items = arr->storage.raw_data;
  return 1;
}

void hey_debug_bounds_check(int64_t idx, int64_t cnt) {
  if (__builtin_expect((uint64_t)idx >= (uint64_t)cnt, 0)) {
    fprintf(stderr, "hey: HEY_DEBUG_BOUNDS violation: index %lld out of bounds [0, %lld)\n",
            (long long)idx, (long long)cnt);
    abort();
  }
}

__attribute__((noinline, cold)) static int64_t hey_mir_rt_dense_get_i64_oob(HeyValue *c, int64_t idx) {
  return hey_llvm_array_get_i64(c, idx);
}
__attribute__((noinline, cold)) static double hey_mir_rt_dense_get_f64_oob(HeyValue *c, int64_t idx) {
  return hey_llvm_array_get_f64(c, idx);
}
__attribute__((noinline, cold)) static int64_t hey_mir_rt_dense_get_bool_oob(HeyValue *c, int64_t idx) {
  return hey_llvm_array_get_bool(c, idx);
}
__attribute__((noinline, cold)) static HeyValue *hey_mir_rt_dense_get_mi_oob(HeyValue *c, int64_t idx) {
  return hey_llvm_array_get_mi(c, idx);
}
__attribute__((noinline, cold)) static HeyValue *hey_mir_rt_dense_set_i64_oob(HeyValue *c, int64_t idx, int64_t val) {
  return hey_llvm_array_set_i64_take_receiver(c, idx, val);
}
__attribute__((noinline, cold)) static HeyValue *hey_mir_rt_dense_set_f64_oob(HeyValue *c, int64_t idx, double val) {
  return hey_llvm_array_set_f64_take_receiver(c, idx, val);
}
__attribute__((noinline, cold)) static HeyValue *hey_mir_rt_dense_set_bool_oob(HeyValue *c, int64_t idx, int64_t val) {
  return hey_llvm_array_set_bool_take_receiver(c, idx, val);
}

int64_t hey_mir_rt_dense_get_i64(HeyValue *c, const void *items, int64_t cnt, int64_t idx) {
  if (__builtin_expect((uint64_t)idx < (uint64_t)cnt, 1)) {
    return ((const int64_t *)items)[(size_t)idx];
  }
  return hey_mir_rt_dense_get_i64_oob(c, idx);
}

double hey_mir_rt_dense_get_f64(HeyValue *c, const void *items, int64_t cnt, int64_t idx) {
  if (__builtin_expect((uint64_t)idx < (uint64_t)cnt, 1)) {
    return ((const double *)items)[(size_t)idx];
  }
  return hey_mir_rt_dense_get_f64_oob(c, idx);
}

int64_t hey_mir_rt_dense_get_bool(HeyValue *c, const void *items, int64_t cnt, int64_t idx) {
  if (__builtin_expect((uint64_t)idx < (uint64_t)cnt, 1)) {
    return ((const uint8_t *)items)[(size_t)idx] ? 1 : 0;
  }
  return hey_mir_rt_dense_get_bool_oob(c, idx);
}

HeyValue *hey_mir_rt_dense_get_mi(HeyValue *c, const void *items, int64_t cnt, int64_t idx) {
  if (__builtin_expect((uint64_t)idx < (uint64_t)cnt, 1)) {
    return hey_llvm_i64_to_mi(((const int64_t *)items)[(size_t)idx]);
  }
  return hey_mir_rt_dense_get_mi_oob(c, idx);
}

HeyValue *hey_mir_rt_dense_set_i64(HeyValue *c, void *items, int64_t cnt, int64_t idx, int64_t val) {
  if (__builtin_expect((uint64_t)idx < (uint64_t)cnt, 1)) {
    hey_fast_json_puts++;
    ((int64_t *)items)[(size_t)idx] = val;
    return c;
  }
  return hey_mir_rt_dense_set_i64_oob(c, idx, val);
}

HeyValue *hey_mir_rt_dense_set_f64(HeyValue *c, void *items, int64_t cnt, int64_t idx, double val) {
  if (__builtin_expect((uint64_t)idx < (uint64_t)cnt && isfinite(val), 1)) {
    hey_fast_json_puts++;
    ((double *)items)[(size_t)idx] = val;
    return c;
  }
  return hey_mir_rt_dense_set_f64_oob(c, idx, val);
}

HeyValue *hey_mir_rt_dense_set_bool(HeyValue *c, void *items, int64_t cnt, int64_t idx, int64_t val) {
  if (__builtin_expect((uint64_t)idx < (uint64_t)cnt, 1)) {
    hey_fast_json_puts++;
    ((uint8_t *)items)[(size_t)idx] = val ? 1u : 0u;
    return c;
  }
  return hey_mir_rt_dense_set_bool_oob(c, idx, val);
}

__attribute__((noinline, cold)) static HeyValue *hey_mir_rt_dense_set_mi_slow(
    HeyValue *c, int64_t *cnt_ptr, int64_t idx, HeyValue *val) {
  *cnt_ptr = 0;
  return hey_llvm_array_set_mi_take_receiver(c, idx, val);
}

HeyValue *hey_mir_rt_dense_set_mi(HeyValue *c, void *items, int64_t *cnt_ptr, int64_t idx, HeyValue *val) {
  int64_t cnt = *cnt_ptr;
  if (__builtin_expect(hey_mi_is_inline(val) && (uint64_t)idx < (uint64_t)cnt, 1)) {
    hey_fast_json_puts++;
    ((int64_t *)items)[(size_t)idx] = hey_mi_decode_inline(val);
    return c;
  }
  return hey_mir_rt_dense_set_mi_slow(c, cnt_ptr, idx, val);
}

__attribute__((noinline, cold)) static void hey_mir_rt_inplace_put_oob(void) {
  hey_llvm_list_put_outside();
}

__attribute__((noinline, cold)) static void hey_mir_rt_inplace_put_nonfinite(void) {
  hey_llvm_fail_float_not_finite();
}

void hey_mir_rt_inplace_set_i64(void *items, int64_t cnt, int64_t idx, int64_t val,
                                uint8_t *dirty, int64_t *saved_idx, int64_t *saved_val) {
  if (__builtin_expect((uint64_t)idx >= (uint64_t)cnt, 0)) {
    hey_mir_rt_inplace_put_oob();
    return;
  }
  int64_t *p = &((int64_t *)items)[(size_t)idx];
  if (!*dirty) {
    *saved_idx = idx;
    *saved_val = *p;
    *dirty = 1u;
  }
  *p = val;
  hey_fast_json_puts++;
}

void hey_mir_rt_inplace_set_f64(void *items, int64_t cnt, int64_t idx, double val,
                                uint8_t *dirty, int64_t *saved_idx, double *saved_val) {
  if (__builtin_expect((uint64_t)idx >= (uint64_t)cnt, 0)) {
    hey_mir_rt_inplace_put_oob();
    return;
  }
  if (__builtin_expect(!isfinite(val), 0)) {
    hey_mir_rt_inplace_put_nonfinite();
    return;
  }
  double *p = &((double *)items)[(size_t)idx];
  if (!*dirty) {
    *saved_idx = idx;
    *saved_val = *p;
    *dirty = 1u;
  }
  *p = val;
  hey_fast_json_puts++;
}

void hey_mir_rt_inplace_set_bool(void *items, int64_t cnt, int64_t idx, int64_t val,
                                 uint8_t *dirty, int64_t *saved_idx, uint8_t *saved_val) {
  if (__builtin_expect((uint64_t)idx >= (uint64_t)cnt, 0)) {
    hey_mir_rt_inplace_put_oob();
    return;
  }
  uint8_t *p = &((uint8_t *)items)[(size_t)idx];
  if (!*dirty) {
    *saved_idx = idx;
    *saved_val = *p;
    *dirty = 1u;
  }
  *p = val ? 1u : 0u;
  hey_fast_json_puts++;
}

void hey_mir_rt_inplace_restore_i64(void *items, uint8_t *dirty, int64_t saved_idx, int64_t saved_val) {
  if (*dirty) {
    ((int64_t *)items)[(size_t)saved_idx] = saved_val;
    *dirty = 0u;
  }
}

void hey_mir_rt_inplace_restore_f64(void *items, uint8_t *dirty, int64_t saved_idx, double saved_val) {
  if (*dirty) {
    ((double *)items)[(size_t)saved_idx] = saved_val;
    *dirty = 0u;
  }
}

void hey_mir_rt_inplace_restore_bool(void *items, uint8_t *dirty, int64_t saved_idx, uint8_t saved_val) {
  if (*dirty) {
    ((uint8_t *)items)[(size_t)saved_idx] = saved_val;
    *dirty = 0u;
  }
}

void hey_mir_rt_post_dense_puts(int64_t count) {
  if (__builtin_expect(count > 0, 1)) {
    hey_fast_json_puts += (uint64_t)count;
  }
}

int64_t hey_mir_rt_pre_push_scalar(HeyValue *c, int64_t elem_kind, int64_t add_count, void **out_dst) {
  if (__builtin_expect(add_count <= 0, 0)) return 0;
  if (__builtin_expect(hey_array_fast_bypass ||
                       atomic_load_explicit(&hey_concurrent_user_threads, memory_order_relaxed) != 0 ||
                       c == NULL || ((uintptr_t)c & 1u) != 0u ||
                       c->box_refs != 0 || c->kind != HEY_ARRAY || c->as.array_value == NULL, 0)) {
    return 0;
  }
  HeyArrayRepr want = elem_kind == 0 ? HEY_ARRAY_REPR_I64
                    : (elem_kind == 1 ? HEY_ARRAY_REPR_F64
                    : (elem_kind == 2 ? HEY_ARRAY_REPR_BOOL : HEY_ARRAY_REPR_EMPTY));
  if (__builtin_expect(want == HEY_ARRAY_REPR_EMPTY, 0)) return 0;
  HeyJsonArray *arr = c->as.array_value;
  if (__builtin_expect(!hey_rc_array_is_unique(arr), 0)) return 0;
  HeyArrayRepr repr = hey_json_array_repr(arr);
  if (repr != want && repr != HEY_ARRAY_REPR_EMPTY) return 0;
  size_t add_sz = (size_t)add_count;
  if (__builtin_expect(add_sz > ((size_t)1 << 30) || arr->count > ((size_t)1 << 30) - add_sz, 0)) return 0;
  size_t need = arr->count + add_sz;
  size_t cap = hey_json_array_capacity(arr);
  if (repr == HEY_ARRAY_REPR_EMPTY) {
    if (hey_json_array_values_inline(arr) && arr->storage.raw_data && cap >= need) {
      arr->capacity = (arr->capacity & ~HEY_JSON_ARRAY_REPR_MASK) | hey_json_array_repr_bits(want);
    } else {
      hey_json_array_resize_storage(arr, need, want);
    }
  } else if (need > cap || !arr->storage.raw_data) {
    hey_json_array_resize_storage(arr, need, want);
  }
  if (__builtin_expect(!arr->storage.raw_data, 0)) return 0;
  size_t esz = hey_json_array_elem_size(want);
  *out_dst = (void *)((unsigned char *)arr->storage.raw_data + arr->count * esz);
  return 1;
}

void hey_mir_rt_post_push_scalar(HeyValue *c, int64_t add_count) {
  if (__builtin_expect(c != NULL && c->as.array_value != NULL && add_count > 0, 1)) {
    c->as.array_value->count += (size_t)add_count;
    hey_fast_array_appends += (uint64_t)add_count;
  }
}

int64_t hey_mir_rt_pre_push_i64(HeyValue *c, int64_t add_count, void **out_dst) {
  return hey_mir_rt_pre_push_scalar(c, 0, add_count, out_dst);
}

void hey_mir_rt_post_push_i64(HeyValue *c, int64_t add_count) {
  hey_mir_rt_post_push_scalar(c, add_count);
}

HEY_RT_INTERNAL void hey_mir_drain_const_aggregates(void) {
  pthread_mutex_lock(&hey_cagg_init_mutex);
  HeyValue ***slots = hey_cagg_slots;
  size_t n = hey_cagg_slots_count;
  hey_cagg_slots = NULL;
  hey_cagg_slots_count = 0;
  hey_cagg_slots_cap = 0;
  pthread_mutex_unlock(&hey_cagg_init_mutex);
  if (!slots) return;
  for (size_t i = 0; i < n; i++) {
    HeyValue *box = __atomic_exchange_n(slots[i], NULL, __ATOMIC_ACQ_REL);
    if (box) {
      hey_cagg_set_immortal_recursive(box, 0);
      __atomic_store_n(&box->box_refs, 0u, __ATOMIC_RELAXED);
      hey_llvm_release_value_ptr(box);
    }
  }
  free(slots);
}

/* ---- Unboxed IntArray & Bytes `managed_int` (`mi`) helpers ---- */

long hey_llvm_byte_at_mi_i64(HeyValue *value, HeyValue *index) {
  if (!value || value->kind != HEY_BYTES) {
    hey_runtime_error("Bytes.at expects bytes");
    return 0;
  }
  int64_t idx = 0;
  if (!hey_mi_fits_i64(index, &idx)) {
    HeyValue key = hey_mi_peek_value(index);
    hey_index_value_in_range(value, &key);
    return 0;
  }
  if (idx < 0 || (uint64_t)idx >= (uint64_t)hey_bytes_value_length(value)) {
    hey_index_outside_fail((long)idx, hey_bytes_value_length(value), "Bytes");
    return 0;
  }
  return (long)hey_bytes_value_data(value)[(size_t)idx];
}

int64_t hey_llvm_array_get_mi_idx_i64(HeyValue *collection, HeyValue *index) {
  int64_t idx = 0;
  if (__builtin_expect(hey_mi_fits_i64(index, &idx), 1)) {
    return hey_llvm_array_get_i64(collection, idx);
  }
  HeyValue key = hey_mi_peek_value(index);
  HeyValue *boxed = hey_llvm_index_read_value(collection, &key);
  int64_t out = (int64_t)hey_llvm_value_to_i64(boxed);
  hey_llvm_release_value_ptr(boxed);
  return out;
}

__attribute__((noinline)) static HeyValue *hey_llvm_array_get_mi_slow(HeyValue *collection, int64_t index) {
  if (collection != NULL && collection->kind == HEY_ARRAY && collection->as.array_value != NULL) {
    HeyJsonArray *array = collection->as.array_value;
    if (index >= 0 && (uint64_t)index < (uint64_t)array->count) {
      HeyArrayRepr repr = hey_json_array_repr(array);
      if (repr == HEY_ARRAY_REPR_BOXED) return hey_llvm_checked_mi_value(&array->storage.items[(size_t)index]);
      if (repr == HEY_ARRAY_REPR_F64) return hey_llvm_i64_to_mi((int64_t)array->storage.f64_items[(size_t)index]);
    }
  }
  HeyValue key = hey_i64_to_value(index);
  HeyValue *boxed = hey_llvm_index_read_value(collection, &key);
  hey_value_release(key);
  HeyValue *out = hey_llvm_checked_mi_value(boxed);
  hey_llvm_release_value_ptr(boxed);
  return out;
}

HeyValue *hey_llvm_array_get_mi(HeyValue *collection, int64_t index) {
  if (__builtin_expect(collection != NULL && ((uintptr_t)collection & 1u) == 0u &&
                       collection->kind == HEY_ARRAY && collection->as.array_value != NULL, 1)) {
    HeyJsonArray *array = collection->as.array_value;
    if (__builtin_expect((uint64_t)index < (uint64_t)array->count &&
                         hey_json_array_repr(array) == HEY_ARRAY_REPR_I64, 1)) {
      return hey_llvm_i64_to_mi(array->storage.i64_items[(size_t)index]);
    }
  }
  return hey_llvm_array_get_mi_slow(collection, index);
}

__attribute__((noinline)) static HeyValue *hey_llvm_array_get_mi_mi_slow(HeyValue *collection, HeyValue *index) {
  int64_t idx = 0;
  if (hey_mi_fits_i64(index, &idx)) return hey_llvm_array_get_mi(collection, idx);
  HeyValue key = hey_mi_peek_value(index);
  HeyValue *boxed = hey_llvm_index_read_value(collection, &key);
  HeyValue *out = hey_llvm_checked_mi_value(boxed);
  hey_llvm_release_value_ptr(boxed);
  return out;
}

HeyValue *hey_llvm_array_get_mi_mi(HeyValue *collection, HeyValue *index) {
  if (__builtin_expect(hey_mi_is_inline(index), 1)) {
    return hey_llvm_array_get_mi(collection, hey_mi_decode_inline(index));
  }
  return hey_llvm_array_get_mi_mi_slow(collection, index);
}

HeyValue *hey_llvm_array_set_mi(HeyValue *collection, int64_t index, HeyValue *value) {
  int64_t iv = 0;
  if (__builtin_expect(hey_mi_fits_i64(value, &iv), 1)) {
    return hey_llvm_array_set_i64(collection, index, iv);
  }
  HeyValue key = hey_i64_to_value(index);
  HeyValue val = hey_mi_peek_value(value);
  HeyValue *out = hey_llvm_json_put_value(collection, &key, &val);
  hey_value_release(key);
  return out;
}

__attribute__((noinline)) static HeyValue *hey_llvm_array_set_mi_take_receiver_slow(HeyValue *collection, int64_t index, HeyValue *value) {
  int64_t iv = 0;
  if (hey_mi_fits_i64(value, &iv)) return hey_llvm_array_set_i64_take_receiver(collection, index, iv);
  HeyValue key = hey_i64_to_value(index);
  HeyValue val = hey_mi_peek_value(value);
  HeyValue *out = hey_llvm_json_put_value_take_receiver(collection, &key, &val);
  hey_value_release(key);
  return out;
}

HeyValue *hey_llvm_array_set_mi_take_receiver(HeyValue *collection, int64_t index, HeyValue *value) {
  if (__builtin_expect(hey_mi_is_inline(value), 1)) {
    return hey_llvm_array_set_i64_take_receiver(collection, index, hey_mi_decode_inline(value));
  }
  return hey_llvm_array_set_mi_take_receiver_slow(collection, index, value);
}

HeyValue *hey_llvm_array_set_mi_mi(HeyValue *collection, HeyValue *index, HeyValue *value) {
  int64_t idx = 0;
  if (__builtin_expect(hey_mi_fits_i64(index, &idx), 1)) {
    return hey_llvm_array_set_mi(collection, idx, value);
  }
  HeyValue key = hey_mi_peek_value(index);
  HeyValue val = hey_mi_peek_value(value);
  return hey_llvm_json_put_value(collection, &key, &val);
}

HeyValue *hey_llvm_array_set_mi_mi_take_receiver(HeyValue *collection, HeyValue *index, HeyValue *value) {
  int64_t idx = 0;
  if (__builtin_expect(hey_mi_fits_i64(index, &idx), 1)) {
    return hey_llvm_array_set_mi_take_receiver(collection, idx, value);
  }
  HeyValue key = hey_mi_peek_value(index);
  HeyValue val = hey_mi_peek_value(value);
  return hey_llvm_json_put_value_take_receiver(collection, &key, &val);
}

HeyValue *hey_llvm_array_push_mi(HeyValue *collection, HeyValue *value) {
  int64_t iv = 0;
  if (__builtin_expect(hey_mi_fits_i64(value, &iv), 1)) {
    return hey_llvm_array_push_i64(collection, iv);
  }
  HeyValue val = hey_mi_peek_value(value);
  return hey_llvm_json_push_value(collection, &val);
}

HeyValue *hey_llvm_array_push_mi_owned(HeyValue *collection, HeyValue *value) {
  int64_t iv = 0;
  if (__builtin_expect(hey_mi_fits_i64(value, &iv), 1)) {
    return hey_llvm_array_push_i64_owned(collection, iv);
  }
  HeyValue val = hey_mi_peek_value(value);
  return hey_llvm_json_push_value_owned(collection, &val);
}

HeyValue *hey_llvm_array_push_mi_take_receiver(HeyValue *collection, HeyValue *value) {
  int64_t iv = 0;
  if (__builtin_expect(hey_mi_fits_i64(value, &iv), 1)) {
    return hey_llvm_array_push_i64_take_receiver(collection, iv);
  }
  HeyValue val = hey_mi_peek_value(value);
  return hey_llvm_json_push_value_take_receiver(collection, &val);
}

/* ---- Single-probe HeyJsonObject lookup/insert & Map.{update,increment} ---- */

static HeyValue *hey_json_object_probe_or_insert(HeyJsonObject *object, const char *key, size_t length,
                                                 int share_sds_key, int *inserted_out) {
  HEY_RC_ASSERT_LIVE("json_object", "hey_json_object_probe_or_insert", object);
  if (hey_json_object_is_flat(object)) {
    hey_json_object_unshape(object);
  }
  if (hey_json_object_is_shaped(object)) {
    const char *const *keys = hey_json_shaped_keys(object);
    for (uint32_t i = 0; i < object->count; i++) {
      if (hey_json_shaped_key_equal(keys[i], key, length)) {
        *inserted_out = 0;
        return &hey_json_shaped_values(object)[i];
      }
    }
    hey_json_object_unshape(object);
  }
  if (!object->index && object->count >= HEY_JSON_INDEX_THRESHOLD) hey_json_index_build(object);
  if (object->index) {
    HeyJsonHashIndex *index = object->index;
    if (__builtin_expect(object->count <= 32u, 0)) {
      size_t last = __atomic_load_n(&index->last_hit, __ATOMIC_RELAXED);
      if (last && last <= object->count) {
        HeyJsonPair *pair = &object->entries[last - 1u];
        if (pair->key && hey_json_key_equal_range(pair->key, hey_json_pair_key_length(object, pair), key, length)) {
          *inserted_out = 0;
          return &pair->value;
        }
      }
    }
    uint64_t hash = share_sds_key ? hey_json_key_hash_sds(key, length) : hey_json_key_hash(key, length);
    uint64_t tag = HEY_JSON_SLOT_TAG(hash);
    size_t pos = (size_t)hash & index->mask;
    for (;;) {
      uint64_t slot = index->slots[pos];
      if (slot == 0) break;
      if ((slot & 0xffffffff00000000ULL) == tag) {
        size_t entry = HEY_JSON_SLOT_ENTRY(slot);
        HeyJsonPair *pair = &object->entries[entry - 1u];
        if (pair->key && hey_json_key_equal_range(pair->key, hey_json_pair_key_length(object, pair), key, length)) {
          if (__builtin_expect(object->count <= 32u, 0)) {
            __atomic_store_n(&index->last_hit, entry, __ATOMIC_RELAXED);
          }
          *inserted_out = 0;
          return &pair->value;
        }
      }
      pos = (pos + 1u) & index->mask;
    }
    hey_json_object_promote_borrowed_keys(object);
    hey_json_object_reserve(object, object->count + 1u);
    size_t entry_idx = object->count++;
    HeyJsonPair *pair = &object->entries[entry_idx];
    if (share_sds_key) {
      hey_sds_retain(key);
      pair->key = (char *)key;
    } else {
      pair->key = hey_json_key_copy_range(key, length);
    }
    object->keys_borrowed = 0;
    hey_slot_clear_nil(&pair->value);
    if ((index->used + 1u) * 10u >= index->capacity * 7u) {
      hey_json_index_add(object, entry_idx);
    } else {
      index->slots[pos] = tag | (uint64_t)(entry_idx + 1u);
      index->used++;
    }
    if (object->index) __atomic_store_n(&object->index->last_hit, entry_idx + 1u, __ATOMIC_RELAXED);
    hey_json_object_invalidate_shape(object);
    *inserted_out = 1;
    return &pair->value;
  }
  for (uint32_t i = 0; i < object->count; i++) {
    HeyJsonPair *pair = &object->entries[i];
    if (pair->key && hey_json_key_equal_range(pair->key, hey_json_pair_key_length(object, pair), key, length)) {
      *inserted_out = 0;
      return &pair->value;
    }
  }
  hey_json_object_promote_borrowed_keys(object);
  hey_json_object_reserve(object, object->count + 1u);
  size_t entry_idx = object->count++;
  HeyJsonPair *pair = &object->entries[entry_idx];
  if (share_sds_key) {
    hey_sds_retain(key);
    pair->key = (char *)key;
  } else {
    pair->key = hey_json_key_copy_range(key, length);
  }
  object->keys_borrowed = 0;
  hey_slot_clear_nil(&pair->value);
  if (object->count >= HEY_JSON_INDEX_THRESHOLD) hey_json_index_build(object);
  hey_json_object_invalidate_shape(object);
  *inserted_out = 1;
  return &pair->value;
}

static inline int hey_str_can_share_sds_key(const HeyStr *key, const char *kdata, size_t klen) {
  if (hey_str_is_short(key)) return 0;
  HeyStrClass klass = hey_str_class(key);
  if (klass != HEY_STR_OWNED && klass != HEY_STR_STATIC) return 0;
  return kdata != NULL && hey_sds_length(kdata) == klen;
}

HeyValue *hey_llvm_json_put_str_str(HeyValue *collection, const HeyStr *key, const HeyStr *value) {
  if (!collection || !key || !value) return hey_llvm_box_value(hey_nil());
  HeyValue key_view = hey_str_borrowed_key_value(key);
  HeyValue val = {0};
  hey_value_set_str_consume(&val, hey_str_to_owned(value));
  HeyValue *out = hey_llvm_json_put_value(collection, &key_view, &val);
  hey_value_release(val);
  hey_str_borrowed_key_release(&key_view);
  return out;
}

HeyValue *hey_llvm_json_put_str_str_take_receiver(HeyValue *collection, const HeyStr *key, const HeyStr *value) {
  if (collection && key && value && collection->box_refs == 0 && collection->kind == HEY_JSON && collection->as.json_value) {
    const char *kdata = hey_str_data(key);
    size_t klen = hey_str_length(key);
    if (__builtin_expect(klen == 0 || kdata[0] != HEY_MAP_INT_KEY_MARK, 1)) {
      hey_box_assert_sole(collection, __func__);
      HeyJsonObject *obj = collection->as.json_value;
      HeyValue sv = {0};
      hey_value_set_str_consume(&sv, hey_str_to_owned(value));
      if (__builtin_expect(hey_rc_write_decision(hey_rc_object_is_unique(obj)), 1)) {
        hey_alloc_count(HEY_SHARD_JSON_PUT_KEY_FAST);
        int inserted = 0;
        int share = hey_str_can_share_sds_key(key, kdata, klen);
        HeyValue *slot = hey_json_object_probe_or_insert(obj, kdata ? kdata : "", klen, share, &inserted);
        if (!inserted) hey_value_release(*slot);
        hey_slot_write_payload(slot, sv);
        return collection;
      }
      HeyJsonObject *copy = hey_json_object_clone(obj);
      hey_json_object_release(obj);
      collection->as.json_value = copy;
      hey_alloc_count(HEY_SHARD_JSON_PUT_KEY_FAST);
      int inserted = 0;
      int share = hey_str_can_share_sds_key(key, kdata, klen);
      HeyValue *slot = hey_json_object_probe_or_insert(copy, kdata ? kdata : "", klen, share, &inserted);
      if (!inserted) hey_value_release(*slot);
      hey_slot_write_payload(slot, sv);
      return collection;
    }
  }
  HeyValue *out = hey_llvm_json_put_str_str(collection, key, value);
  hey_llvm_release_value_ptr(collection);
  return out;
}

HeyValue *hey_llvm_json_put_str_i64(HeyValue *collection, const HeyStr *key, int64_t value) {
  if (!collection || !key) return hey_llvm_box_value(hey_nil());
  HeyValue key_view = hey_str_borrowed_key_value(key);
  HeyValue val = hey_i64_to_value(value);
  HeyValue *out = hey_llvm_json_put_value(collection, &key_view, &val);
  hey_value_release(val);
  hey_str_borrowed_key_release(&key_view);
  return out;
}

HeyValue *hey_llvm_json_put_str_i64_take_receiver(HeyValue *collection, const HeyStr *key, int64_t value) {
  if (collection && key && collection->box_refs == 0 && collection->kind == HEY_JSON && collection->as.json_value) {
    const char *kdata = hey_str_data(key);
    size_t klen = hey_str_length(key);
    if (__builtin_expect(klen == 0 || kdata[0] != HEY_MAP_INT_KEY_MARK, 1)) {
      hey_box_assert_sole(collection, __func__);
      HeyJsonObject *obj = collection->as.json_value;
      if (__builtin_expect(hey_rc_write_decision(hey_rc_object_is_unique(obj)), 1)) {
        hey_alloc_count(HEY_SHARD_JSON_PUT_KEY_FAST);
        int inserted = 0;
        int share = hey_str_can_share_sds_key(key, kdata, klen);
        HeyValue *slot = hey_json_object_probe_or_insert(obj, kdata ? kdata : "", klen, share, &inserted);
        if (!inserted) hey_value_release(*slot);
        hey_slot_write_payload(slot, hey_i64_to_value(value));
        return collection;
      }
      HeyJsonObject *copy = hey_json_object_clone(obj);
      hey_json_object_release(obj);
      collection->as.json_value = copy;
      hey_alloc_count(HEY_SHARD_JSON_PUT_KEY_FAST);
      int inserted = 0;
      int share = hey_str_can_share_sds_key(key, kdata, klen);
      HeyValue *slot = hey_json_object_probe_or_insert(copy, kdata ? kdata : "", klen, share, &inserted);
      if (!inserted) hey_value_release(*slot);
      hey_slot_write_payload(slot, hey_i64_to_value(value));
      return collection;
    }
  }
  HeyValue *out = hey_llvm_json_put_str_i64(collection, key, value);
  hey_llvm_release_value_ptr(collection);
  return out;
}

HeyValue *hey_llvm_json_put_str_f64(HeyValue *collection, const HeyStr *key, double value) {
  if (!collection || !key) return hey_llvm_box_value(hey_nil());
  HeyValue val = hey_float(value);
  HeyValue key_view = hey_str_borrowed_key_value(key);
  HeyValue *out = hey_llvm_json_put_value(collection, &key_view, &val);
  hey_str_borrowed_key_release(&key_view);
  return out;
}

HeyValue *hey_llvm_json_put_str_f64_take_receiver(HeyValue *collection, const HeyStr *key, double value) {
  if (!isfinite(value)) {
    (void)hey_float(value);
    hey_llvm_release_value_ptr(collection);
    return hey_llvm_box_value(hey_nil());
  }
  HeyValue fv = hey_f64_to_value_unchecked(value);
  if (collection && key && collection->box_refs == 0 && collection->kind == HEY_JSON && collection->as.json_value) {
    const char *kdata = hey_str_data(key);
    size_t klen = hey_str_length(key);
    if (__builtin_expect(klen == 0 || kdata[0] != HEY_MAP_INT_KEY_MARK, 1)) {
      hey_box_assert_sole(collection, __func__);
      HeyJsonObject *obj = collection->as.json_value;
      if (__builtin_expect(hey_rc_write_decision(hey_rc_object_is_unique(obj)), 1)) {
        hey_alloc_count(HEY_SHARD_JSON_PUT_KEY_FAST);
        int inserted = 0;
        int share = hey_str_can_share_sds_key(key, kdata, klen);
        HeyValue *slot = hey_json_object_probe_or_insert(obj, kdata ? kdata : "", klen, share, &inserted);
        if (!inserted) hey_value_release(*slot);
        hey_slot_write_payload(slot, fv);
        return collection;
      }
      HeyJsonObject *copy = hey_json_object_clone(obj);
      hey_json_object_release(obj);
      collection->as.json_value = copy;
      hey_alloc_count(HEY_SHARD_JSON_PUT_KEY_FAST);
      int inserted = 0;
      int share = hey_str_can_share_sds_key(key, kdata, klen);
      HeyValue *slot = hey_json_object_probe_or_insert(copy, kdata ? kdata : "", klen, share, &inserted);
      if (!inserted) hey_value_release(*slot);
      hey_slot_write_payload(slot, fv);
      return collection;
    }
  }
  HeyValue *out = hey_llvm_json_put_str_f64(collection, key, value);
  hey_llvm_release_value_ptr(collection);
  return out;
}

HeyValue *hey_llvm_json_put_str_bool(HeyValue *collection, const HeyStr *key, int64_t value) {
  if (!collection || !key) return hey_llvm_box_value(hey_nil());
  HeyValue key_view = hey_str_borrowed_key_value(key);
  HeyValue val = hey_bool(value != 0);
  HeyValue *out = hey_llvm_json_put_value(collection, &key_view, &val);
  hey_str_borrowed_key_release(&key_view);
  return out;
}

HeyValue *hey_llvm_json_put_str_bool_take_receiver(HeyValue *collection, const HeyStr *key, int64_t value) {
  HeyValue bv = hey_bool(value != 0);
  if (collection && key && collection->box_refs == 0 && collection->kind == HEY_JSON && collection->as.json_value) {
    const char *kdata = hey_str_data(key);
    size_t klen = hey_str_length(key);
    if (__builtin_expect(klen == 0 || kdata[0] != HEY_MAP_INT_KEY_MARK, 1)) {
      hey_box_assert_sole(collection, __func__);
      HeyJsonObject *obj = collection->as.json_value;
      if (__builtin_expect(hey_rc_write_decision(hey_rc_object_is_unique(obj)), 1)) {
        hey_alloc_count(HEY_SHARD_JSON_PUT_KEY_FAST);
        int inserted = 0;
        int share = hey_str_can_share_sds_key(key, kdata, klen);
        HeyValue *slot = hey_json_object_probe_or_insert(obj, kdata ? kdata : "", klen, share, &inserted);
        if (!inserted) hey_value_release(*slot);
        hey_slot_write_payload(slot, bv);
        return collection;
      }
      HeyJsonObject *copy = hey_json_object_clone(obj);
      hey_json_object_release(obj);
      collection->as.json_value = copy;
      hey_alloc_count(HEY_SHARD_JSON_PUT_KEY_FAST);
      int inserted = 0;
      int share = hey_str_can_share_sds_key(key, kdata, klen);
      HeyValue *slot = hey_json_object_probe_or_insert(copy, kdata ? kdata : "", klen, share, &inserted);
      if (!inserted) hey_value_release(*slot);
      hey_slot_write_payload(slot, bv);
      return collection;
    }
  }
  HeyValue *out = hey_llvm_json_put_str_bool(collection, key, value);
  hey_llvm_release_value_ptr(collection);
  return out;
}

HeyValue *hey_llvm_json_put_str_mi(HeyValue *collection, const HeyStr *key, HeyValue *value) {
  int64_t iv = 0;
  if (__builtin_expect(hey_mi_fits_i64(value, &iv), 1)) {
    return hey_llvm_json_put_str_i64(collection, key, iv);
  }
  HeyValue key_view = hey_str_borrowed_key_value(key);
  HeyValue val = hey_mi_peek_value(value);
  HeyValue *out = hey_llvm_json_put_value(collection, &key_view, &val);
  hey_str_borrowed_key_release(&key_view);
  return out;
}

HeyValue *hey_llvm_json_put_str_mi_take_receiver(HeyValue *collection, const HeyStr *key, HeyValue *value) {
  int64_t iv = 0;
  if (__builtin_expect(hey_mi_fits_i64(value, &iv), 1)) {
    return hey_llvm_json_put_str_i64_take_receiver(collection, key, iv);
  }
  HeyValue key_view = hey_str_borrowed_key_value(key);
  HeyValue val = hey_mi_peek_value(value);
  HeyValue *out = hey_llvm_json_put_value_take_receiver(collection, &key_view, &val);
  hey_str_borrowed_key_release(&key_view);
  return out;
}

static HeyValue hey_map_increment_add_values(HeyValue existing, HeyValue delta) {
  if (existing.kind == HEY_INT && delta.kind == HEY_INT) {
    long sum;
    if (__builtin_expect(!__builtin_add_overflow(existing.as.int_value, delta.as.int_value, &sum), 1)) {
      return hey_int(sum);
    }
  }
  if (!hey_value_is_int(existing)) {
    hey_value_release(existing);
    hey_value_release(delta);
    hey_runtime_fail(HEY_FAILURE_ARITHMETIC, "Map.increment existing value must be an Int");
    return hey_int(0);
  }
  return hey_int_add_any(existing, delta);
}

HeyValue hey_map_increment_builtin(HeyValue map, HeyValue key, HeyValue delta) {
  char *owned_key = NULL;
  void *slots[] = {&map, &key, &delta, &owned_key};
  HeyFrameCleanup frame;
  hey_frame_cleanup_push(&frame, slots, "VVVf", 4);
  HeyValue result = hey_nil();
  if ((map.kind != HEY_JSON && map.kind != HEY_NIL) || !hey_value_is_int(delta)) {
    hey_runtime_error("Map.increment expects a Map, String or Int key, and Int delta");
    goto done;
  }
  const char *key_bytes = NULL;
  size_t key_length = 0;
  if (!hey_map_key_bytes(&key, "Map.increment", &owned_key, &key_bytes, &key_length)) goto done;
  int inplace = 0;
  HeyJsonObject *obj = hey_json_object_for_write(map, &inplace);
  if (!inplace) hey_value_release(map);
  hey_slot_write_payload(&map, hey_json_value_take(obj));
  hey_alloc_count(HEY_SHARD_JSON_PUTS);
  int inserted = 0;
  HeyValue *slot = hey_json_object_probe_or_insert(obj, key_bytes, key_length, 0, &inserted);
  HeyValue delta_taken = delta;
  hey_slot_clear_nil(&delta);
  if (inserted) {
    hey_slot_write_payload(slot, delta_taken);
  } else {
    HeyValue prev = *slot;
    hey_slot_clear_nil(slot);
    HeyValue sum = hey_map_increment_add_values(prev, delta_taken);
    hey_slot_write_payload(slot, sum);
  }
  result = map;
  hey_slot_clear_nil(&map);
done:
  hey_value_release(map);
  hey_value_release(key);
  hey_value_release(delta);
  free(owned_key);
  hey_frame_cleanup_pop(&frame);
  return result;
}

HeyValue *hey_llvm_map_increment_str_i64_take_receiver(HeyValue *map, const HeyStr *key, int64_t delta) {
  if (map && key && map->box_refs == 0 && (map->kind == HEY_JSON || map->kind == HEY_NIL)) {
    const char *kdata = hey_str_data(key);
    size_t klen = hey_str_length(key);
    if (__builtin_expect(klen == 0 || kdata[0] != HEY_MAP_INT_KEY_MARK, 1)) {
      hey_box_assert_sole(map, __func__);
      HeyJsonObject *obj = map->kind == HEY_JSON ? map->as.json_value : NULL;
      if (!obj) {
        obj = hey_json_object_new();
        map->kind = HEY_JSON;
        map->as.json_value = obj;
      } else if (!hey_rc_write_decision(hey_rc_object_is_unique(obj))) {
        HeyJsonObject *copy = hey_json_object_clone(obj);
        hey_json_object_release(obj);
        obj = copy;
        map->as.json_value = obj;
      }
      hey_alloc_count(HEY_SHARD_JSON_PUTS);
      int inserted = 0;
      int share = hey_str_can_share_sds_key(key, kdata, klen);
      HeyValue *slot = hey_json_object_probe_or_insert(obj, kdata ? kdata : "", klen, share, &inserted);
      if (inserted) {
        hey_slot_write_payload(slot, hey_i64_to_value(delta));
        return map;
      }
#if LONG_MAX >= INT64_MAX
      if (__builtin_expect(slot->kind == HEY_INT, 1)) {
        long sum;
        if (__builtin_expect(!__builtin_add_overflow(slot->as.int_value, (long)delta, &sum), 1)) {
          slot->as.int_value = sum;
          return map;
        }
      }
#endif
      HeyValue prev = *slot;
      hey_slot_clear_nil(slot);
      HeyValue next = hey_map_increment_add_values(prev, hey_i64_to_value(delta));
      hey_slot_write_payload(slot, next);
      return map;
    }
  }
  HeyValue *out = hey_llvm_map_increment_str_i64(map, key, delta);
  hey_llvm_release_value_ptr(map);
  return out;
}

HeyValue *hey_llvm_map_increment_str_i64(HeyValue *map, const HeyStr *key, int64_t delta) {
  if (!map || !key) return hey_llvm_box_value(hey_nil());
  HeyValue receiver = *map;
  if (__builtin_expect(receiver.kind == HEY_JSON || receiver.kind == HEY_NIL, 1)) {
    HeyValue *cloned_box = hey_llvm_box_value(hey_value_clone(receiver));
    return hey_llvm_map_increment_str_i64_take_receiver(cloned_box, key, delta);
  }
  HeyValue key_view = hey_str_borrowed_key_value(key);
  HeyValue *out = hey_llvm_box_value(hey_map_increment_builtin(hey_value_clone(receiver), hey_value_clone(key_view), hey_i64_to_value(delta)));
  hey_str_borrowed_key_release(&key_view);
  return out;
}

HeyValue *hey_llvm_map_increment_str_mi(HeyValue *map, const HeyStr *key, HeyValue *delta) {
  int64_t dv = 0;
  if (__builtin_expect(hey_mi_fits_i64(delta, &dv), 1)) {
    return hey_llvm_map_increment_str_i64(map, key, dv);
  }
  HeyValue receiver = map ? *map : hey_nil();
  HeyValue key_view = hey_str_borrowed_key_value(key);
  HeyValue *out = hey_llvm_box_value(hey_map_increment_builtin(hey_value_clone(receiver), hey_value_clone(key_view), hey_mi_clone_value(delta)));
  hey_str_borrowed_key_release(&key_view);
  return out;
}

HeyValue *hey_llvm_map_increment_str_mi_take_receiver(HeyValue *map, const HeyStr *key, HeyValue *delta) {
  int64_t dv = 0;
  if (__builtin_expect(hey_mi_fits_i64(delta, &dv), 1)) {
    return hey_llvm_map_increment_str_i64_take_receiver(map, key, dv);
  }
  HeyValue *out = hey_llvm_map_increment_str_mi(map, key, delta);
  hey_llvm_release_value_ptr(map);
  return out;
}

HeyValue *hey_llvm_map_increment_i64_value(HeyValue *map, HeyValue *key, long delta) {
  if (key && key->kind == HEY_STRING) {
    HeyStr ks = hey_value_to_heystr_borrowed(key);
    return hey_llvm_map_increment_str_i64(map, &ks, (int64_t)delta);
  }
  if (key && key->kind == HEY_BYTES) {
    const char *bdata = (const char *)hey_bytes_value_data(key);
    size_t blen = hey_bytes_value_length(key);
    HeyStr borrowed = hey_str_borrow_bytes(bdata ? bdata : "", blen);
    return hey_llvm_map_increment_str_i64(map, &borrowed, (int64_t)delta);
  }
  return hey_llvm_box_value(hey_map_increment_builtin(
      map ? hey_value_clone(*map) : hey_nil(),
      key ? hey_value_clone(*key) : hey_nil(),
      hey_int(delta)));
}

HeyValue *hey_llvm_map_increment_i64_value_take_receiver(HeyValue *map, HeyValue *key, long delta) {
  if (key && key->kind == HEY_STRING && map != key) {
    HeyStr ks = hey_value_to_heystr_borrowed(key);
    return hey_llvm_map_increment_str_i64_take_receiver(map, &ks, (int64_t)delta);
  }
  if (key && key->kind == HEY_BYTES && map != key) {
    const char *bdata = (const char *)hey_bytes_value_data(key);
    size_t blen = hey_bytes_value_length(key);
    HeyStr borrowed = hey_str_borrow_bytes(bdata ? bdata : "", blen);
    return hey_llvm_map_increment_str_i64_take_receiver(map, &borrowed, (int64_t)delta);
  }
  HeyValue *out = hey_llvm_map_increment_i64_value(map, key, delta);
  hey_llvm_release_value_ptr(map);
  return out;
}

HeyValue *hey_llvm_map_increment_value(HeyValue *map, HeyValue *key, HeyValue *delta) {
  if (delta && delta->kind == HEY_INT) {
    return hey_llvm_map_increment_i64_value(map, key, delta->as.int_value);
  }
  return hey_llvm_box_value(hey_map_increment_builtin(
      map ? hey_value_clone(*map) : hey_nil(),
      key ? hey_value_clone(*key) : hey_nil(),
      delta ? hey_value_clone(*delta) : hey_nil()));
}

HeyValue *hey_llvm_map_increment_value_take_receiver(HeyValue *map, HeyValue *key, HeyValue *delta) {
  if (delta && delta->kind == HEY_INT && map != key && map != delta) {
    return hey_llvm_map_increment_i64_value_take_receiver(map, key, delta->as.int_value);
  }
  HeyValue *out = hey_llvm_map_increment_value(map, key, delta);
  hey_llvm_release_value_ptr(map);
  return out;
}

/* Invoke unary updater on `current_owned` (taking ownership of `current_owned`), returning an owned `HeyValue`. */
static HeyValue hey_map_update_invoke_unary(HeyValue *updater, HeyValue current_owned) {
  HeyValue held = current_owned;
  void *slots[] = {&held};
  HeyFrameCleanup frame;
  hey_frame_cleanup_push(&frame, slots, "V", 1);
  HeyValue *argv[1] = {&held};
  HeyValue *res_box = NULL;
  if (updater && updater->kind == HEY_CALLABLE && updater->as.callable_value) {
    HeyCallable *def = updater->as.callable_value;
    if (def->entry && def->binding == HEY_CALLABLE_BINDS_BY_POSITION && def->arity == 1 && hey_callable_bound_count(*updater) == 0) {
      res_box = def->entry(argv, 1);
    } else {
      res_box = hey_llvm_callable_invoke(updater, argv, 1);
    }
  } else {
    res_box = hey_llvm_callable_invoke(updater, argv, 1);
  }
  hey_value_release(held);
  hey_slot_clear_nil(&held);
  hey_frame_cleanup_pop(&frame);
  if (!res_box) return hey_nil();
  if (res_box->box_refs == 0) {
    HeyValue out = *res_box;
    hey_box_cell_retire(res_box);
    return out;
  }
  HeyValue out = hey_value_clone(*res_box);
  hey_llvm_release_value_ptr(res_box);
  return out;
}

HeyValue *hey_llvm_map_update_str_value_take_receiver(HeyValue *map, const HeyStr *key,
                                                      HeyValue *default_value, HeyValue *updater) {
  if (!updater || updater->kind != HEY_CALLABLE || !updater->as.callable_value) {
    hey_llvm_release_value_ptr(map);
    hey_rt_non_callable_error(updater);
    return hey_llvm_nil_value();
  }
  if (map && key && default_value && map->box_refs == 0 &&
      map != default_value && map != updater &&
      (map->kind == HEY_JSON || map->kind == HEY_NIL)) {
    const char *kdata = hey_str_data(key);
    size_t klen = hey_str_length(key);
    if (__builtin_expect(klen == 0 || kdata[0] != HEY_MAP_INT_KEY_MARK, 1)) {
      hey_box_assert_sole(map, __func__);
      HeyJsonObject *obj = map->kind == HEY_JSON ? map->as.json_value : NULL;
      if (!obj) {
        obj = hey_json_object_new();
        map->kind = HEY_JSON;
        map->as.json_value = obj;
      } else if (!hey_rc_write_decision(hey_rc_object_is_unique(obj))) {
        HeyJsonObject *copy = hey_json_object_clone(obj);
        hey_json_object_release(obj);
        obj = copy;
        map->as.json_value = obj;
      }
      hey_alloc_count(HEY_SHARD_JSON_PUTS);
      int inserted = 0;
      int share = hey_str_can_share_sds_key(key, kdata, klen);
      HeyValue *slot = hey_json_object_probe_or_insert(obj, kdata ? kdata : "", klen, share, &inserted);
      if (inserted) {
        hey_slot_write_payload(slot, hey_value_clone(*default_value));
        return map;
      }
      /* Move existing payload out of sole-owned map slot before calling updater:
       * updater sees refs==1 on the entry value (enabling in-place Perceus reuse),
       * while `map` remains protected in a frame cleanup slot if updater unwinds. */
      HeyValue prev = *slot;
      hey_slot_clear_nil(slot);
      HeyValue *guarded_map = map;
      void *slots[] = {&guarded_map};
      HeyFrameCleanup frame;
      hey_frame_cleanup_push(&frame, slots, "v", 1);
      HeyValue updated = hey_map_update_invoke_unary(updater, prev);
      guarded_map = NULL;
      hey_frame_cleanup_pop(&frame);
      hey_rc_assert_acyclic(obj, updated, "hey_llvm_map_update");
      hey_slot_write_payload(slot, updated);
      return map;
    }
  }
  HeyValue *out = hey_llvm_map_update_str_value(map, key, default_value, updater);
  hey_llvm_release_value_ptr(map);
  return out;
}

__attribute__((noinline)) static HeyValue *hey_map_update_probe_take_receiver_slow(
    HeyValue *map, const HeyStr *key, HeyValue **out_slot, HeyValue **out_map) {
  if (__builtin_expect(!map || !key, 0)) {
    hey_runtime_error("Map.update expects a Map or nil");
    *out_slot = NULL;
    *out_map = hey_llvm_nil_value();
    return NULL;
  }
  if (__builtin_expect(map->kind != HEY_JSON && map->kind != HEY_NIL, 0)) {
    hey_llvm_release_value_ptr(map);
    hey_runtime_error("Map.update expects a Map or nil");
    *out_slot = NULL;
    *out_map = hey_llvm_nil_value();
    return NULL;
  }
  if (__builtin_expect(map->box_refs != 0u, 0)) {
    HeyValue cloned = hey_value_clone(*map);
    hey_llvm_release_value_ptr(map);
    map = hey_llvm_box_value(cloned);
  }
  const char *kdata = hey_str_data(key);
  size_t klen = hey_str_length(key);
  HeyJsonObject *obj = map->kind == HEY_JSON ? map->as.json_value : NULL;
  if (!obj) {
    obj = hey_json_object_new();
    map->kind = HEY_JSON;
    map->as.json_value = obj;
  } else if (!hey_rc_write_decision(hey_rc_object_is_unique(obj))) {
    HeyJsonObject *copy = hey_json_object_clone(obj);
    hey_json_object_release(obj);
    obj = copy;
    map->as.json_value = obj;
  }
  hey_alloc_count(HEY_SHARD_JSON_PUTS);
  int inserted = 0;
  int share = hey_str_can_share_sds_key(key, kdata, klen);
  HeyValue *slot = hey_json_object_probe_or_insert(obj, kdata ? kdata : "", klen, share, &inserted);
  *out_slot = slot;
  *out_map = map;
  if (inserted) return NULL;
  HeyValue prev = *slot;
  hey_slot_clear_nil(slot);
  return hey_llvm_box_value(prev);
}

HeyValue *hey_map_update_probe_take_receiver(
    HeyValue *map, const HeyStr *key, HeyValue **out_slot, HeyValue **out_map) {
#ifdef HEY_RUNTIME_TEST_HOOKS
  if (__builtin_expect(hey_rc_cow_force_shared, 0)) {
    return hey_map_update_probe_take_receiver_slow(map, key, out_slot, out_map);
  }
#endif
  if (__builtin_expect(map && key && map->box_refs == 0u && map->kind == HEY_JSON &&
                       !hey_rc_assert_enabled && !hey_alloc_stats_enabled, 1)) {
    HeyJsonObject *obj = map->as.json_value;
    if (__builtin_expect(obj && obj->index && !obj->keys_borrowed, 1)) {
      int unique = __builtin_expect(atomic_load_explicit(&hey_concurrent_user_threads, memory_order_relaxed) == 0, 1)
                       ? hey_rc_count_is_unique((size_t)obj->refs)
                       : hey_rc_object_is_unique(obj);
      if (__builtin_expect(unique, 1)) {
        const char *kdata = hey_str_data(key);
        size_t klen = hey_str_length(key);
        const char *kptr = kdata ? kdata : "";
        HeyJsonHashIndex *index = obj->index;
        uint64_t hash = hey_json_key_hash_str(key, kptr, klen);
        uint64_t tag = HEY_JSON_SLOT_TAG(hash);
        size_t pos = (size_t)hash & index->mask;
        for (;;) {
          uint64_t s = index->slots[pos];
          if (__builtin_expect(s == 0, 0)) break;
          if (__builtin_expect((s & 0xffffffff00000000ULL) == tag, 1)) {
            HeyJsonPair *pair = &obj->entries[HEY_JSON_SLOT_ENTRY(s) - 1u];
            if (__builtin_expect(pair->key &&
                                 hey_json_key_equal_range(pair->key, hey_json_pair_key_length(obj, pair), kptr, klen),
                                 1)) {
              *out_slot = &pair->value;
              *out_map = map;
              HeyValue prev = pair->value;
              hey_slot_clear_nil(&pair->value);
              return hey_llvm_box_value(prev);
            }
          }
          pos = (pos + 1u) & index->mask;
        }
      }
    }
  }
  return hey_map_update_probe_take_receiver_slow(map, key, out_slot, out_map);
}

HeyValue *hey_map_update_probe_value_take_receiver(HeyValue *map, HeyValue *key, HeyValue **out_slot, HeyValue **out_map) {
  if (__builtin_expect(key && key->kind == HEY_STRING && map != key, 1)) {
    HeyStr ks = hey_value_to_heystr_borrowed(key);
    return hey_map_update_probe_take_receiver(map, &ks, out_slot, out_map);
  }
  if (key && key->kind == HEY_BYTES && map != key) {
    const char *bdata = (const char *)hey_bytes_value_data(key);
    size_t blen = hey_bytes_value_length(key);
    HeyStr borrowed = hey_str_borrow_bytes(bdata ? bdata : "", blen);
    return hey_map_update_probe_take_receiver(map, &borrowed, out_slot, out_map);
  }
  if (!key) {
    hey_llvm_release_value_ptr(map);
    hey_runtime_error("Map.update expects a key");
    *out_slot = NULL;
    *out_map = hey_llvm_nil_value();
    return NULL;
  }
  HeyValue key_peek = *key;
  char *owned_key = NULL;
  const char *key_bytes = NULL;
  size_t key_length = 0;
  if (!hey_map_key_bytes(&key_peek, "Map.update", &owned_key, &key_bytes, &key_length)) {
    free(owned_key);
    hey_llvm_release_value_ptr(map);
    *out_slot = NULL;
    *out_map = hey_llvm_nil_value();
    return NULL;
  }
  HeyStr str_key = hey_str_from_bytes(key_bytes, key_length);
  free(owned_key);
  HeyValue *res = hey_map_update_probe_take_receiver(map, &str_key, out_slot, out_map);
  hey_str_release(&str_key);
  return res;
}

__attribute__((noinline)) static int64_t hey_llvm_i64_less_value_i64_slow(int64_t left, HeyValue *right) {
  HeyValue lv = hey_int((long)left);
  return (int64_t)hey_llvm_value_less_i64(&lv, right);
}

HEY_ALWAYS_INLINE int64_t hey_llvm_i64_less_value_i64(int64_t left, HeyValue *right) {
  if (__builtin_expect(right && right->kind == HEY_INT, 1)) {
    return left < (int64_t)right->as.int_value ? 1 : 0;
  }
  return hey_llvm_i64_less_value_i64_slow(left, right);
}

__attribute__((noinline)) static int64_t hey_llvm_i64_greater_value_i64_slow(int64_t left, HeyValue *right) {
  HeyValue lv = hey_int((long)left);
  return (int64_t)hey_llvm_value_greater_i64(&lv, right);
}

HEY_ALWAYS_INLINE int64_t hey_llvm_i64_greater_value_i64(int64_t left, HeyValue *right) {
  if (__builtin_expect(right && right->kind == HEY_INT, 1)) {
    return left > (int64_t)right->as.int_value ? 1 : 0;
  }
  return hey_llvm_i64_greater_value_i64_slow(left, right);
}

HEY_ALWAYS_INLINE HeyValue *hey_llvm_value_add_i64(HeyValue *left, int64_t right) {
  if (__builtin_expect(left && left->kind == HEY_INT, 1)) {
    long lv = left->as.int_value;
    long sum = 0;
    if (__builtin_expect(!__builtin_add_overflow(lv, (long)right, &sum), 1)) {
      return hey_llvm_box_int(sum);
    }
  }
  HeyValue rv = hey_int((long)right);
  return hey_llvm_add_value(left, &rv);
}

HEY_ALWAYS_INLINE HeyValue *hey_llvm_value_add_i64_into(HeyValue *left, int64_t right, HeyValue *tmp) {
  if (__builtin_expect(left && left->kind == HEY_INT && tmp != NULL, 1)) {
    long lv = left->as.int_value;
    long sum = 0;
    if (__builtin_expect(!__builtin_add_overflow(lv, (long)right, &sum), 1)) {
      tmp->kind = HEY_INT;
      tmp->box_refs = HEY_IMMORTAL_REFS32;
      tmp->as.int_value = sum;
      return tmp;
    }
  }
  HeyValue rv = hey_int((long)right);
  return hey_llvm_add_value(left, &rv);
}

__attribute__((noinline)) static void hey_map_update_commit_slot_take_slow(HeyValue *map, HeyValue *slot, HeyValue *val_take) {
  if (!slot) {
    hey_llvm_release_value_ptr(val_take);
    return;
  }
  HeyValue updated = hey_nil();
  if (val_take) {
    if (__builtin_expect(val_take->box_refs == 0u, 1)) {
      updated = *val_take;
      hey_box_cell_retire(val_take);
    } else {
      updated = hey_value_clone(*val_take);
      hey_llvm_release_value_ptr(val_take);
    }
  }
  if (map && map->kind == HEY_JSON && map->as.json_value) {
    hey_rc_assert_acyclic(map->as.json_value, updated, "hey_llvm_map_update");
  }
  hey_slot_write_payload(slot, updated);
}

HEY_ALWAYS_INLINE void hey_map_update_commit_slot_take(HeyValue *map, HeyValue *slot, HeyValue *val_take) {
  if (__builtin_expect(slot && val_take && val_take->box_refs == 0u && !hey_rc_assert_enabled, 1)) {
    HeyValue updated = *val_take;
    hey_box_cell_retire(val_take);
    hey_slot_write_payload(slot, updated);
    return;
  }
  hey_map_update_commit_slot_take_slow(map, slot, val_take);
}

void hey_map_update_commit_slot_clone(HeyValue *map, HeyValue *slot, HeyValue *val_borrow) {
  if (!slot) return;
  HeyValue cloned = val_borrow ? hey_value_clone(*val_borrow) : hey_nil();
  if (map && map->kind == HEY_JSON && map->as.json_value) {
    hey_rc_assert_acyclic(map->as.json_value, cloned, "hey_llvm_map_update");
  }
  hey_slot_write_payload(slot, cloned);
}

HeyValue *hey_llvm_map_update_str_value(HeyValue *map, const HeyStr *key,
                                        HeyValue *default_value, HeyValue *updater) {
  if (!map || !key || !default_value) return hey_llvm_nil_value();
  if (!updater || updater->kind != HEY_CALLABLE || !updater->as.callable_value) {
    hey_rt_non_callable_error(updater);
    return hey_llvm_nil_value();
  }
  HeyValue receiver = *map;
  if (receiver.kind != HEY_JSON && receiver.kind != HEY_NIL) {
    hey_runtime_error("Map.update expects a Map or nil");
    return hey_llvm_nil_value();
  }
  HeyValue def_peek = *default_value;
  HeyValue *cloned_box = hey_llvm_box_value(hey_value_clone(receiver));
  return hey_llvm_map_update_str_value_take_receiver(cloned_box, key, &def_peek, updater);
}

HeyValue *hey_llvm_map_update_value_take_receiver(HeyValue *map, HeyValue *key,
                                                  HeyValue *default_value, HeyValue *updater) {
  if (key && key->kind == HEY_STRING && map != key) {
    HeyStr ks = hey_value_to_heystr_borrowed(key);
    return hey_llvm_map_update_str_value_take_receiver(map, &ks, default_value, updater);
  }
  if (key && key->kind == HEY_BYTES && map != key) {
    const char *bdata = (const char *)hey_bytes_value_data(key);
    size_t blen = hey_bytes_value_length(key);
    HeyStr borrowed = hey_str_borrow_bytes(bdata ? bdata : "", blen);
    return hey_llvm_map_update_str_value_take_receiver(map, &borrowed, default_value, updater);
  }
  HeyValue *out = hey_llvm_map_update_value(map, key, default_value, updater);
  hey_llvm_release_value_ptr(map);
  return out;
}

HeyValue *hey_llvm_map_update_value(HeyValue *map, HeyValue *key,
                                    HeyValue *default_value, HeyValue *updater) {
  if (!map || !key || !default_value) return hey_llvm_nil_value();
  if (key->kind == HEY_STRING) {
    HeyStr ks = hey_value_to_heystr_borrowed(key);
    return hey_llvm_map_update_str_value(map, &ks, default_value, updater);
  }
  if (key->kind == HEY_BYTES) {
    const char *bdata = (const char *)hey_bytes_value_data(key);
    size_t blen = hey_bytes_value_length(key);
    HeyStr borrowed = hey_str_borrow_bytes(bdata ? bdata : "", blen);
    return hey_llvm_map_update_str_value(map, &borrowed, default_value, updater);
  }
  if (!updater || updater->kind != HEY_CALLABLE || !updater->as.callable_value) {
    hey_rt_non_callable_error(updater);
    return hey_llvm_nil_value();
  }
  HeyValue receiver = *map;
  HeyValue key_peek = *key;
  if (receiver.kind != HEY_JSON && receiver.kind != HEY_NIL) {
    hey_runtime_error("Map.update expects a Map or nil");
    return hey_llvm_nil_value();
  }
  char *owned_key = NULL;
  const char *key_bytes = NULL;
  size_t key_length = 0;
  if (!hey_map_key_bytes(&key_peek, "Map.update", &owned_key, &key_bytes, &key_length)) {
    free(owned_key);
    return hey_llvm_nil_value();
  }
  HeyStr str_key = hey_str_from_bytes(key_bytes, key_length);
  free(owned_key);
  void *slots[] = {&str_key};
  HeyFrameCleanup frame;
  hey_frame_cleanup_push(&frame, slots, "S", 1);
  HeyValue *res = hey_llvm_map_update_str_value(map, &str_key, default_value, updater);
  hey_str_release(&str_key);
  HeyStr empty_s = hey_str_empty();
  memcpy(&str_key, &empty_s, sizeof(HeyStr));
  hey_frame_cleanup_pop(&frame);
  return res;
}

/* ============================================================================
 * M2.2: Single-probe SwissTable OP_MAP_UPSERT runtime fast paths
 * ============================================================================ */
static inline HeyValue *hey_map_upsert_prepare_unique(HeyValue *map, int take_receiver, HeyJsonObject **out_obj) {
  if (__builtin_expect(!map || (map->kind != HEY_JSON && map->kind != HEY_NIL), 0)) {
    if (take_receiver && map) hey_llvm_release_value_ptr(map);
    hey_runtime_error("put expects an object");
    *out_obj = NULL;
    return hey_llvm_nil_value();
  }
  if (!take_receiver) {
    HeyValue cloned = hey_value_clone(*map);
    map = hey_llvm_box_value(cloned);
  } else if (__builtin_expect(map->box_refs != 0u, 0)) {
    HeyValue cloned = hey_value_clone(*map);
    hey_llvm_release_value_ptr(map);
    map = hey_llvm_box_value(cloned);
  }
  HeyJsonObject *obj = map->kind == HEY_JSON ? map->as.json_value : NULL;
  if (!obj) {
    obj = hey_json_object_new();
    map->kind = HEY_JSON;
    map->as.json_value = obj;
  } else if (!hey_rc_write_decision(hey_rc_object_is_unique(obj))) {
    HeyJsonObject *copy = hey_json_object_clone(obj);
    hey_json_object_release(obj);
    obj = copy;
    map->as.json_value = obj;
  }
  *out_obj = obj;
  return map;
}

static inline HeyValue hey_map_upsert_add_values_core(HeyValue left, HeyValue right) {
  if (__builtin_expect(left.kind == HEY_INT && right.kind == HEY_INT, 1)) {
    long sum = 0;
    if (__builtin_expect(!__builtin_add_overflow(left.as.int_value, right.as.int_value, &sum), 1)) {
      HeyValue out = {0};
      out.kind = HEY_INT;
      out.as.int_value = sum;
      return out;
    }
  } else if (left.kind == HEY_FLOAT && right.kind == HEY_FLOAT) {
    double sum = hey_mir_rt_check_f64_finite(left.as.float_value + right.as.float_value);
    HeyValue out = {0};
    out.kind = HEY_FLOAT;
    out.as.float_value = sum;
    return out;
  }
  HeyValue *lb = hey_llvm_box_value(hey_value_clone(left));
  HeyValue *rb = hey_llvm_box_value(hey_value_clone(right));
  void *add_slots[] = {&lb, &rb};
  HeyFrameCleanup add_frame;
  hey_frame_cleanup_push(&add_frame, add_slots, "vv", 2);
  HeyValue *sum_b = hey_llvm_add_value(lb, rb);
  hey_frame_cleanup_pop(&add_frame);
  hey_llvm_release_value_ptr(lb);
  hey_llvm_release_value_ptr(rb);
  return hey_runtime_take_boxed_value(sum_b, hey_nil());
}

static HeyValue *hey_map_upsert_add_str_val_impl(
    HeyValue *map, const HeyStr *key, HeyValue *init_val, HeyValue *delta_val,
    int64_t add_on_insert, int take_receiver) {
  if (__builtin_expect(!key, 0)) {
    if (take_receiver && map) hey_llvm_release_value_ptr(map);
    hey_runtime_error("put expects a key");
    return hey_llvm_nil_value();
  }
  HeyJsonObject *obj = NULL;
  map = hey_map_upsert_prepare_unique(map, take_receiver, &obj);
  if (!obj) return map;
  hey_alloc_count(HEY_SHARD_JSON_PUTS);
  const char *kdata = hey_str_data(key);
  size_t klen = hey_str_length(key);
  int inserted = 0;
  int share = hey_str_can_share_sds_key(key, kdata, klen);
  HeyValue *slot = hey_json_object_probe_or_insert(obj, kdata ? kdata : "", klen, share, &inserted);
  HeyValue dv = delta_val ? *delta_val : hey_nil();
  if (__builtin_expect(!inserted, 1)) {
    if (__builtin_expect(slot->kind == HEY_INT && dv.kind == HEY_INT, 1)) {
      long sum = 0;
      if (__builtin_expect(!__builtin_add_overflow(slot->as.int_value, dv.as.int_value, &sum), 1)) {
        slot->as.int_value = sum;
        return map;
      }
    } else if (__builtin_expect(slot->kind == HEY_FLOAT && dv.kind == HEY_FLOAT, 1)) {
      void *f_slots[] = {&map};
      HeyFrameCleanup f_frame;
      hey_frame_cleanup_push(&f_frame, f_slots, "v", 1);
      slot->as.float_value = hey_mir_rt_check_f64_finite(slot->as.float_value + dv.as.float_value);
      hey_frame_cleanup_pop(&f_frame);
      return map;
    }
    HeyValue prev = *slot;
    hey_slot_clear_nil(slot);
    void *u_slots[] = {&map, &prev};
    HeyFrameCleanup u_frame;
    hey_frame_cleanup_push(&u_frame, u_slots, "vV", 2);
    HeyValue next = hey_map_upsert_add_values_core(prev, dv);
    hey_frame_cleanup_pop(&u_frame);
    hey_value_release(prev);
    hey_rc_assert_acyclic(obj, next, "hey_map_upsert_add");
    hey_slot_write_payload(slot, next);
    return map;
  }
  HeyValue iv = init_val ? *init_val : hey_nil();
  HeyValue first;
  if (add_on_insert) {
    void *i_slots[] = {&map};
    HeyFrameCleanup i_frame;
    hey_frame_cleanup_push(&i_frame, i_slots, "v", 1);
    first = hey_map_upsert_add_values_core(iv, dv);
    hey_frame_cleanup_pop(&i_frame);
  } else {
    first = hey_value_clone(iv);
  }
  hey_rc_assert_acyclic(obj, first, "hey_map_upsert_add");
  hey_slot_write_payload(slot, first);
  return map;
}

static HeyValue *hey_map_upsert_add_val_impl(
    HeyValue *map, HeyValue *key, HeyValue *init_val, HeyValue *delta_val,
    int64_t add_on_insert, int take_receiver) {
  if (__builtin_expect(key && key->kind == HEY_STRING && map != key, 1)) {
    HeyStr ks = hey_value_to_heystr_borrowed(key);
    return hey_map_upsert_add_str_val_impl(map, &ks, init_val, delta_val, add_on_insert, take_receiver);
  }
  if (!key) {
    if (take_receiver && map) hey_llvm_release_value_ptr(map);
    hey_runtime_error("put expects a key");
    return hey_llvm_nil_value();
  }
  HeyValue key_peek = *key;
  char *owned_key = NULL;
  const char *key_bytes = NULL;
  size_t key_length = 0;
  HeyValue *owned_map = take_receiver ? map : NULL;
  void *k_slots[] = {&owned_map, &owned_key};
  HeyFrameCleanup k_frame;
  hey_frame_cleanup_push(&k_frame, k_slots, "vf", 2);
  int key_ok = hey_map_key_bytes(&key_peek, "put", &owned_key, &key_bytes, &key_length);
  hey_frame_cleanup_pop(&k_frame);
  if (!key_ok) {
    free(owned_key);
    if (take_receiver && map) hey_llvm_release_value_ptr(map);
    return hey_llvm_nil_value();
  }
  HeyStr str_key = hey_str_from_bytes(key_bytes, key_length);
  free(owned_key);
  void *s_slots[] = {&str_key};
  HeyFrameCleanup s_frame;
  hey_frame_cleanup_push(&s_frame, s_slots, "S", 1);
  HeyValue *res = hey_map_upsert_add_str_val_impl(map, &str_key, init_val, delta_val, add_on_insert, take_receiver);
  hey_frame_cleanup_pop(&s_frame);
  hey_str_release(&str_key);
  return res;
}

HeyValue *hey_map_upsert_add_str_val_take_receiver(HeyValue *map, const HeyStr *key, HeyValue *init_val, HeyValue *delta_val, int64_t add_on_insert) {
  return hey_map_upsert_add_str_val_impl(map, key, init_val, delta_val, add_on_insert, 1);
}
HeyValue *hey_map_upsert_add_str_val(HeyValue *map, const HeyStr *key, HeyValue *init_val, HeyValue *delta_val, int64_t add_on_insert) {
  return hey_map_upsert_add_str_val_impl(map, key, init_val, delta_val, add_on_insert, 0);
}
HeyValue *hey_map_upsert_add_val_take_receiver(HeyValue *map, HeyValue *key, HeyValue *init_val, HeyValue *delta_val, int64_t add_on_insert) {
  return hey_map_upsert_add_val_impl(map, key, init_val, delta_val, add_on_insert, 1);
}
HeyValue *hey_map_upsert_add_val(HeyValue *map, HeyValue *key, HeyValue *init_val, HeyValue *delta_val, int64_t add_on_insert) {
  return hey_map_upsert_add_val_impl(map, key, init_val, delta_val, add_on_insert, 0);
}

static HeyValue *hey_map_upsert_add_i64_str_impl(
    HeyValue *map, const HeyStr *key, int64_t init_val, int64_t delta_val,
    int64_t add_on_insert, int take_receiver) {
  HeyValue iv = {0}; iv.kind = HEY_INT; iv.as.int_value = (long)init_val;
  HeyValue dv = {0}; dv.kind = HEY_INT; dv.as.int_value = (long)delta_val;
  return hey_map_upsert_add_str_val_impl(map, key, &iv, &dv, add_on_insert, take_receiver);
}

static HeyValue *hey_map_upsert_add_f64_str_impl(
    HeyValue *map, const HeyStr *key, double init_val, double delta_val,
    int64_t add_on_insert, int take_receiver) {
  HeyValue iv = {0}; iv.kind = HEY_FLOAT; iv.as.float_value = init_val;
  HeyValue dv = {0}; dv.kind = HEY_FLOAT; dv.as.float_value = delta_val;
  return hey_map_upsert_add_str_val_impl(map, key, &iv, &dv, add_on_insert, take_receiver);
}

HeyValue *hey_map_upsert_add_i64_str_take_receiver(HeyValue *map, const HeyStr *key, int64_t init_val, int64_t delta_val, int64_t add_on_insert) {
  return hey_map_upsert_add_i64_str_impl(map, key, init_val, delta_val, add_on_insert, 1);
}
HeyValue *hey_map_upsert_add_i64_str(HeyValue *map, const HeyStr *key, int64_t init_val, int64_t delta_val, int64_t add_on_insert) {
  return hey_map_upsert_add_i64_str_impl(map, key, init_val, delta_val, add_on_insert, 0);
}
HeyValue *hey_map_upsert_add_i64_val_take_receiver(HeyValue *map, HeyValue *key, int64_t init_val, int64_t delta_val, int64_t add_on_insert) {
  HeyValue iv = {0}; iv.kind = HEY_INT; iv.as.int_value = (long)init_val;
  HeyValue dv = {0}; dv.kind = HEY_INT; dv.as.int_value = (long)delta_val;
  return hey_map_upsert_add_val_impl(map, key, &iv, &dv, add_on_insert, 1);
}
HeyValue *hey_map_upsert_add_i64_val(HeyValue *map, HeyValue *key, int64_t init_val, int64_t delta_val, int64_t add_on_insert) {
  HeyValue iv = {0}; iv.kind = HEY_INT; iv.as.int_value = (long)init_val;
  HeyValue dv = {0}; dv.kind = HEY_INT; dv.as.int_value = (long)delta_val;
  return hey_map_upsert_add_val_impl(map, key, &iv, &dv, add_on_insert, 0);
}
HeyValue *hey_map_upsert_add_f64_str_take_receiver(HeyValue *map, const HeyStr *key, double init_val, double delta_val, int64_t add_on_insert) {
  return hey_map_upsert_add_f64_str_impl(map, key, init_val, delta_val, add_on_insert, 1);
}
HeyValue *hey_map_upsert_add_f64_str(HeyValue *map, const HeyStr *key, double init_val, double delta_val, int64_t add_on_insert) {
  return hey_map_upsert_add_f64_str_impl(map, key, init_val, delta_val, add_on_insert, 0);
}
HeyValue *hey_map_upsert_add_f64_val_take_receiver(HeyValue *map, HeyValue *key, double init_val, double delta_val, int64_t add_on_insert) {
  HeyValue iv = {0}; iv.kind = HEY_FLOAT; iv.as.float_value = init_val;
  HeyValue dv = {0}; dv.kind = HEY_FLOAT; dv.as.float_value = delta_val;
  return hey_map_upsert_add_val_impl(map, key, &iv, &dv, add_on_insert, 1);
}
HeyValue *hey_map_upsert_add_f64_val(HeyValue *map, HeyValue *key, double init_val, double delta_val, int64_t add_on_insert) {
  HeyValue iv = {0}; iv.kind = HEY_FLOAT; iv.as.float_value = init_val;
  HeyValue dv = {0}; dv.kind = HEY_FLOAT; dv.as.float_value = delta_val;
  return hey_map_upsert_add_val_impl(map, key, &iv, &dv, add_on_insert, 0);
}


HeyValue *hey_llvm_shape_value(HeyValue *arg0) {
  HeyValue v0 = arg0 ? hey_value_clone(*arg0) : hey_nil();
  return hey_llvm_box_value(hey_shape_value(v0));
}

HeyValue *hey_llvm_shape_id_value(HeyValue *arg0) {
  HeyValue v0 = arg0 ? hey_value_clone(*arg0) : hey_nil();
  return hey_llvm_box_value(hey_shape_id_value(v0));
}

/* ============================================================================
 * Container Core Constructors, Result, Isolation, Allocations & Ops Registration
 * ============================================================================ */

static const char *const hey_result_keys[5] = {"kind", "ok", "value", "error", "code"};

HEY_RT_INTERNAL HeyValue hey_result_make(int ok, HeyValue value, HeyValue error, HeyValue code) {
  HeyJsonObject *out = hey_json_shaped_new_uninit(hey_result_keys, 5);
  HeyValue *values = hey_json_shaped_values(out);
  values[0] = hey_string_from_backing(HEY_PERMANENT_RESULT, 0, HEY_PERMANENT_RESULT->length, 0);
  values[1] = hey_bool(ok);
  values[2] = hey_value_for_storage(value);
  values[3] = hey_value_for_storage(error);
  values[4] = hey_value_for_storage(code);
  return hey_json_value_take(out);
}

HEY_RT_INTERNAL HeyValue hey_result_ok_take(HeyValue value) {
  return hey_result_make(1, value, hey_string_from_str_owned(hey_str_empty()), hey_string_from_backing(HEY_PERMANENT_OK, 0, HEY_PERMANENT_OK->length, 0));
}

HEY_RT_INTERNAL HeyValue hey_result_error_with_value_take(const char *code, const char *message, HeyValue value) {
  return hey_result_make(0, value, hey_string(message ? message : ""), hey_string(code ? code : "error"));
}

HEY_RT_INTERNAL HeyValue hey_result_error_cstr(const char *code, const char *message) {
  return hey_result_error_with_value_take(code, message, hey_nil());
}

HEY_RT_INTERNAL HeyJsonObject *hey_json_object_new(void) {
  hey_rt_containers_ensure_ops();
  HeyJsonObject *object = (HeyJsonObject *)hey_region_carve_object(sizeof(HeyJsonObject));
  unsigned char in_region = object ? HEY_JSON_OBJ_REGION_HEADER : 0u;
  if (!object) {
    object = (HeyJsonObject *)hey_small_take(sizeof(HeyJsonObject));
    hey_alloc_note_xmalloc(sizeof(HeyJsonObject));
  }
  object->refs = 1;
  object->entries = NULL;
  object->count = 0;
  object->capacity = 0;
  object->shape_id = hey_empty_object_shape_id();
  object->index = NULL;
  object->keys_borrowed = 0;
  object->in_region = in_region;
  return object;
}

HEY_RT_INTERNAL void hey_json_object_promote_borrowed_keys(HeyJsonObject *object) {
  if (!object || !object->keys_borrowed) return;
  for (size_t i = 0; i < object->count; i++) object->entries[i].key = hey_json_key_copy_range(object->entries[i].key, strlen(object->entries[i].key));
  object->keys_borrowed = 0;
}

_Static_assert(sizeof(HeyJsonObject) % 16 != 0, "inline entries are told apart by address; see hey_json_object_entries_inline");
HEY_RT_INTERNAL int hey_json_object_entries_inline(const HeyJsonObject *object) {
  return object->entries == (const HeyJsonPair *)(const void *)(object + 1);
}

HEY_RT_INTERNAL void hey_json_object_unshape(HeyJsonObject *object) {
  if (!object) return;
  if (hey_json_object_is_flat(object)) {
    uint32_t count = object->count;
    unsigned char in_region = (object->capacity & HEY_JSON_SHAPED_REGION_FLAG) ? HEY_JSON_OBJ_REGION_HEADER : 0u;
    const HeyFlatRecordDesc *desc = hey_json_flat_desc(object);
    size_t bytes = ((size_t)count + 1u) * sizeof(HeyJsonPair);
    HeyJsonPair *entries = in_region ? (HeyJsonPair *)hey_region_carve_aux_for(object, bytes) : NULL;
    if (entries) in_region |= HEY_JSON_OBJ_REGION_ENTRIES;
    else entries = (HeyJsonPair *)hey_xmalloc(bytes);
    for (uint32_t i = 0; i < count; i++) {
      entries[i].key = (char *)desc->keys[i];
      HeyValue tmp;
      HeyValue *sv = hey_json_flat_slot_value_into(object, i, &tmp);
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
  if (!hey_json_object_is_shaped(object)) return;
  uint32_t count = object->count;
  unsigned char in_region = (object->capacity & HEY_JSON_SHAPED_REGION_FLAG) ? HEY_JSON_OBJ_REGION_HEADER : 0u;
  const char *const *keys = hey_json_shaped_keys(object);
  HeyValue *values = hey_json_shaped_values(object);
  size_t bytes = ((size_t)count + 1u) * sizeof(HeyJsonPair);
  HeyJsonPair *entries = in_region ? (HeyJsonPair *)hey_region_carve_aux_for(object, bytes) : NULL;
  if (entries) in_region |= HEY_JSON_OBJ_REGION_ENTRIES;
  else entries = (HeyJsonPair *)hey_xmalloc(bytes);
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

HEY_RT_INTERNAL HeyJsonPair *hey_json_object_grow_entries(HeyJsonObject *object, size_t capacity) {
  size_t bytes = capacity * sizeof(HeyJsonPair);
  if (object->in_region & HEY_JSON_OBJ_REGION_HEADER) {
    HeyJsonPair *carved = (HeyJsonPair *)hey_region_carve_aux_for(object, bytes);
    if (carved) {
      if (object->count && object->entries) memcpy(carved, object->entries, object->count * sizeof(HeyJsonPair));
      if (object->entries && !hey_json_object_entries_inline(object) && !(object->in_region & HEY_JSON_OBJ_REGION_ENTRIES)) {
        free(object->entries);
      }
      object->in_region |= HEY_JSON_OBJ_REGION_ENTRIES;
      return carved;
    }
  }
  if (!hey_json_object_entries_inline(object) && !(object->in_region & HEY_JSON_OBJ_REGION_ENTRIES)) {
    return (HeyJsonPair *)hey_xrealloc(object->entries, bytes);
  }
  HeyJsonPair *grown = (HeyJsonPair *)hey_xmalloc(bytes);
  if (object->count && object->entries) memcpy(grown, object->entries, object->count * sizeof(HeyJsonPair));
  object->in_region &= (unsigned char)~HEY_JSON_OBJ_REGION_ENTRIES;
  return grown;
}

#define HEY_JSON_OBJECT_MIN_CAPACITY 4

HEY_RT_INTERNAL void hey_json_object_reserve(HeyJsonObject *object, size_t needed) {
  HEY_RC_ASSERT_LIVE("json_object", "hey_json_object_reserve", object);
  hey_json_object_unshape(object);
  if (object->capacity >= needed) return;
  size_t next = object->capacity ? object->capacity : HEY_JSON_OBJECT_MIN_CAPACITY;
  while (next < needed) next *= 2;
  if (next > HEY_JSON_OBJECT_MAX_CAPACITY) next = HEY_JSON_OBJECT_MAX_CAPACITY;
  if (needed > HEY_JSON_OBJECT_MAX_CAPACITY) { fprintf(stderr, "hey: a record cannot hold more than %zu keys\n", HEY_JSON_OBJECT_MAX_CAPACITY); abort(); }
  HeyJsonPair *grown = hey_json_object_grow_entries(object, next);
  object->entries = grown;
  object->capacity = next;
}

/* L-ACT-36 Gap B: Zero-Copy Atomic-RC Freeze-on-Share.
 * Checks whether a value graph can be safely frozen in place for cross-actor sharing.
 * Containers holding capturing callables (thread-affine first_reader_tid) or actor-governed
 * IO handles fall back to hey_value_copy_isolated so those invariants remain strictly enforced. */
static int hey_value_can_freeze_shared(HeyValue value) {
  switch (value.kind) {
  case HEY_INT:
  case HEY_FLOAT:
  case HEY_BOOL:
  case HEY_NIL:
  case HEY_ACTOR:
  case HEY_STRING:
  case HEY_BYTES:
  case HEY_BIGINT:
  case HEY_SECRET:
  case HEY_TENSOR:
  case HEY_NATIVE_HANDLE:
  case HEY_STOP:
    return 1;
  case HEY_IO_HANDLE:
    return !(value.as.io_handle_value && hey_io_kind_is_actor_governed(value.as.io_handle_value->io_kind));
  case HEY_CALLABLE:
  case HEY_ACTOR_DEFINITION: {
    HeyCallable *c = value.as.callable_value;
    if (!c) return 1;
    HeyValue env = c->environment;
    return env.kind == HEY_NIL || (env.kind == HEY_ARRAY && env.as.array_value && env.as.array_value->count == 0);
  }
  case HEY_ARRAY: {
    HeyJsonArray *arr = value.as.array_value;
    if (!arr) return 1;
    size_t refs = __atomic_load_n(&arr->refs, __ATOMIC_ACQUIRE);
    if (refs >= HEY_IMMORTAL_REFS_SZ || (refs & HEY_RC_SHARED_ATOMIC_BIT_SZ)) return 1;
    HeyArrayRepr frz_repr = hey_json_array_repr(arr);
    if (frz_repr == HEY_ARRAY_REPR_BOXED && arr->storage.items) {
      for (size_t i = 0; i < arr->count; i++) {
        if (!hey_value_can_freeze_shared(arr->storage.items[i])) return 0;
      }
    } else if (frz_repr == HEY_ARRAY_REPR_RECORD && arr->storage.rec_buf && arr->storage.rec_buf->has_managed) {
      const HeyRecordArrayBuf *buf = arr->storage.rec_buf;
      unsigned char *base = hey_record_array_data(buf);
      if (buf->desc) {
        const HeyFlatRecordDesc *desc = buf->desc;
        for (size_t i = 0; i < arr->count; i++) {
          unsigned char *row = base + i * (size_t)buf->elem_bytes;
          for (uint32_t k = 0; k < buf->field_count; k++) {
            if (desc->slot_kinds[k] == HEY_FLAT_SLOT_VALUE) {
              HeyValue *sv = (HeyValue *)(void *)(row + desc->offsets[k] - HEY_JSON_SHAPED_VALUES_OFFSET);
              if (!hey_value_can_freeze_shared(*sv)) return 0;
            }
          }
        }
      } else {
        HeyValue *vals = (HeyValue *)(void *)base;
        size_t total = arr->count * (size_t)buf->field_count;
        for (size_t i = 0; i < total; i++) {
          if (!hey_value_can_freeze_shared(vals[i])) return 0;
        }
      }
    }
    return 1;
  }
  case HEY_JSON: {
    HeyJsonObject *obj = value.as.json_value;
    if (!obj) return 1;
    uint32_t refs = __atomic_load_n(&obj->refs, __ATOMIC_ACQUIRE);
    if (refs >= HEY_IMMORTAL_REFS32 || (refs & HEY_RC_SHARED_ATOMIC_BIT32)) return 1;
    if (hey_json_object_is_flat(obj)) {
      const HeyFlatRecordDesc *desc = hey_json_flat_desc(obj);
      if ((desc->flags & 1u) != 0u) {
        for (uint32_t i = 0; i < obj->count; i++) {
          if (desc->slot_kinds[i] == HEY_FLAT_SLOT_VALUE) {
            HeyValue *sv = (HeyValue *)(void *)((unsigned char *)obj + desc->offsets[i]);
            if (!hey_value_can_freeze_shared(*sv)) return 0;
          }
        }
      }
    } else if (hey_json_object_is_shaped(obj)) {
      HeyValue *vals = hey_json_shaped_values(obj);
      for (uint32_t i = 0; i < obj->count; i++) {
        if (!hey_value_can_freeze_shared(vals[i])) return 0;
      }
    } else {
      for (uint32_t i = 0; i < obj->count; i++) {
        if (!hey_value_can_freeze_shared(obj->entries[i].value)) return 0;
      }
    }
    return 1;
  }
  default:
    return 0;
  }
}

/* Freeze/evacuate a child slot of a container being frozen for cross-actor sharing.
 * Caller has suspended HeyRegion allocations (hey_region_suspend_begin). Consumes `child`. */
static HeyValue hey_value_freeze_shared_value(HeyValue child, int regions_open) {
  if (child.kind == HEY_STRING) {
    if (hey_value_str_is_owned_sds(&child)) {
      HeyStringBacking *backing = hey_sds_header(hey_string_value_data(&child));
      if (regions_open && hey_string_backing_in_region(backing)) {
        HeyValue promoted = hey_string_from_range(hey_string_value_data(&child), hey_string_value_length(&child));
        hey_value_release(child);
        if (hey_value_str_is_owned_sds(&promoted)) {
          hey_string_backing_mark_shared(hey_sds_header(hey_string_value_data(&promoted)));
        }
        return hey_value_for_storage(promoted);
      }
      hey_string_backing_mark_shared(backing);
    }
    return hey_value_for_storage(child);
  }
  if (child.kind == HEY_ARRAY && child.as.array_value) {
    HeyJsonArray *arr = child.as.array_value;
    size_t refs = __atomic_load_n(&arr->refs, __ATOMIC_ACQUIRE);
    if (refs >= HEY_IMMORTAL_REFS_SZ || (refs & HEY_RC_SHARED_ATOMIC_BIT_SZ)) {
      return hey_value_for_storage(child);
    }
    if (hey_json_array_in_region(arr) || hey_json_array_storage_in_region(arr)) {
      HeyValue promoted = hey_value_copy_isolated(child);
      hey_value_release(child);
      return hey_value_freeze_shared_value(promoted, regions_open);
    }
    HeyArrayRepr fsv_repr = hey_json_array_repr(arr);
    if (fsv_repr == HEY_ARRAY_REPR_RECORD && arr->storage.rec_buf) {
      /* P0-B1: materialize before setting HEY_RC_SHARED_ATOMIC_BIT_SZ so shared record arrays
       * never mutate on read and every element object freezes with HEY_RC_SHARED_ATOMIC_BIT32. */
      hey_json_array_ensure_boxed(arr);
      fsv_repr = hey_json_array_repr(arr);
    }
    if (fsv_repr == HEY_ARRAY_REPR_BOXED && arr->storage.items) {
      for (size_t i = 0; i < arr->count; i++) {
        arr->storage.items[i] = hey_value_freeze_shared_value(arr->storage.items[i], regions_open);
      }
    }
    __atomic_fetch_or(&arr->refs, HEY_RC_SHARED_ATOMIC_BIT_SZ, __ATOMIC_RELEASE);
    return hey_value_for_storage(child);
  }
  if (child.kind == HEY_JSON && child.as.json_value) {
    HeyJsonObject *obj = child.as.json_value;
    uint32_t refs = __atomic_load_n(&obj->refs, __ATOMIC_ACQUIRE);
    if (refs >= HEY_IMMORTAL_REFS32 || (refs & HEY_RC_SHARED_ATOMIC_BIT32)) {
      return hey_value_for_storage(child);
    }
    int shaped = hey_json_object_is_shaped(obj);
    int flat = hey_json_object_is_flat(obj);
    int in_reg = (shaped || flat) ? ((obj->capacity & HEY_JSON_SHAPED_REGION_FLAG) != 0)
                                  : (obj->in_region != 0);
    if (in_reg) {
      HeyValue promoted = hey_value_copy_isolated(child);
      hey_value_release(child);
      return hey_value_freeze_shared_value(promoted, regions_open);
    }
    if (flat) {
      const HeyFlatRecordDesc *desc = hey_json_flat_desc(obj);
      if (!obj->shape_id) {
        obj->shape_id = hey_shaped_keys_shape_id(desc->keys, obj->count);
      }
      if ((desc->flags & 1u) != 0u) {
        for (uint32_t i = 0; i < obj->count; i++) {
          if (desc->slot_kinds[i] == HEY_FLAT_SLOT_VALUE) {
            HeyValue *sv = (HeyValue *)(void *)((unsigned char *)obj + desc->offsets[i]);
            *sv = hey_value_freeze_shared_value(*sv, regions_open);
          }
        }
      }
    } else if (shaped) {
      if (!obj->shape_id) {
        obj->shape_id = hey_shaped_keys_shape_id(hey_json_shaped_keys(obj), obj->count);
      }
      HeyValue *vals = hey_json_shaped_values(obj);
      for (uint32_t i = 0; i < obj->count; i++) {
        vals[i] = hey_value_freeze_shared_value(vals[i], regions_open);
      }
    } else {
      for (uint32_t i = 0; i < obj->count; i++) {
        if (!obj->keys_borrowed && obj->entries[i].key) {
          if (regions_open && hey_string_backing_in_region(hey_sds_header(obj->entries[i].key))) {
            char *old_key = obj->entries[i].key;
            obj->entries[i].key = hey_sds_new(old_key, hey_sds_length(old_key));
            hey_sds_release(old_key);
          }
          hey_string_backing_mark_shared(hey_sds_header(obj->entries[i].key));
        }
        obj->entries[i].value = hey_value_freeze_shared_value(obj->entries[i].value, regions_open);
      }
      /* Soundness Invariant #3: pre-seal ALL read-side lazy caches before publish. */
      if (!obj->shape_id) hey_json_object_refresh_shape(obj);
      if (!obj->index && obj->count >= HEY_JSON_INDEX_THRESHOLD) hey_json_index_build(obj);
    }
    __atomic_fetch_or(&obj->refs, HEY_RC_SHARED_ATOMIC_BIT32, __ATOMIC_RELEASE);
    return hey_value_for_storage(child);
  }
  return hey_value_for_storage(child);
}

static inline HeyValue hey_value_isolate_owned_child(HeyValue child) {
  if (child.kind == HEY_IO_HANDLE) {
    if (child.as.io_handle_value) {
      atomic_store_explicit(&child.as.io_handle_value->shared_cross_thread, 1, memory_order_release);
      if (hey_io_kind_is_actor_governed(child.as.io_handle_value->io_kind)) {
        hey_alloc_stats_add(&hey_alloc_stats.io_governed_clones, 1);
      }
    }
    return hey_value_for_storage(child);
  }
  return hey_value_isolate_owned(child);
}

/* Fixed-point magnitudes for parse_fixed accumulate unsigned and are checked
 * against the signed 64-bit range of their sign, so the negative end keeps its one extra value. */
#define HEY_FIXED_MAGNITUDE_LIMIT ((unsigned long)LONG_MAX + 1UL)

HEY_RT_INTERNAL int hey_fixed_digit_push(unsigned long *value, unsigned long digit) {
  if (*value > (HEY_FIXED_MAGNITUDE_LIMIT - digit) / 10) return 0;
  *value = *value * 10 + digit;
  return 1;
}

/* *out = sign * (whole * factor + fraction) when that fits in 64 bits; FRACTION is below FACTOR. */
HEY_RT_INTERNAL int hey_fixed_compose(unsigned long whole, unsigned long factor, unsigned long fraction, int negative, long *out) {
  unsigned long limit = negative ? HEY_FIXED_MAGNITUDE_LIMIT : (unsigned long)LONG_MAX;
  if (whole > (limit - fraction) / factor) return 0;
  unsigned long magnitude = whole * factor + fraction;
  *out = !negative ? (long)magnitude : magnitude == HEY_FIXED_MAGNITUDE_LIMIT ? LONG_MIN : -(long)magnitude;
  return 1;
}

HEY_RT_INTERNAL long hey_object_field_int(HeyValue object, const char *key, long fallback) {
  HeyValue field = hey_json_get_key_borrowed(&object, key);
  long out = fallback;
  if (field.kind == HEY_INT) out = field.as.int_value;
  hey_value_release(field);
  return out;
}

HEY_RT_INTERNAL HeyValue hey_value_isolate_owned(HeyValue value) {
  /* Immediate scalars and actor handles carry no mutable heap backing and need zero isolation work. */
  if (__builtin_expect(value.kind == HEY_INT || value.kind == HEY_FLOAT ||
                       value.kind == HEY_BOOL || value.kind == HEY_NIL ||
                       value.kind == HEY_ACTOR, 1)) {
    return value;
  }
  if (value.kind == HEY_IO_HANDLE) {
    return hey_rt_io_handle_cross_actor_fn ? hey_rt_io_handle_cross_actor_fn(value) : value;
  }
  if (value.kind == HEY_STRING) {
    if (hey_value_str_is_owned_sds(&value)) {
      HeyStringBacking *backing = hey_sds_header(hey_string_value_data(&value));
      if (__builtin_expect(__atomic_load_n(&hey_regions_ever_opened, __ATOMIC_RELAXED), 0) &&
          hey_string_backing_in_region(backing)) {
        HeyValue isolated = hey_value_copy_isolated(value);
        hey_value_release(value);
        return isolated;
      }
      hey_string_backing_mark_shared(backing);
    }
    return hey_value_for_storage(value);
  }
  if (value.kind == HEY_ARRAY && value.as.array_value) {
    HeyJsonArray *array = value.as.array_value;
    size_t refs = __atomic_load_n(&array->refs, __ATOMIC_ACQUIRE);
    /* Fast path 0: already frozen shared-atomic or immortal -> O(1) zero-copy handoff. */
    if (refs >= HEY_IMMORTAL_REFS_SZ || (refs & HEY_RC_SHARED_ATOMIC_BIT_SZ)) {
      return hey_value_for_storage(value);
    }
    int in_reg = hey_json_array_in_region(array) || hey_json_array_storage_in_region(array);
    int can_move = hey_rc_count_is_unique(refs) && !in_reg;
    int can_freeze = !can_move && !in_reg;
#ifdef HEY_RUNTIME_TEST_HOOKS
    if (hey_violate_cow_uniqueness_enabled) { can_move = 0; can_freeze = 0; }
#endif
    if (can_move) {
      HeyArrayRepr repr = hey_json_array_repr(array);
      if (repr == HEY_ARRAY_REPR_BOXED && array->storage.items) {
        for (size_t i = 0; i < array->count; i++) {
          array->storage.items[i] = hey_value_isolate_owned_child(array->storage.items[i]);
        }
      } else if (repr == HEY_ARRAY_REPR_RECORD && array->storage.rec_buf && array->storage.rec_buf->has_managed) {
        const HeyRecordArrayBuf *buf = array->storage.rec_buf;
        unsigned char *base = hey_record_array_data(buf);
        if (buf->desc) {
          const HeyFlatRecordDesc *desc = buf->desc;
          for (size_t i = 0; i < array->count; i++) {
            unsigned char *row = base + i * (size_t)buf->elem_bytes;
            for (uint32_t k = 0; k < buf->field_count; k++) {
              if (desc->slot_kinds[k] == HEY_FLAT_SLOT_VALUE) {
                HeyValue *sv = (HeyValue *)(void *)(row + desc->offsets[k] - HEY_JSON_SHAPED_VALUES_OFFSET);
                *sv = hey_value_isolate_owned_child(*sv);
              }
            }
          }
        } else {
          HeyValue *vals = (HeyValue *)(void *)base;
          size_t total = array->count * (size_t)buf->field_count;
          for (size_t i = 0; i < total; i++) {
            vals[i] = hey_value_isolate_owned_child(vals[i]);
          }
        }
      }
      return hey_value_for_storage(value);
    }
    if (can_freeze && hey_value_can_freeze_shared(value)) {
      int regions_open = __atomic_load_n(&hey_regions_ever_opened, __ATOMIC_RELAXED);
      HeyRegionSuspend susp = hey_region_suspend_begin();
      HeyValue frozen = hey_value_freeze_shared_value(value, regions_open);
      hey_region_suspend_end(susp);
      return frozen;
    }
  }
  if (value.kind == HEY_JSON && value.as.json_value) {
    HeyJsonObject *object = value.as.json_value;
    uint32_t refs = __atomic_load_n(&object->refs, __ATOMIC_ACQUIRE);
    /* Fast path 0: already frozen shared-atomic or immortal -> O(1) zero-copy handoff. */
    if (refs >= HEY_IMMORTAL_REFS32 || (refs & HEY_RC_SHARED_ATOMIC_BIT32)) {
      return hey_value_for_storage(value);
    }
    int shaped = hey_json_object_is_shaped(object);
    int flat = hey_json_object_is_flat(object);
    int in_reg = (shaped || flat) ? ((object->capacity & HEY_JSON_SHAPED_REGION_FLAG) != 0)
                                  : (object->in_region != 0);
    int can_move = hey_rc_count_is_unique((size_t)refs) && !in_reg;
    int can_freeze = !can_move && !in_reg;
#ifdef HEY_RUNTIME_TEST_HOOKS
    if (hey_violate_cow_uniqueness_enabled) { can_move = 0; can_freeze = 0; }
#endif
    if (can_move) {
      if (flat) {
        const HeyFlatRecordDesc *desc = hey_json_flat_desc(object);
        if ((desc->flags & 1u) != 0u) {
          for (uint32_t i = 0; i < object->count; i++) {
            if (desc->slot_kinds[i] == HEY_FLAT_SLOT_VALUE) {
              HeyValue *sv = (HeyValue *)(void *)((unsigned char *)object + desc->offsets[i]);
              *sv = hey_value_isolate_owned_child(*sv);
            }
          }
        }
      } else if (shaped) {
        HeyValue *values = hey_json_shaped_values(object);
        for (uint32_t i = 0; i < object->count; i++) {
          values[i] = hey_value_isolate_owned_child(values[i]);
        }
      } else {
        int regions_open = __atomic_load_n(&hey_regions_ever_opened, __ATOMIC_RELAXED);
        for (uint32_t i = 0; i < object->count; i++) {
          if (!object->keys_borrowed && object->entries[i].key) {
            if (regions_open && hey_string_backing_in_region(hey_sds_header(object->entries[i].key))) {
              char *old_key = object->entries[i].key;
              HeyRegionSuspend susp = hey_region_suspend_begin();
              object->entries[i].key = hey_sds_new(old_key, hey_sds_length(old_key));
              hey_region_suspend_end(susp);
              hey_sds_release(old_key);
            }
            hey_string_backing_mark_shared(hey_sds_header(object->entries[i].key));
          }
          object->entries[i].value = hey_value_isolate_owned_child(object->entries[i].value);
        }
      }
      return hey_value_for_storage(value);
    }
    if (can_freeze && hey_value_can_freeze_shared(value)) {
      int regions_open = __atomic_load_n(&hey_regions_ever_opened, __ATOMIC_RELAXED);
      HeyRegionSuspend susp = hey_region_suspend_begin();
      HeyValue frozen = hey_value_freeze_shared_value(value, regions_open);
      hey_region_suspend_end(susp);
      return frozen;
    }
  }
  if ((value.kind != HEY_JSON || !value.as.json_value) &&
      (value.kind != HEY_ARRAY || !value.as.array_value) &&
      (value.kind != HEY_CALLABLE || !value.as.callable_value) &&
      (value.kind != HEY_ACTOR_DEFINITION || !value.as.callable_value)) return hey_value_for_storage(value);
  HeyValue isolated = hey_value_copy_isolated(value);
  hey_value_release(value);
  return isolated;
}

HeyValue hey_argv_value(void) {
  HeyJsonArray *array = hey_json_array_new();
  pthread_mutex_lock(&hey_argv_mutex);
  for (int i = 0; i < hey_argc_snapshot; i++) hey_json_array_append_take(array, hey_string(hey_argv_snapshot[i] ? hey_argv_snapshot[i] : ""));
  pthread_mutex_unlock(&hey_argv_mutex);
  return hey_json_array_value_take(array);
}

HeyValue *hey_llvm_argv_value(void) {
  return hey_llvm_box_value(hey_argv_value());
}

HeyValue hey_allocations_value(void) {
#define HEY_STAT_SNAP(f) hey_int((long)atomic_load_explicit(&hey_alloc_stats.f, memory_order_relaxed))
#define HEY_SHARD_SNAP(f) hey_int((long)hey_alloc_shard_total(f))
  unsigned long long backings_made = hey_alloc_shard_total(HEY_SHARD_STRING_BACKINGS_MADE);
  unsigned long long backings_retired = hey_alloc_shard_total(HEY_SHARD_STRING_BACKINGS_RETIRED);
  HeyJsonObject *object = hey_json_object_new();
  hey_json_object_set_take(object, "xmalloc_calls", HEY_SHARD_SNAP(HEY_SHARD_XMALLOC_CALLS));
  hey_json_object_set_take(object, "xmalloc_bytes", HEY_SHARD_SNAP(HEY_SHARD_XMALLOC_BYTES));
  hey_json_object_set_take(object, "strdup_calls", HEY_SHARD_SNAP(HEY_SHARD_STRDUP_CALLS));
  hey_json_object_set_take(object, "strdup_bytes", HEY_SHARD_SNAP(HEY_SHARD_STRDUP_BYTES));
  hey_json_object_set_take(object, "string_values", HEY_SHARD_SNAP(HEY_SHARD_STRING_VALUES));
  hey_json_object_set_take(object, "bytes_values", HEY_SHARD_SNAP(HEY_SHARD_BYTES_VALUES));
  hey_json_object_set_take(object, "json_objects", HEY_STAT_SNAP(json_objects));
  hey_json_object_set_take(object, "json_pairs", HEY_STAT_SNAP(json_pairs));
  hey_json_object_set_take(object, "json_arrays", HEY_STAT_SNAP(json_arrays));
  hey_json_object_set_take(object, "array_appends", HEY_SHARD_SNAP(HEY_SHARD_ARRAY_APPENDS));
  hey_json_object_set_take(object, "clones", HEY_SHARD_SNAP(HEY_SHARD_CLONES));
  hey_json_object_set_take(object, "json_index_builds", HEY_SHARD_SNAP(HEY_SHARD_JSON_INDEX_BUILDS));
  hey_json_object_set_take(object, "json_index_copies", HEY_SHARD_SNAP(HEY_SHARD_JSON_INDEX_COPIES));
  hey_json_object_set_take(object, "releases", HEY_SHARD_SNAP(HEY_SHARD_RELEASES));
  hey_json_object_set_take(object, "string_grows", HEY_SHARD_SNAP(HEY_SHARD_STRING_GROWS));
  hey_json_object_set_take(object, "json_gets", HEY_SHARD_SNAP(HEY_SHARD_JSON_GETS));
  hey_json_object_set_take(object, "json_puts", HEY_SHARD_SNAP(HEY_SHARD_JSON_PUTS));
  hey_json_object_set_take(object, "json_get_key_fast", HEY_SHARD_SNAP(HEY_SHARD_JSON_GET_KEY_FAST));
  hey_json_object_set_take(object, "json_put_key_fast", HEY_SHARD_SNAP(HEY_SHARD_JSON_PUT_KEY_FAST));
  hey_json_object_set_take(object, "json_has_key_fast", HEY_SHARD_SNAP(HEY_SHARD_JSON_HAS_KEY_FAST));
  hey_json_object_set_take(object, "json_delete_key_fast", HEY_SHARD_SNAP(HEY_SHARD_JSON_DELETE_KEY_FAST));
#ifdef HEY_RUNTIME_TEST_HOOKS
  hey_json_object_set_take(object, "json_write_inplace", HEY_SHARD_SNAP(HEY_SHARD_JSON_WRITE_INPLACE));
  hey_json_object_set_take(object, "json_write_cow_copy", HEY_SHARD_SNAP(HEY_SHARD_JSON_WRITE_COW_COPY));
  hey_json_object_set_take(object, "scalar_copies", HEY_SHARD_SNAP(HEY_SHARD_SCALAR_COPIES));
  hey_json_object_set_take(object, "retains", HEY_SHARD_SNAP(HEY_SHARD_RETAINS));
  hey_json_object_set_take(object, "deep_copies", HEY_SHARD_SNAP(HEY_SHARD_DEEP_COPIES));
  hey_json_object_set_take(object, "deep_copy_bytes", HEY_SHARD_SNAP(HEY_SHARD_DEEP_COPY_BYTES));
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
    hey_json_object_set_take(object, "peak_rss_bytes", hey_int(peak));
  }
  {
    unsigned long long message_allocs = hey_alloc_shard_total(HEY_SHARD_MESSAGE_ALLOCS);
    unsigned long long message_reuses = hey_alloc_shard_total(HEY_SHARD_MESSAGE_REUSES);
    unsigned long long message_returns = hey_alloc_shard_total(HEY_SHARD_MESSAGE_RETURNS);
    unsigned long long handed_out = message_allocs + message_reuses;
    long outstanding = handed_out > message_returns ? (long)(handed_out - message_returns) : 0;
    unsigned long long peak = atomic_load_explicit(&hey_alloc_stats.message_peak_outstanding, memory_order_relaxed);
    if ((unsigned long long)outstanding > peak) peak = (unsigned long long)outstanding;
    hey_json_object_set_take(object, "message_allocs", hey_int((long)message_allocs));
    hey_json_object_set_take(object, "message_reuses", hey_int((long)message_reuses));
    hey_json_object_set_take(object, "message_returns", hey_int((long)message_returns));
    hey_json_object_set_take(object, "message_outstanding", hey_int(outstanding));
    hey_json_object_set_take(object, "message_peak_outstanding", hey_int((long)peak));
  }
  hey_json_object_set_take(object, "send_clones", HEY_SHARD_SNAP(HEY_SHARD_SEND_CLONES));
  hey_json_object_set_take(object, "send_moves", HEY_SHARD_SNAP(HEY_SHARD_SEND_MOVES));
  {
    unsigned long long boxes_made = hey_alloc_shard_total(HEY_SHARD_BOXES_MADE);
    unsigned long long boxes_retired = hey_alloc_shard_total(HEY_SHARD_BOXES_RETIRED);
    hey_json_object_set_take(object, "boxes_made", hey_int((long)boxes_made));
    hey_json_object_set_take(object, "boxes_retired", hey_int((long)boxes_retired));
    hey_json_object_set_take(object, "boxes_live", hey_int(boxes_made > boxes_retired ? (long)(boxes_made - boxes_retired) : 0));
  }
  {
    hey_json_object_set_take(object, "string_backings_made", hey_int((long)backings_made));
    hey_json_object_set_take(object, "string_backings_retired", hey_int((long)backings_retired));
    hey_json_object_set_take(object, "string_backings_live", hey_int(backings_made > backings_retired ? (long)(backings_made - backings_retired) : 0));
    hey_json_object_set_take(object, "string_releases_owned", HEY_SHARD_SNAP(HEY_SHARD_STRING_RELEASES_OWNED));
    hey_json_object_set_take(object, "string_releases_unowned", HEY_SHARD_SNAP(HEY_SHARD_STRING_RELEASES_UNOWNED));
  }
  hey_json_object_set_take(object, "io_transfer_arms", HEY_STAT_SNAP(io_transfer_arms));
  hey_json_object_set_take(object, "io_transfer_takes", HEY_STAT_SNAP(io_transfer_takes));
  hey_json_object_set_take(object, "io_transfer_poisons", HEY_STAT_SNAP(io_transfer_poisons));
  hey_json_object_set_take(object, "io_handle_closes", HEY_STAT_SNAP(io_handle_closes));
  hey_json_object_set_take(object, "io_governed_clones", HEY_STAT_SNAP(io_governed_clones));
  hey_json_object_set_take(object, "shape_interns", HEY_STAT_SNAP(shape_interns));
  hey_json_object_set_take(object, "shape_reuses", HEY_STAT_SNAP(shape_reuses));
  hey_json_object_set_take(object, "node_borrow_begins", HEY_STAT_SNAP(node_borrow_begins));
  hey_json_object_set_take(object, "node_borrow_ends", HEY_STAT_SNAP(node_borrow_ends));
  hey_json_object_set_take(object, "node_borrow_promotions", HEY_STAT_SNAP(node_borrow_promotions));
  hey_json_object_set_take(object, "shape_queries", HEY_STAT_SNAP(shape_queries));
#undef HEY_SHARD_SNAP
#undef HEY_STAT_SNAP
  return hey_json_value_take(object);
}

static HeyValue hey_rt_containers_promote_region_value(HeyValue value) {
  if (value.kind == HEY_JSON && value.as.json_value) {
    HeyJsonObject *src = value.as.json_value;
    if (hey_json_object_is_flat(src)) {
      const HeyFlatRecordDesc *desc = hey_json_flat_desc(src);
      size_t bytes = (size_t)desc->total_bytes;
      HeyJsonObject *dst = (HeyJsonObject *)hey_small_take(bytes);
      hey_alloc_note_xmalloc(bytes);
      memcpy(dst, src, bytes);
      dst->refs = 1u;
      dst->capacity = src->count | HEY_JSON_FLAT_FLAG;
      if ((desc->flags & 1u) != 0u) {
        for (uint32_t i = 0; i < src->count; i++) {
          if (desc->slot_kinds[i] == HEY_FLAT_SLOT_VALUE) {
            HeyValue *sv = (HeyValue *)(void *)((unsigned char *)src + desc->offsets[i]);
            HeyValue *dv = (HeyValue *)(void *)((unsigned char *)dst + desc->offsets[i]);
            *dv = hey_value_for_storage(hey_region_promote_value_suspended(*sv));
          }
        }
      }
      return hey_json_value_take(dst);
    }
    if (hey_json_object_is_shaped(src)) {
      HeyJsonObject *dst = hey_json_shaped_new(hey_json_shaped_keys(src), src->count);
      HeyValue *svals = hey_json_shaped_values(src);
      HeyValue *dvals = hey_json_shaped_values(dst);
      for (uint32_t i = 0; i < src->count; i++) {
        dvals[i] = hey_value_for_storage(hey_region_promote_value_suspended(svals[i]));
      }
      return hey_json_value_take(dst);
    }
    HeyJsonObject *dst = hey_json_object_new();
    if (src->count > 0) {
      hey_json_object_reserve_exact(dst, src->count);
      int borrow_keys = src->keys_borrowed;
      for (uint32_t i = 0; i < src->count; i++) {
        const char *k = hey_json_key_at(src, i);
        size_t klen = hey_json_key_length_at(src, i);
        if (borrow_keys) {
          dst->entries[i].key = (char *)k;
        } else if (k && !hey_string_backing_in_region(hey_sds_header(k))) {
          hey_sds_retain(k);
          dst->entries[i].key = (char *)k;
        } else {
          dst->entries[i].key = hey_sds_new(k ? k : "", klen);
        }
        dst->entries[i].value = hey_value_for_storage(hey_region_promote_value_suspended(*hey_json_value_at(src, i)));
      }
      dst->keys_borrowed = (unsigned char)borrow_keys;
      dst->count = src->count;
      dst->shape_id = src->shape_id;
      if (src->index) hey_json_index_copy_into(dst, src->index);
    }
    return hey_json_value_take(dst);
  }
  if (value.kind == HEY_ARRAY && value.as.array_value) {
    HeyJsonArray *src = value.as.array_value;
    HeyJsonArray *dst = hey_json_array_new();
    if (src->count == 0) return hey_json_array_value_take(dst);
    HeyArrayRepr repr = hey_json_array_repr(src);
    if (repr == HEY_ARRAY_REPR_I64 || repr == HEY_ARRAY_REPR_F64 || repr == HEY_ARRAY_REPR_BOOL) {
      size_t elem_sz = hey_json_array_elem_size(repr);
      hey_json_array_resize_storage(dst, src->count, repr);
      memcpy(dst->storage.raw_data, src->storage.raw_data, src->count * elem_sz);
      dst->count = src->count;
      return hey_json_array_value_take(dst);
    }
    if (repr == HEY_ARRAY_REPR_RECORD && src->storage.rec_buf) {
      const HeyRecordArrayBuf *sbuf = src->storage.rec_buf;
      hey_record_array_alloc_buf(dst, src->count, sbuf->desc, sbuf->keys,
                                 sbuf->shape_id, sbuf->layout_id,
                                 sbuf->field_count, sbuf->elem_bytes, sbuf->has_managed);
      unsigned char *dbase = hey_record_array_data(dst->storage.rec_buf);
      memcpy(dbase, hey_record_array_data(sbuf), src->count * (size_t)sbuf->elem_bytes);
      if (sbuf->has_managed) {
        if (sbuf->desc) {
          const HeyFlatRecordDesc *desc = sbuf->desc;
          for (size_t i = 0; i < src->count; i++) {
            unsigned char *row = dbase + i * (size_t)sbuf->elem_bytes;
            for (uint32_t k = 0; k < sbuf->field_count; k++) {
              if (desc->slot_kinds[k] == HEY_FLAT_SLOT_VALUE) {
                HeyValue *dv = (HeyValue *)(void *)(row + desc->offsets[k] - HEY_JSON_SHAPED_VALUES_OFFSET);
                *dv = hey_value_for_storage(hey_region_promote_value_suspended(*dv));
              }
            }
          }
        } else {
          HeyValue *vals = (HeyValue *)(void *)dbase;
          size_t total = src->count * (size_t)sbuf->field_count;
          for (size_t i = 0; i < total; i++) {
            vals[i] = hey_value_for_storage(hey_region_promote_value_suspended(vals[i]));
          }
        }
      }
      dst->count = src->count;
      return hey_json_array_value_take(dst);
    }
    hey_json_array_resize_storage(dst, src->count, HEY_ARRAY_REPR_BOXED);
    for (size_t i = 0; i < src->count; i++) {
      hey_json_array_append_take(dst, hey_region_promote_value_suspended(src->storage.items[i]));
    }
    return hey_json_array_value_take(dst);
  }
  if ((value.kind == HEY_CALLABLE || value.kind == HEY_ACTOR_DEFINITION) && value.as.callable_value) {
    return hey_value_copy_isolated(value);
  }
  return hey_value_clone(value);
}

HEY_RT_INTERNAL char *hey_web_owned_string_key(HeyValue object, const char *key) {
  if (object.kind != HEY_JSON) return NULL;
  const HeyValue *value = hey_json_find_value(object.as.json_value, key);
  return (value && value->kind == HEY_STRING) ? hey_value_to_owned_cstr(*value) : NULL;
}

HEY_RT_INTERNAL long hey_web_int_key_or(HeyValue object, const char *key, long fallback) {
  if (object.kind != HEY_JSON) return fallback;
  HeyValue value = hey_json_get_key_borrowed(&object, key);
  long out = value.kind == HEY_INT ? value.as.int_value : fallback;
  hey_value_release(value);
  return out;
}

HEY_RT_INTERNAL const HeyValue *hey_web_borrow_key_ref(HeyValue object, const char *key) {
  return object.kind == HEY_JSON && object.as.json_value
    ? hey_json_find_value(object.as.json_value, key) : NULL;
}

HEY_RT_INTERNAL const char *hey_web_borrow_string_key(HeyValue object, const char *key,
                                             char scratch[13], int *valid) {
  const HeyValue *value = hey_web_borrow_key_ref(object, key);
  *valid = 1;
  if (!value || value->kind != HEY_STRING) return NULL;
  char *heap = NULL;
  const char *text = hey_string_value_cstr(value, scratch, 13, &heap);
  if (heap) { free(heap); abort(); }
  *valid = text != NULL;
  return text;
}

HEY_RT_INTERNAL const char *hey_web_report_string_key(HeyValue object, const char *key,
                                             char scratch[13], int *valid) {
  const HeyValue *value = hey_web_borrow_key_ref(object, key);
  if (value && value->kind == HEY_STRING &&
      !hey_cstr_range_valid(hey_string_value_data(value), hey_string_value_length(value))) {
    *valid = 0;
    return NULL;
  }
  return hey_web_borrow_string_key(object, key, scratch, valid);
}

HEY_RT_INTERNAL HeyValue hey_json_put_key_sds(HeyValue collection, const char *key, HeyValue value) {
  if (collection.kind == HEY_JSON && collection.as.json_value) {
    hey_alloc_count(HEY_SHARD_JSON_PUT_KEY_FAST);
    collection = hey_rc_cow_unshare_object(collection);
    hey_json_object_set_take_sds(collection.as.json_value, key, value);
    return collection;
  }
  return hey_json_put_key(collection, key ? key : "", value);
}

HEY_RT_INTERNAL HeyValue hey_json_put_key_owned_static(HeyValue collection, const char *key, HeyValue value) {
  if (collection.kind == HEY_JSON && collection.as.json_value) {
    hey_alloc_count(HEY_SHARD_JSON_PUT_KEY_FAST);
    collection = hey_rc_cow_unshare_object(collection);
    hey_json_object_set_take_static(collection.as.json_value, key ? key : "", value);
    return collection;
  }
  return hey_json_put_key(collection, key, value);
}

HEY_RT_INTERNAL HeyValue hey_json_put_owned(HeyValue collection, HeyValue key, HeyValue value) {
  if (collection.kind == HEY_ARRAY && collection.as.array_value && key.kind == HEY_INT &&
      key.as.int_value >= 0 && (size_t)key.as.int_value < collection.as.array_value->count) {
    void *owned_slots[] = {&collection, &key, &value};
    HeyFrameCleanup owned_frame;
    hey_frame_cleanup_push(&owned_frame, owned_slots, "VVV", 3);
    hey_alloc_count(HEY_SHARD_JSON_PUTS);
    collection = hey_rc_cow_unshare_array(collection);
    HeyValue field = value;
    value = hey_nil();
    hey_json_array_set_take(collection.as.array_value, (size_t)key.as.int_value, field);
    HeyValue result = collection;
    collection = hey_nil();
    hey_value_release(key);
    key = hey_nil();
    hey_frame_cleanup_pop(&owned_frame);
    return result;
  }
  return hey_json_put(collection, key, value);
}

static HeyValue hey_value_copy_isolated_heap(HeyValue value) {
  if (value.kind == HEY_STRING) {
    if (hey_value_str_is_owned_sds(&value)) {
      HeyStringBacking *backing = hey_sds_header(hey_string_value_data(&value));
      if (hey_string_backing_in_region(backing)) {
        HeyValue promoted = hey_string_from_range(hey_string_value_data(&value), hey_string_value_length(&value));
        if (hey_value_str_is_owned_sds(&promoted)) {
          hey_string_backing_mark_shared(hey_sds_header(hey_string_value_data(&promoted)));
        }
        return promoted;
      }
      hey_string_backing_mark_shared(backing);
    }
    return hey_value_clone(value);
  }
  if (value.kind == HEY_JSON && value.as.json_value) {
    HeyJsonObject *source = value.as.json_value;
    if (hey_json_object_is_flat(source)) {
      const HeyFlatRecordDesc *desc = hey_json_flat_desc(source);
      size_t bytes = (size_t)desc->total_bytes;
      HeyJsonObject *copy = (HeyJsonObject *)hey_small_take(bytes);
      hey_alloc_note_xmalloc(bytes);
      memcpy(copy, source, bytes);
      copy->refs = 1u;
      copy->capacity = source->count | HEY_JSON_FLAT_FLAG;
      if ((desc->flags & 1u) != 0u) {
        for (uint32_t i = 0; i < source->count; i++) {
          if (desc->slot_kinds[i] == HEY_FLAT_SLOT_VALUE) {
            HeyValue *sv = (HeyValue *)(void *)((unsigned char *)source + desc->offsets[i]);
            HeyValue *dv = (HeyValue *)(void *)((unsigned char *)copy + desc->offsets[i]);
            *dv = hey_value_for_storage(hey_value_copy_isolated(*sv));
          }
        }
      }
      return hey_json_value_take(copy);
    }
    HeyJsonObject *copy = hey_json_object_new();
    hey_json_object_reserve_exact(copy, source->count + 1);
    for (uint32_t i = 0; i < source->count; i++) {
      copy->entries[i].key = hey_json_key_copy_range(hey_json_key_at(source, i), hey_json_key_length_at(source, i));
      if (copy->entries[i].key) {
        hey_string_backing_mark_shared(hey_sds_header(copy->entries[i].key));
      }
      HeyValue tmp_v;
      copy->entries[i].value = hey_value_copy_isolated(*hey_json_value_at_into(source, i, &tmp_v));
    }
    copy->count = source->count;
    copy->shape_id = source->shape_id;
    return hey_json_value_take(copy);
  }
  if (value.kind == HEY_ARRAY && value.as.array_value) {
    HeyJsonArray *source = value.as.array_value;
    HeyJsonArray *copy = hey_json_array_new();
    if (!source->count) return hey_json_array_value_take(copy);
    HeyArrayRepr repr = hey_json_array_repr(source);
    if (repr == HEY_ARRAY_REPR_I64 || repr == HEY_ARRAY_REPR_F64 || repr == HEY_ARRAY_REPR_BOOL) {
      size_t elem_sz = hey_json_array_elem_size(repr);
      hey_json_array_resize_storage(copy, source->count, repr);
      memcpy(copy->storage.raw_data, source->storage.raw_data, source->count * elem_sz);
      copy->count = source->count;
      return hey_json_array_value_take(copy);
    }
    if (repr == HEY_ARRAY_REPR_RECORD && source->storage.rec_buf) {
      const HeyRecordArrayBuf *sbuf = source->storage.rec_buf;
      hey_record_array_alloc_buf(copy, source->count, sbuf->desc, sbuf->keys,
                                 sbuf->shape_id, sbuf->layout_id,
                                 sbuf->field_count, sbuf->elem_bytes, sbuf->has_managed);
      unsigned char *dbase = hey_record_array_data(copy->storage.rec_buf);
      memcpy(dbase, hey_record_array_data(sbuf), source->count * (size_t)sbuf->elem_bytes);
      if (sbuf->has_managed) {
        if (sbuf->desc) {
          const HeyFlatRecordDesc *desc = sbuf->desc;
          for (size_t i = 0; i < source->count; i++) {
            unsigned char *row = dbase + i * (size_t)sbuf->elem_bytes;
            for (uint32_t k = 0; k < sbuf->field_count; k++) {
              if (desc->slot_kinds[k] == HEY_FLAT_SLOT_VALUE) {
                HeyValue *dv = (HeyValue *)(void *)(row + desc->offsets[k] - HEY_JSON_SHAPED_VALUES_OFFSET);
                *dv = hey_value_for_storage(hey_value_copy_isolated(*dv));
              }
            }
          }
        } else {
          HeyValue *vals = (HeyValue *)(void *)dbase;
          size_t total = source->count * (size_t)sbuf->field_count;
          for (size_t i = 0; i < total; i++) {
            vals[i] = hey_value_for_storage(hey_value_copy_isolated(vals[i]));
          }
        }
      }
      copy->count = source->count;
      return hey_json_array_value_take(copy);
    }
    hey_json_array_resize_storage(copy, source->count, HEY_ARRAY_REPR_BOXED);
    for (size_t i = 0; i < source->count; i++)
      hey_json_array_append_take(copy, hey_value_copy_isolated(source->storage.items[i]));
    return hey_json_array_value_take(copy);
  }
  if ((value.kind == HEY_CALLABLE || value.kind == HEY_ACTOR_DEFINITION) && value.as.callable_value) {
    HeyCallable *source = value.as.callable_value;
    HeyValue environment = source->environment;
    if (environment.kind == HEY_NIL || (environment.kind == HEY_ARRAY && environment.as.array_value &&
                                        environment.as.array_value->count == 0))
      return hey_value_clone(value);
    HeyValue copy = hey_callable_make(value.kind, source->name, source->arity, hey_value_copy_isolated(environment),
                                      source->source, source->source_path, source->source_line);
    copy.as.callable_value->entry = source->entry;
    copy.as.callable_value->actor_step = source->actor_step;
    copy.as.callable_value->actor_state_count = source->actor_state_count;
    copy.as.callable_value->binding = source->binding;
    copy.as.callable_value->worker = source->worker;
    return copy;
  }
  if (value.kind == HEY_IO_HANDLE && value.as.io_handle_value) {
    atomic_store_explicit(&value.as.io_handle_value->shared_cross_thread, 1, memory_order_release);
  }
  return hey_value_clone(value);
}

HEY_RT_INTERNAL HeyValue hey_value_copy_isolated(HeyValue value) {
  HeyRegionSuspend susp = hey_region_suspend_begin();
  HeyValue isolated = hey_value_copy_isolated_heap(value);
  hey_region_suspend_end(susp);
  return isolated;
}

static const HeyRtContainerOps hey_rt_containers_ops_table = {
  hey_json_object_release,
  hey_json_array_release,
  hey_json_object_clone,
  hey_json_array_clone,
  hey_json_owned_text,
  hey_allocations_value,
  hey_rt_containers_promote_region_value,
  hey_value_prepare_global_share
};

static pthread_mutex_t hey_opt_profile_mutex = PTHREAD_MUTEX_INITIALIZER;
static HeyOptThreadSketch *hey_opt_live_head = NULL;
static HeyOptThreadSketch *hey_opt_merged_accum = NULL;
static HeyOptThreadSketch *hey_opt_fallback_sketch = NULL;
static size_t hey_opt_threads_merged = 0;
static uint64_t hey_opt_start_ns = 0;
static char *hey_opt_profile_out_path = NULL;
static atomic_int hey_opt_reported = ATOMIC_VAR_INIT(0);
static atomic_uint_fast64_t hey_opt_seed_seq = ATOMIC_VAR_INIT(1);

static uint64_t hey_opt_monotonic_ns(void) {
#if !defined(_WIN32)
  struct timespec ts;
  if (clock_gettime(CLOCK_MONOTONIC, &ts) == 0) {
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
  }
#endif
  return 0;
}

static void hey_box_pool_attach_opt_sketch(void *pool) {
  if (!hey_opt_profile_enabled || !pool || hey_box_pool_is_ended_opaque(pool)) return;
  HeyOptThreadSketch **sk_slot = hey_box_pool_opt_sketch_slot(pool);
  if (*sk_slot) return;
  HeyOptThreadSketch *sk = (HeyOptThreadSketch *)calloc(1, sizeof(*sk));
  if (!sk) return;
  uint64_t seq = atomic_fetch_add_explicit(&hey_opt_seed_seq, 1, memory_order_relaxed);
  uint64_t seed = 0x9e3779b97f4a7c15ULL ^ (seq * 0xbf58476d1ce4e5b9ULL) ^ (uintptr_t)pool;
  hey_opt_thread_sketch_init(sk, seed);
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
  pthread_mutex_lock(&hey_opt_profile_mutex);
  sk->next = hey_opt_live_head;
  if (hey_opt_live_head) hey_opt_live_head->prev = sk;
  hey_opt_live_head = sk;
  pthread_mutex_unlock(&hey_opt_profile_mutex);
  *hey_box_pool_countdown_slot(pool) = sk->initial_box_countdown;
  *sk_slot = sk;
}

static void hey_box_pool_detach_opt_sketch(void *pool) {
  if (!pool || hey_box_pool_is_ended_opaque(pool)) return;
  HeyOptThreadSketch **sk_slot = hey_box_pool_opt_sketch_slot(pool);
  if (!*sk_slot) return;
  pthread_mutex_lock(&hey_opt_profile_mutex);
  HeyOptThreadSketch *sk = *sk_slot;
  if (sk) {
    *sk_slot = NULL;
    *hey_box_pool_countdown_slot(pool) = INT64_MAX;
    sk->owner_pool = NULL;
    if (sk->prev) sk->prev->next = sk->next;
    else if (hey_opt_live_head == sk) hey_opt_live_head = sk->next;
    if (sk->next) sk->next->prev = sk->prev;
    if (hey_opt_merged_accum) {
      hey_opt_thread_sketch_merge(hey_opt_merged_accum, sk);
      hey_opt_threads_merged++;
    }
    free(sk);
  }
  pthread_mutex_unlock(&hey_opt_profile_mutex);
}

static void hey_opt_atexit_handler(void) {
  if (__builtin_expect(hey_opt_profile_enabled, 0)) {
    hey_opt_profile_report_once(0);
  }
}

static void hey_opt_profile_shutdown_hook(void) {
  if (__builtin_expect(hey_opt_profile_enabled, 0)) {
    hey_opt_profile_report_once(1);
  }
}

__attribute__((noinline)) HEY_RT_INTERNAL void hey_opt_note_box_sample_slow(
    HeyOptThreadSketch *sk, int64_t *countdown_ptr, uintptr_t caller_pc) {
  if (!countdown_ptr) return;
  if (!sk) {
    *countdown_ptr = INT64_MAX;
    return;
  }
  *countdown_ptr = next_poisson_countdown(&sk->rng_state, HEY_OPT_BOX_SAMPLE_RATE_EVENTS);
  uint64_t est = hey_opt_unbiased_estimate_u64(1u, HEY_OPT_BOX_SAMPLE_RATE_EVENTS);
  uintptr_t via_pc = 0;
  uintptr_t site_pc = hey_opt_resolve_caller_pc(sk, caller_pc, &via_pc);
  hey_opt_ss_observe(&sk->box_sites, site_pc, via_pc, est, 1u);
}

static const HeyRtOptProfileOps hey_rt_opt_profile_ops_table = {
  hey_box_pool_attach_opt_sketch,
  hey_box_pool_detach_opt_sketch,
  hey_opt_note_box_sample_slow
};

HEY_RT_INTERNAL void hey_opt_profile_init_from_env(void) {
  const char *opt_env = getenv("HEY_OPT_PROFILE");
  int want = (opt_env && opt_env[0] != '\0' && strcmp(opt_env, "0") != 0) ? 1 : 0;
  if (!want) return;
  static int atexit_registered = 0;
  hey_rt_opt_profile_ops = &hey_rt_opt_profile_ops_table;
  pthread_mutex_lock(&hey_opt_profile_mutex);
  if (!hey_opt_merged_accum) {
    hey_opt_merged_accum = (HeyOptThreadSketch *)calloc(1, sizeof(*hey_opt_merged_accum));
    if (hey_opt_merged_accum) hey_opt_thread_sketch_init(hey_opt_merged_accum, 0x517cc1b727220a95ULL);
  }
  if (hey_opt_start_ns == 0) hey_opt_start_ns = hey_opt_monotonic_ns();
  if (!hey_opt_profile_out_path) {
    const char *out_env = getenv("HEY_OPT_PROFILE_OUT");
    if (out_env && out_env[0] != '\0') hey_opt_profile_out_path = strdup(out_env);
  }
  atomic_store_explicit(&hey_opt_reported, 0, memory_order_relaxed);
  hey_opt_profile_enabled = 1;
  pthread_mutex_unlock(&hey_opt_profile_mutex);
  hey_rt_register_shutdown_hook(hey_opt_profile_shutdown_hook, 62);
  void *main_pool = hey_box_pool_current_opaque(1);
  if (main_pool) hey_box_pool_attach_opt_sketch(main_pool);
  if (!atexit_registered) {
    atexit_registered = 1;
    atexit(hey_opt_atexit_handler);
  }
}

__attribute__((noinline)) HEY_RT_INTERNAL void hey_opt_note_cow_copy(
    size_t copied_bytes, uintptr_t caller_pc) {
  if (!hey_opt_profile_enabled || copied_bytes == 0) return;
  void *pool = hey_box_pool_current_opaque(1);
  if (pool && !hey_box_pool_is_ended_opaque(pool)) {
    HeyOptThreadSketch **sk_slot = hey_box_pool_opt_sketch_slot(pool);
    if (!*sk_slot) hey_box_pool_attach_opt_sketch(pool);
    HeyOptThreadSketch *sk = *sk_slot;
    if (sk) {
      sk->cow_bytes_countdown -= (int64_t)copied_bytes;
      if (__builtin_expect(sk->cow_bytes_countdown <= 0, 0)) {
        sk->cow_bytes_countdown = next_poisson_countdown(&sk->rng_state, HEY_OPT_COW_SAMPLE_RATE_BYTES);
        uint64_t est = hey_opt_unbiased_estimate_u64((uint64_t)copied_bytes, HEY_OPT_COW_SAMPLE_RATE_BYTES);
        uintptr_t via_pc = 0;
        uintptr_t site_pc = hey_opt_resolve_caller_pc(sk, caller_pc, &via_pc);
        hey_opt_ss_observe(&sk->cow_sites, site_pc, via_pc, est, 1u);
        (void)hey_ddsketch_observe(&sk->cow_copy_bytes_dist, (double)copied_bytes);
      }
      return;
    }
  }
  pthread_mutex_lock(&hey_opt_profile_mutex);
  if (!hey_opt_fallback_sketch) {
    hey_opt_fallback_sketch = (HeyOptThreadSketch *)calloc(1, sizeof(*hey_opt_fallback_sketch));
    if (hey_opt_fallback_sketch) hey_opt_thread_sketch_init(hey_opt_fallback_sketch, 0x9e3779b97f4a7c15ULL);
  }
  if (hey_opt_fallback_sketch) {
    HeyOptThreadSketch *sk = hey_opt_fallback_sketch;
    sk->cow_bytes_countdown -= (int64_t)copied_bytes;
    if (sk->cow_bytes_countdown <= 0) {
      sk->cow_bytes_countdown = next_poisson_countdown(&sk->rng_state, HEY_OPT_COW_SAMPLE_RATE_BYTES);
      uint64_t est = hey_opt_unbiased_estimate_u64((uint64_t)copied_bytes, HEY_OPT_COW_SAMPLE_RATE_BYTES);
      uintptr_t via_pc = 0;
      uintptr_t site_pc = hey_opt_resolve_caller_pc(sk, caller_pc, &via_pc);
      hey_opt_ss_observe(&sk->cow_sites, site_pc, via_pc, est, 1u);
      (void)hey_ddsketch_observe(&sk->cow_copy_bytes_dist, (double)copied_bytes);
    }
  }
  pthread_mutex_unlock(&hey_opt_profile_mutex);
}

__attribute__((noinline)) HEY_RT_INTERNAL void hey_opt_note_ic_miss(
    uintptr_t ic_addr, uintptr_t caller_pc, uint32_t shape_id,
    const char *field_key, size_t field_key_len) {
  if (!hey_opt_profile_enabled || ic_addr == 0) return;
  void *pool = hey_box_pool_current_opaque(1);
  if (pool && !hey_box_pool_is_ended_opaque(pool)) {
    HeyOptThreadSketch **sk_slot = hey_box_pool_opt_sketch_slot(pool);
    if (!*sk_slot) hey_box_pool_attach_opt_sketch(pool);
    if (*sk_slot) {
      hey_opt_ic_observe(&(*sk_slot)->ic_miss_sites, ic_addr, caller_pc,
                         shape_id, field_key, field_key_len);
      return;
    }
  }
  pthread_mutex_lock(&hey_opt_profile_mutex);
  if (!hey_opt_fallback_sketch) {
    hey_opt_fallback_sketch = (HeyOptThreadSketch *)calloc(1, sizeof(*hey_opt_fallback_sketch));
    if (hey_opt_fallback_sketch) hey_opt_thread_sketch_init(hey_opt_fallback_sketch, 0x9e3779b97f4a7c15ULL);
  }
  if (hey_opt_fallback_sketch) {
    hey_opt_ic_observe(&hey_opt_fallback_sketch->ic_miss_sites, ic_addr, caller_pc,
                       shape_id, field_key, field_key_len);
  }
  pthread_mutex_unlock(&hey_opt_profile_mutex);
}

HEY_RT_INTERNAL void hey_opt_profile_report_once(int free_live) {
  if (!hey_opt_profile_enabled) return;
  int expected = 0;
  if (!atomic_compare_exchange_strong(&hey_opt_reported, &expected, 1)) {
    if (free_live) {
      pthread_mutex_lock(&hey_opt_profile_mutex);
      hey_opt_profile_enabled = 0;
      while (hey_opt_live_head) {
        HeyOptThreadSketch *sk = hey_opt_live_head;
        hey_opt_live_head = sk->next;
        if (sk->owner_pool) {
          *hey_box_pool_opt_sketch_slot(sk->owner_pool) = NULL;
          *hey_box_pool_countdown_slot(sk->owner_pool) = INT64_MAX;
        }
        free(sk);
      }
      free(hey_opt_fallback_sketch);
      hey_opt_fallback_sketch = NULL;
      free(hey_opt_merged_accum);
      hey_opt_merged_accum = NULL;
      free(hey_opt_profile_out_path);
      hey_opt_profile_out_path = NULL;
      hey_opt_threads_merged = 0;
      pthread_mutex_unlock(&hey_opt_profile_mutex);
    }
    return;
  }
  hey_stdout_flush_before_diagnostic();
  uint64_t end_ns = hey_opt_monotonic_ns();
  pthread_mutex_lock(&hey_opt_profile_mutex);
  hey_opt_profile_enabled = 0;
  HeyOptThreadSketch *report_sk = hey_opt_merged_accum;
  size_t thread_total = hey_opt_threads_merged;
  if (report_sk) {
    HeyOptThreadSketch *cur = hey_opt_live_head;
    while (cur) {
      HeyOptThreadSketch *next = cur->next;
      hey_opt_thread_sketch_merge(report_sk, cur);
      thread_total++;
      if (free_live) {
        if (cur->owner_pool) {
          *hey_box_pool_opt_sketch_slot(cur->owner_pool) = NULL;
          *hey_box_pool_countdown_slot(cur->owner_pool) = INT64_MAX;
        }
        free(cur);
      }
      cur = next;
    }
    if (free_live) hey_opt_live_head = NULL;
    if (hey_opt_fallback_sketch) {
      hey_opt_thread_sketch_merge(report_sk, hey_opt_fallback_sketch);
      thread_total++;
      if (free_live) {
        free(hey_opt_fallback_sketch);
        hey_opt_fallback_sketch = NULL;
      }
    }
  }
  uint64_t elapsed_ns = (end_ns >= hey_opt_start_ns) ? (end_ns - hey_opt_start_ns) : 0;
  const char *out_path = hey_opt_profile_out_path;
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
    hey_opt_write_report(out_fp, report_sk, thread_total ? thread_total : 1u, elapsed_ns, 10u);
  }
  if (close_fp) fclose(out_fp);
  if (free_live) {
    free(hey_opt_merged_accum);
    hey_opt_merged_accum = NULL;
    free(hey_opt_profile_out_path);
    hey_opt_profile_out_path = NULL;
    hey_opt_threads_merged = 0;
  }
  pthread_mutex_unlock(&hey_opt_profile_mutex);
}

static inline int hey_hrb1_read_u32(const uint8_t *buf, size_t len, size_t *pos, uint32_t *out) {
  if (len - *pos < 4u) return 0;
  size_t i = *pos;
  *pos = i + 4u;
  *out = (uint32_t)buf[i] | ((uint32_t)buf[i + 1u] << 8) | ((uint32_t)buf[i + 2u] << 16) | ((uint32_t)buf[i + 3u] << 24);
  return 1;
}

static inline int hey_hrb1_read_u64(const uint8_t *buf, size_t len, size_t *pos, uint64_t *out) {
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
HEY_RT_INTERNAL HeyValue hey_row_batch_materialize_hrb1(const uint8_t *buf, size_t len, char *error, size_t error_len) {
  static const char *const batch_keys[2] = {"columns", "rows"};
  if (error && error_len) error[0] = '\0';
  if (!buf || len < 12u ||
      buf[0] != (uint8_t)HEY_NATIVE_ROW_BATCH_MAGIC_0 ||
      buf[1] != (uint8_t)HEY_NATIVE_ROW_BATCH_MAGIC_1 ||
      buf[2] != (uint8_t)HEY_NATIVE_ROW_BATCH_MAGIC_2 ||
      buf[3] != (uint8_t)HEY_NATIVE_ROW_BATCH_MAGIC_3) {
    if (error && error_len) snprintf(error, error_len, "row batch buffer missing HRB1 header");
    return hey_nil();
  }
  size_t pos = 4u;
  uint32_t col_count = 0u, row_count = 0u;
  (void)hey_hrb1_read_u32(buf, len, &pos, &col_count);
  (void)hey_hrb1_read_u32(buf, len, &pos, &row_count);
  if ((size_t)col_count > HEY_JSON_OBJECT_MAX_CAPACITY) {
    if (error && error_len) snprintf(error, error_len, "row batch column count exceeds record capacity");
    return hey_nil();
  }
  /* Sanity bound: every row needs at least col_count 1-byte cell tags; reject truncated headers before allocating. */
  if (col_count > 0u && (size_t)row_count > (len - pos) / (size_t)col_count) {
    if (error && error_len) snprintf(error, error_len, "row batch truncated before cell payload");
    return hey_nil();
  }
  if (col_count == 0u && row_count > 10000000u) {
    if (error && error_len) snprintf(error, error_len, "row batch empty-column row count exceeds bound");
    return hey_nil();
  }

  char *stack_col_keys[32];
  char *stack_unique_keys[32];
  uint32_t stack_col_slot[32];
  char **col_keys = col_count <= 32u ? stack_col_keys : (char **)hey_xmalloc((size_t)col_count * sizeof(char *));
  char **unique_keys = col_count <= 32u ? stack_unique_keys : (char **)hey_xmalloc((size_t)col_count * sizeof(char *));
  uint32_t *col_slot = col_count <= 32u ? stack_col_slot : (uint32_t *)hey_xmalloc((size_t)col_count * sizeof(uint32_t));
  uint32_t parsed_cols = 0u;
  uint32_t unique_cols = 0u;
  int has_dups = 0;

  for (uint32_t c = 0u; c < col_count; c++) {
    uint32_t nlen = 0u;
    if (!hey_hrb1_read_u32(buf, len, &pos, &nlen) || len - pos < (size_t)nlen) {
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
      if (hey_sds_length(unique_keys[u]) == (size_t)nlen &&
          (nlen == 0u || memcmp(unique_keys[u], name, (size_t)nlen) == 0)) {
        found = u;
        break;
      }
    }
    if (found < unique_cols) {
      has_dups = 1;
      hey_sds_retain(unique_keys[found]);
      col_keys[c] = unique_keys[found];
      col_slot[c] = found;
    } else {
      char *sds = hey_sds_new(name, (size_t)nlen);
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

  HeyJsonArray *cols_arr = hey_json_array_new();
  if (col_count > 0u) {
    hey_json_array_resize_storage(cols_arr, (size_t)col_count, HEY_ARRAY_REPR_BOXED);
    for (uint32_t c = 0u; c < col_count; c++) {
      cols_arr->storage.items[c] = hey_sds_value(col_keys[c]);
    }
    cols_arr->count = (size_t)col_count;
  }

  HeyJsonArray *rows_arr = hey_json_array_new();
  if (row_count > 0u) {
    hey_json_array_resize_storage(rows_arr, (size_t)row_count, HEY_ARRAY_REPR_BOXED);
  }
  const HeyJsonHashIndex *template_index = NULL;

  for (uint32_t r = 0u; r < row_count; r++) {
    HeyJsonObject *row = hey_json_object_new();
    if (unique_cols > 0u) {
      hey_json_object_reserve_exact(row, (size_t)unique_cols);
      row->keys_borrowed = 0;
      row->shape_id = 0;
      if (has_dups) {
        for (uint32_t u = 0u; u < unique_cols; u++) {
          hey_sds_retain(unique_keys[u]);
          row->entries[u].key = unique_keys[u];
          row->entries[u].value = hey_nil();
        }
        row->count = unique_cols;
      }
    }
    for (uint32_t c = 0u; c < col_count; c++) {
      if (len - pos < 1u) {
        if (!has_dups) row->count = c;
        hey_json_object_release(row);
        if (error && error_len) snprintf(error, error_len, "row batch truncated at row %u col %u", r, c);
        goto fail_rows;
      }
      uint8_t tag = buf[pos++];
      HeyValue cell = hey_nil();
      switch (tag) {
        case HEY_NATIVE_ROW_CELL_NULL:
          break;
        case HEY_NATIVE_ROW_CELL_BOOL:
          if (len - pos < 1u) goto cell_trunc;
          cell = hey_bool(buf[pos++] != 0u);
          break;
        case HEY_NATIVE_ROW_CELL_I64: {
          uint64_t raw = 0u;
          if (!hey_hrb1_read_u64(buf, len, &pos, &raw)) goto cell_trunc;
          int64_t iv = (int64_t)raw;
          if (iv < (int64_t)LONG_MIN || iv > (int64_t)LONG_MAX) {
            if (!has_dups) row->count = c;
            hey_json_object_release(row);
            if (error && error_len) snprintf(error, error_len, "row batch i64 out of range at row %u col %u", r, c);
            goto fail_rows;
          }
          cell = hey_int((long)iv);
          break;
        }
        case HEY_NATIVE_ROW_CELL_F64: {
          uint64_t raw = 0u;
          if (!hey_hrb1_read_u64(buf, len, &pos, &raw)) goto cell_trunc;
          double fv = 0.0;
          memcpy(&fv, &raw, sizeof(fv));
          cell = hey_float(fv);
          break;
        }
        case HEY_NATIVE_ROW_CELL_TEXT: {
          uint32_t slen = 0u;
          if (!hey_hrb1_read_u32(buf, len, &pos, &slen) || len - pos < (size_t)slen) goto cell_trunc;
          cell = hey_string_from_range((const char *)(buf + pos), (size_t)slen);
          pos += (size_t)slen;
          break;
        }
        case HEY_NATIVE_ROW_CELL_BYTES: {
          uint32_t blen = 0u;
          if (!hey_hrb1_read_u32(buf, len, &pos, &blen) || len - pos < (size_t)blen) goto cell_trunc;
          cell = hey_bytes_from_parts(buf + pos, (size_t)blen);
          pos += (size_t)blen;
          break;
        }
        default:
          if (!has_dups) row->count = c;
          hey_json_object_release(row);
          if (error && error_len) snprintf(error, error_len, "row batch unknown cell tag %u at row %u col %u", (unsigned)tag, r, c);
          goto fail_rows;
      }
      if (!has_dups) {
        hey_sds_retain(unique_keys[c]);
        row->entries[c].key = unique_keys[c];
        row->entries[c].value = cell;
      } else {
        uint32_t slot = col_slot[c];
        HeyValue prev = row->entries[slot].value;
        row->entries[slot].value = cell;
        hey_value_release(prev);
      }
      continue;
    cell_trunc:
      if (!has_dups) row->count = c;
      hey_json_object_release(row);
      if (error && error_len) snprintf(error, error_len, "row batch truncated cell payload at row %u col %u", r, c);
      goto fail_rows;
    }
    if (!has_dups) row->count = unique_cols;
    if (unique_cols >= HEY_JSON_INDEX_THRESHOLD) {
      if (!template_index) {
        hey_json_index_build(row);
        template_index = row->index;
      } else {
        hey_json_index_copy_into(row, template_index);
      }
    }
    rows_arr->storage.items[r] = hey_json_value_take(row);
    rows_arr->count = (size_t)(r + 1u);
  }

  for (uint32_t c = 0u; c < parsed_cols; c++) hey_sds_release(col_keys[c]);
  if (col_keys != stack_col_keys) { free(col_keys); free(unique_keys); free(col_slot); }

  HeyJsonObject *out = hey_json_shaped_new_uninit(batch_keys, 2u);
  HeyValue *outf = hey_json_shaped_values(out);
  outf[0] = hey_json_array_value_take(cols_arr);
  outf[1] = hey_json_array_value_take(rows_arr);
  return hey_json_value_take(out);

fail_rows:
  hey_json_array_release(rows_arr);
  hey_json_array_release(cols_arr);
fail_cols:
  for (uint32_t c = 0u; c < parsed_cols; c++) hey_sds_release(col_keys[c]);
  if (col_keys != stack_col_keys) { free(col_keys); free(unique_keys); free(col_slot); }
  return hey_nil();
}

static pthread_once_t hey_rt_containers_ops_once = PTHREAD_ONCE_INIT;
static void hey_rt_containers_ops_init(void) {
  hey_rt_container_ops = &hey_rt_containers_ops_table;
  hey_rt_register_shutdown_hook(hey_mir_drain_const_aggregates, 60);
  hey_rt_register_shutdown_hook(hey_shape_registry_shutdown, 70);
  hey_opt_profile_init_from_env();
}
void hey_fail_diagnostic(HeyValue diagnostic) {
  HeyValue level = hey_json_get_key_borrowed(&diagnostic, "level");
  HeyValue message = hey_json_get_key_borrowed(&diagnostic, "message");
  HeyValue span = hey_json_get_key_borrowed(&diagnostic, "span");
  HeyValue file = span.kind == HEY_JSON ? hey_json_get_key_borrowed(&span, "file") : hey_nil();
  long line = span.kind == HEY_JSON ? hey_object_field_int(span, "start_line", 0) : 0;
  long column = span.kind == HEY_JSON ? hey_object_field_int(span, "start_column", 0) : 0;
  HeyBuffer assembled; hey_buffer_init(&assembled);
  const char *lvl = level.kind == HEY_STRING && hey_string_value_data(&level) ? hey_string_value_data(&level) : "error";
  hey_buffer_append_slice(&assembled, lvl, level.kind == HEY_STRING && hey_string_value_data(&level) ? hey_string_value_length(&level) : sizeof("error") - 1);
  hey_buffer_append(&assembled, ": ");
  HeyValue effective_message = message.kind == HEY_STRING && hey_string_value_data(&message) ? hey_value_clone(message) : hey_string("runtime error");
  HeyBuffer located = hey_fail_at_message(effective_message,
    file.kind == HEY_STRING && hey_string_value_data(&file) ? hey_string_value_data(&file) : NULL,
    file.kind == HEY_STRING && hey_string_value_data(&file) ? hey_string_value_length(&file) : 0, line, column, NULL, 0);
  hey_buffer_append_slice(&assembled, located.data, located.length); free(located.data); hey_value_release(effective_message);
  hey_value_release(file); hey_value_release(level); hey_value_release(message); hey_value_release(span); hey_value_release(diagnostic);
  hey_runtime_error_take_range(HEY_FAILURE_USER, assembled.data, assembled.length);
}

#if defined(__GNUC__) || defined(__clang__)
__attribute__((constructor))
#endif
static void hey_rt_containers_ensure_ops(void) {
  if (__builtin_expect(hey_rt_container_ops != NULL, 1)) return;
  pthread_once(&hey_rt_containers_ops_once, hey_rt_containers_ops_init);
}
