// SPDX-License-Identifier: Apache-2.0
#ifndef HEY_RUNTIME_INTERNAL_H
#define HEY_RUNTIME_INTERNAL_H

/* Private runtime storage declarations shared across runtime translation units. */

#include <stdatomic.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>

#include "hey_runtime.h"

/* TEST HOOKS. A falsification hook, assertion mode or test-only counter is read from the environment only in
 * the gates' build (build/: HEY_RUNTIME_TEST_HOOKS). In the release
 * build HEY_TEST_HOOK(name) is NULL, so the variable's name is never compiled in and every read sees "unset". */
#if defined(HEY_RUNTIME_TEST_HOOKS)
#define HEY_TEST_HOOK(name) (name)
#else
#define HEY_TEST_HOOK(name) ((const char *)NULL)
#endif
#define hey_test_hook_getenv(name) hey_test_hook_getenv_named(HEY_TEST_HOOK(name))
static inline const char *hey_test_hook_getenv_named(const char *name) {
  return name ? getenv(name) : NULL;
}

/* Private storage ABI: consumes VALUE and returns one sole-owned box cell.
 * Payload bytes/tags are preserved; allocation, pooling, headers and statistics
 * have the same owner as all runtime boxes. OOM is canonically fatal (abort),
 * so no borrowed/error-return convention or extra payload release is implied. */
HeyValue *hey_runtime_box_value(HeyValue value);

typedef struct HeyJsonPair {
  char *key;
  HeyValue value;
} HeyJsonPair;

/* Perf-B: insertion-order-preserving hash index over `entries`. NULL while a map
 * stays small (linear scan); allocated lazily once `count` crosses the switch
 * threshold. Slots hold entry-index+1 (0 = empty) under a tag of the key's hash,
 * so lookup is O(1) amortized
 * while `entries` keeps its exact insertion order. Defined in hey_rt_containers.c. */
typedef struct HeyJsonHashIndex HeyJsonHashIndex;

/* Option A (task record-representation-compact-and-shaped): 40 bytes, down from 64. Counts are 32-bit --
 * reserve refuses a record past HEY_JSON_OBJECT_MAX_CAPACITY -- and a shape's NAME is no longer stored per
 * record: hey_shape_registry_name(shape_id) answers it from the permanent intern table.
 * L-ACT-36 (v0.99.617a): sticky HEY_RC_SHARED_ATOMIC_BIT32 (bit 29, strictly below HEY_IMMORTAL_REFS32 = 1u << 30)
 * marks a container frozen for zero-copy cross-actor sharing. Once set, all read-side caches (shape_id, hash index)
 * are pre-sealed, retain/release use atomic fetch_add/fetch_sub, and hey_rc_count_is_unique() returns 0 forever
 * (forcing COW on mutation, zero ABA races). `refs` leads the struct so the hot count shares a cacheline with
 * the fields every access touches. */
struct HeyJsonObject {
  uint32_t refs;
  uint32_t count;
  uint32_t capacity;
  /* 0 means "not computed yet"; ids start at 1. */
  uint32_t shape_id;
  /* A SHAPED record (HEY_JSON_SHAPED_FLAG) stores its compiled key array here instead -- a
   * `const char *const *` -- and its values follow at offsetof(index); the fields after entries do not
    * exist for it. Only the storage internals in hey_rt_containers.c look at this field. */
  HeyJsonPair *entries;
  /* Perf-B: O(1) key->entry-index side table; NULL for small maps. */
  HeyJsonHashIndex *index;
  unsigned char keys_borrowed;
  /* The header block was carved from a region (runtime REGIONS section); a shaped record keeps this fact in
   * HEY_JSON_SHAPED_REGION_FLAG instead, because its values overlap this byte. */
  unsigned char in_region;
};

#if defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L
_Static_assert(sizeof(struct HeyJsonObject) == 40, "HeyJsonObject must stay 40 bytes");
_Static_assert(offsetof(struct HeyJsonObject, capacity) == 8, "HeyJsonObject.capacity offset");
_Static_assert(offsetof(struct HeyJsonObject, shape_id) == 12, "HeyJsonObject.shape_id offset");
_Static_assert(offsetof(struct HeyJsonObject, entries) == 16, "HeyJsonObject.entries offset");
_Static_assert(offsetof(struct HeyJsonObject, index) == 24, "HeyJsonObject.index offset");
#endif

/* Sticky shared-atomic RC flag bit inside HeyJsonObject::refs (strictly below HEY_IMMORTAL_REFS32 = 1u << 30). */
#define HEY_RC_SHARED_ATOMIC_BIT32 ((uint32_t)1u << 29)

#define HEY_JSON_OBJ_REGION_HEADER  ((unsigned char)0x01u)
#define HEY_JSON_OBJ_REGION_ENTRIES ((unsigned char)0x02u)
#define HEY_JSON_OBJ_REGION_INDEX   ((unsigned char)0x04u)

/* OPTION C2: a shaped record (see hey_llvm_json_record_seed_value) marks itself with this capacity bit. */
#define HEY_JSON_SHAPED_FLAG ((uint32_t)1u << 30)
/* A shaped or flat record whose block was carved from a region (runtime REGIONS section). */
#define HEY_JSON_SHAPED_REGION_FLAG ((uint32_t)1u << 29)
/* L-PRF-15 Option A: an escaping unboxed flat fixed-slot record (entries points to HeyFlatRecordDesc *). */
#define HEY_JSON_FLAT_FLAG ((uint32_t)1u << 28)
/* The largest capacity a generic record may reserve: the bits below every flag. */
#define HEY_JSON_OBJECT_MAX_CAPACITY ((size_t)(HEY_JSON_FLAT_FLAG - 1u))

#endif
