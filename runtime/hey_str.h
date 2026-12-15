// SPDX-License-Identifier: Apache-2.0
#ifndef HEY_STR_H
#define HEY_STR_H

/* HeyStr: the 16-byte String value (runbook Phase S, step S1; docs/agents/hey-str.md).
 *
 *   short (length <= 12):  [ u32 length | 12 bytes inline, zero after the last byte ]
 *   long  (length  > 12):  [ u32 length | 4-byte prefix | 8-byte word = address | class << 54 ]
 *
 * A long String's bytes live in an SDS block (runtime/hey_runtime.h: 32-byte header before the bytes, NUL after)
 * for the OWNED and STATIC classes, or inside another String's bytes for BORROWED. The class sits in bits 54-55 of
 * the word. Not the low bits: a BORROWED view points into the middle of its parent, so its address has no free low
 * bits. Not the top byte: Android 11+ tags every heap pointer there (Arm top-byte-ignore, MTE, HWASan), and the
 * address must reach the hardware unchanged. Bits 54-55 are above every 52-bit user address and below the top
 * byte. Assumed: data pointers are unsigned (arm64e signs code pointers, not malloc data) and Hey never enables
 * x86-64 Linear Address Masking LAM48 (which masks bits 48-62; LAM57 masks 57-62 and is fine). Construction refuses
 * an address that uses bits 54-55. Rejected: two bits of the length (a 1 GiB cap, against the 4 GiB ruling).
 *
 * Invariant: length <= 12 if and only if the value is short. Every constructor keeps it, so equality can decide a
 * short String from the value alone. Strings are immutable through this API. */

#include <stdatomic.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Boxed conversion declarations need only the value's identity. The String
 * carrier itself is independent of the runtime box which stores it. */
typedef struct HeyValue HeyValue;

#define HEY_STR_INLINE_MAX 12u
#define HEY_STR_MAX_LENGTH ((size_t)UINT32_MAX)

typedef struct HeyStr {
  _Alignas(8) uint32_t length;
  /* short: the bytes, zero-filled after length. long: bytes[0..4) prefix, bytes[4..12) the tagged word. */
  unsigned char bytes[12];
} HeyStr;

_Static_assert(sizeof(HeyStr) == 16, "HeyStr is exactly 16 bytes (two registers)");
_Static_assert(_Alignof(HeyStr) == 8, "HeyStr is 8-byte aligned");
_Static_assert(offsetof(HeyStr, bytes) == 4, "the prefix follows the 32-bit length");

typedef enum {
  HEY_STR_OWNED = 0,    /* data pointer of a refcounted SDS block */
  HEY_STR_STATIC = 1,   /* data pointer of an immortal SDS literal */
  HEY_STR_BORROWED = 2, /* pointer into another String's bytes: never stored, never outlives its parent */
  HEY_STR_CONCAT = 3,   /* reserved for step S8; no constructor makes one */
  HEY_STR_SHORT = 4     /* not a tag: the bytes are inline in the value */
} HeyStrClass;

/* Mirror of the runtime's SDS header (struct HeyStringBacking in hey_rt_internal.h), for the inline refcount paths. */
typedef struct {
  atomic_size_t refs;
  char *base;
  size_t length;
  size_t cap_origin;
} HeyStrSdsHeader;
_Static_assert(sizeof(HeyStrSdsHeader) == 32, "SDS header is 32 bytes before the data pointer");

/* An SDS literal's count starts at 2^62 (HEY_SDS); anything at or above 2^61 is immortal. */
#define HEY_STR_IMMORTAL_REFS ((size_t)1 << 61)
/* Sticky shared-atomic RC flag bit inside HeyStrSdsHeader::refs (matches HEY_RC_SHARED_ATOMIC_BIT_SZ). */
#define HEY_STR_SHARED_ATOMIC_BIT ((size_t)1u << 29)
#define HEY_STR_CLASS_SHIFT 54
#define HEY_STR_CLASS_BITS (((uint64_t)3) << HEY_STR_CLASS_SHIFT)

#if defined(__GNUC__) || defined(__clang__)
#define HEY_STR_ALWAYS_INLINE __attribute__((always_inline))
#else
#define HEY_STR_ALWAYS_INLINE
#endif

static inline HEY_STR_ALWAYS_INLINE uint64_t hey_str_word_pack(uintptr_t address, HeyStrClass klass) {
  return (uint64_t)address | ((uint64_t)klass << HEY_STR_CLASS_SHIFT);
}

static inline HEY_STR_ALWAYS_INLINE uint64_t hey_str_word_address(uint64_t word) { return word & ~HEY_STR_CLASS_BITS; }

static inline HEY_STR_ALWAYS_INLINE HeyStrClass hey_str_word_class(uint64_t word) { return (HeyStrClass)((word >> HEY_STR_CLASS_SHIFT) & 3u); }

/* ---- the tagged word ---- */

static inline HEY_STR_ALWAYS_INLINE uint64_t hey_str_word(const HeyStr *s) {
  uint64_t word;
  memcpy(&word, s->bytes + 4, sizeof word);
  return word;
}

static inline HEY_STR_ALWAYS_INLINE int hey_str_is_short(const HeyStr *s) { return s->length <= HEY_STR_INLINE_MAX; }

/* The HeyStr arm of the one length accessor (hey_string_length in hey_runtime.h); WP12 routes it there. */
static inline HEY_STR_ALWAYS_INLINE size_t hey_str_length(const HeyStr *s) { return s->length; }

static inline HEY_STR_ALWAYS_INLINE HeyStrClass hey_str_class(const HeyStr *s) {
  if (hey_str_is_short(s)) return HEY_STR_SHORT;
  return hey_str_word_class(hey_str_word(s));
}

/* The bytes: inside the value for a short String (valid while *s is), else the block or the parent's bytes. */
static inline HEY_STR_ALWAYS_INLINE const char *hey_str_data(const HeyStr *s) {
  if (hey_str_is_short(s)) return (const char *)s->bytes;
  return (const char *)(uintptr_t)hey_str_word_address(hey_str_word(s));
}

/* The first four bytes (zero-filled past the end) as a big-endian number: comparing two prefixes as integers
 * orders them like memcmp. */
static inline HEY_STR_ALWAYS_INLINE uint32_t hey_str_prefix(const HeyStr *s) {
  return ((uint32_t)s->bytes[0] << 24) | ((uint32_t)s->bytes[1] << 16) | ((uint32_t)s->bytes[2] << 8) | (uint32_t)s->bytes[3];
}

static inline HEY_STR_ALWAYS_INLINE HeyStr hey_str_empty(void) {
  HeyStr s;
  memset(&s, 0, sizeof s);
  return s;
}

/* ---- ownership ---- */

static inline HEY_STR_ALWAYS_INLINE HeyStrSdsHeader *hey_str_sds_header_of(const char *data) { return (HeyStrSdsHeader *)(uintptr_t)data - 1; }

/* Mark an owned SDS backing shared-atomic strictly BEFORE cross-thread publication
 * (globals, actor sends, Web.serve routes/closures, worker handoffs). Once set,
 * HEY_STR_SHARED_ATOMIC_BIT is permanent so all threads take the atomic RMW path. */
static inline void hey_str_sds_mark_shared(const char *data) {
  if (!data) return;
  HeyStrSdsHeader *hdr = hey_str_sds_header_of(data);
  size_t refs = atomic_load_explicit(&hdr->refs, memory_order_acquire);
  if (refs >= HEY_STR_IMMORTAL_REFS || (refs & HEY_STR_SHARED_ATOMIC_BIT) != 0u) return;
  atomic_fetch_or_explicit(&hdr->refs, HEY_STR_SHARED_ATOMIC_BIT, memory_order_acq_rel);
}

/* A new reference. Short, STATIC and BORROWED cost nothing (BORROWED is never retained: it owns nothing).
 * Thread-local OWNED blocks use non-atomic load/store; cross-thread shared blocks carry HEY_STR_SHARED_ATOMIC_BIT. */
static inline HEY_STR_ALWAYS_INLINE void hey_str_retain(const HeyStr *s) {
  if (hey_str_is_short(s)) return;
  uint64_t word = hey_str_word(s);
  if (hey_str_word_class(word) != HEY_STR_OWNED) return;
  HeyStrSdsHeader *hdr = hey_str_sds_header_of((const char *)(uintptr_t)hey_str_word_address(word));
  size_t refs = atomic_load_explicit(&hdr->refs, memory_order_relaxed);
  if (__builtin_expect(refs >= HEY_STR_IMMORTAL_REFS, 0)) return;
  if (__builtin_expect((refs & HEY_STR_SHARED_ATOMIC_BIT) == 0u, 1)) {
    atomic_store_explicit(&hdr->refs, refs + 1u, memory_order_relaxed);
    return;
  }
  atomic_fetch_add_explicit(&hdr->refs, 1u, memory_order_relaxed);
}

void hey_str_release_last(const char *data);
/* HEY_ALLOC_STATS accounting of one compiled-code String release: owned is 1 when it drops an owner of a heap backing. */
void hey_alloc_note_string_release(int owned);

/* Drop a reference. The last OWNED reference frees the block through the runtime (hey_sds_release). */
static inline HEY_STR_ALWAYS_INLINE void hey_str_release(const HeyStr *s) {
  if (hey_str_is_short(s)) return;
  uint64_t word = hey_str_word(s);
  if (hey_str_word_class(word) != HEY_STR_OWNED) return;
  const char *data = (const char *)(uintptr_t)hey_str_word_address(word);
  HeyStrSdsHeader *hdr = hey_str_sds_header_of(data);
  size_t refs = atomic_load_explicit(&hdr->refs, memory_order_relaxed);
  if (__builtin_expect(refs >= HEY_STR_IMMORTAL_REFS, 0)) return;
  if (__builtin_expect((refs & HEY_STR_SHARED_ATOMIC_BIT) == 0u, 1)) {
    if (refs > 1u) {
      atomic_store_explicit(&hdr->refs, refs - 1u, memory_order_relaxed);
      return;
    }
    hey_str_release_last(data);
    return;
  }
  if ((atomic_fetch_sub_explicit(&hdr->refs, 1u, memory_order_acq_rel) & ~HEY_STR_SHARED_ATOMIC_BIT) == 1u) {
    hey_str_release_last(data);
  }
}

/* ---- comparison ---- */

/* Equal bytes and length. The first 8 bytes (length and prefix) decide most unequal pairs in one compare; a short
 * pair is decided by the second 8 bytes; a long pair with the same address is equal; otherwise memcmp of the rest. */
static inline int hey_str_eq(const HeyStr *a, const HeyStr *b) {
  uint64_t a_head, b_head;
  memcpy(&a_head, a, 8);
  memcpy(&b_head, b, 8);
  if (a_head != b_head) return 0;
  uint64_t a_tail = hey_str_word(a), b_tail = hey_str_word(b);
  if (hey_str_is_short(a)) return a_tail == b_tail;
  if (hey_str_word_address(a_tail ^ b_tail) == 0) return 1;
  return memcmp(hey_str_data(a) + 4, hey_str_data(b) + 4, a->length - 4) == 0;
}

/* -1, 0 or 1 by unsigned byte order, a shorter String first when it is a prefix of the longer (memcmp order). */
static inline int hey_str_cmp(const HeyStr *a, const HeyStr *b) {
  uint32_t a_prefix = hey_str_prefix(a), b_prefix = hey_str_prefix(b);
  if (a_prefix != b_prefix) return a_prefix < b_prefix ? -1 : 1;
  size_t a_length = a->length, b_length = b->length;
  size_t shared = a_length < b_length ? a_length : b_length;
  if (shared > 4) {
    int order = memcmp(hey_str_data(a) + 4, hey_str_data(b) + 4, shared - 4);
    if (order) return order < 0 ? -1 : 1;
  }
  return (a_length > b_length) - (a_length < b_length);
}

/* ---- the rest (hey_str.c) ---- */

/* A String holding BYTES[0..length): short inline, else a new OWNED SDS block. Over 4 GiB aborts. */
HeyStr hey_str_from_bytes(const char *bytes, size_t length);
/* A String sharing the SDS String DATA: takes a NEW reference (the caller keeps its own). An immortal literal
 * becomes STATIC; 12 bytes or less are copied inline. */
HeyStr hey_str_from_sds(const char *data);
/* The same, but CONSUMES the caller's reference (a short copy releases it). */
HeyStr hey_str_adopt_sds(char *data);
/* A STATIC String over an immortal SDS literal (HEY_SDS or an emitter literal global); aborts on any other block. */
HeyStr hey_str_from_static(const char *sds_literal);

/* A piece [start, start + length) of S; out of range aborts. 12 bytes or less: a short String (a copy in the value,
 * no allocation). Longer: a BORROWED view into S's bytes. A BORROWED view MUST NOT outlive its parent and is
 * never stored (collection, field, return, message): call hey_str_to_owned first. Slicing a BORROWED view gives
 * another view of the same parent. */
HeyStr hey_str_slice(const HeyStr *s, size_t start, size_t length);
/* A String over BYTES[0..length) that the caller keeps alive and unchanged: 12 bytes or less are copied into the
 * value; longer is a BORROWED view with the same lifetime rule as a slice (no allocation, no reference). */
HeyStr hey_str_borrow_bytes(const char *bytes, size_t length);
/* A String safe to store: BORROWED is copied into a new OWNED block; short is returned as is (it is a value);
 * OWNED and STATIC are returned with a new reference. The caller releases the result. */
HeyStr hey_str_to_owned(const HeyStr *s);
/* An SDS data pointer holding S (a new reference for the caller to hey_sds_release): OWNED and STATIC share, short
 * and BORROWED are copied. The bridge to today's `str` lane. */
char *hey_str_to_sds(const HeyStr *s);
/* Append BYTES[0..length) to *S, which holds one reference and keeps holding one (copy-on-write). The only
 * operation that changes a String's bytes, and only when nothing else can see them: an OWNED block whose count is
 * one is grown in place (it may move, so any BORROWED view of it dies); a shared, STATIC or BORROWED String is
 * copied into a new OWNED block and its own reference released; a short result stays inline. Over 4 GiB aborts. */
void hey_str_append(HeyStr *s, const char *bytes, size_t length);

/* THE C BOUNDARY. A NUL-terminated view of S for a `const char *` C API:
 *   - OWNED / STATIC long: the block itself (SDS keeps a NUL after the bytes), no copy;
 *   - short under 12 bytes: the value's own inline bytes (zero-filled, so NUL-terminated), no copy; valid only
 *     while *s is, so pass a String that stays put;
 *   - short of exactly 12 bytes, and BORROWED: copied into SCRATCH when length + 1 <= scratch_size, else into a
 *     new malloc block stored in *heap_out.
 * *heap_out is set to NULL or to the block the caller must free(). Embedded NUL stays in the bytes: a C API would
 * stop at it, so a boundary that needs a whole C string must refuse hey_str_has_nul first (as
 * hey_cstr_value_require does today). */
const char *hey_str_cstr(const HeyStr *s, char *scratch, size_t scratch_size, char **heap_out);
int hey_str_has_nul(const HeyStr *s);

/* Canonical compiled String primitives. Addresses borrow stable HeyStr values;
 * retain/release change exactly one owner credit, not the value's location.
 * Box/unbox bridge the current boxed payload during its in-place migration. */
int64_t hey_llvm_string_equal(const HeyStr *left, const HeyStr *right);
int64_t hey_llvm_string_not_equal(const HeyStr *left, const HeyStr *right);
int64_t hey_llvm_string_less(const HeyStr *left, const HeyStr *right);
int64_t hey_llvm_string_less_equal(const HeyStr *left, const HeyStr *right);
int64_t hey_llvm_string_greater(const HeyStr *left, const HeyStr *right);
int64_t hey_llvm_string_greater_equal(const HeyStr *left, const HeyStr *right);
HeyStr hey_llvm_string_concat(const HeyStr *left, const HeyStr *right);
/* Consumes exactly the left credit after all managed-failure preconditions;
 * right is borrowed. Caller cleanup storage holds left until return. */
HeyStr hey_llvm_string_append_owned(const HeyStr *left, const HeyStr *right);
void hey_llvm_string_retain(const HeyStr *value);
void hey_llvm_string_release(const HeyStr *value);
HeyValue *hey_llvm_string_box(const HeyStr *value);
HeyStr hey_llvm_string_unbox(const HeyValue *value);

/* Unboxed HeyStr / i64 Map, Stream, and Text fast paths for compiled physical MIR. */
int64_t hey_llvm_json_has_str_i64(HeyValue *collection, const HeyStr *key);
HeyValue *hey_llvm_json_get_str_value(HeyValue *collection, const HeyStr *key);
HeyValue *hey_llvm_json_get_str_borrowed_value(HeyValue *collection, const HeyStr *key);
HeyValue *hey_llvm_json_get_str_borrowed_into(HeyValue *collection, const HeyStr *key, HeyValue *tmp);
HeyValue *hey_llvm_index_read_str_value(HeyValue *collection, const HeyStr *key);
HeyValue *hey_llvm_index_read_str_borrowed_value(HeyValue *collection, const HeyStr *key);
HeyValue *hey_llvm_index_read_str_borrowed_into(HeyValue *collection, const HeyStr *key, HeyValue *tmp);
HeyValue *hey_llvm_json_put_str_value(HeyValue *collection, const HeyStr *key, HeyValue *value);
HeyValue *hey_llvm_json_put_str_value_take_receiver(HeyValue *collection, const HeyStr *key, HeyValue *value);
HeyValue *hey_llvm_json_put_str_str(HeyValue *collection, const HeyStr *key, const HeyStr *value);
HeyValue *hey_llvm_json_put_str_str_take_receiver(HeyValue *collection, const HeyStr *key, const HeyStr *value);
HeyValue *hey_llvm_json_put_str_i64(HeyValue *collection, const HeyStr *key, int64_t value);
HeyValue *hey_llvm_json_put_str_i64_take_receiver(HeyValue *collection, const HeyStr *key, int64_t value);
HeyValue *hey_llvm_json_put_str_f64(HeyValue *collection, const HeyStr *key, double value);
HeyValue *hey_llvm_json_put_str_f64_take_receiver(HeyValue *collection, const HeyStr *key, double value);
HeyValue *hey_llvm_json_put_str_bool(HeyValue *collection, const HeyStr *key, int64_t value);
HeyValue *hey_llvm_json_put_str_bool_take_receiver(HeyValue *collection, const HeyStr *key, int64_t value);
HeyValue *hey_llvm_json_put_str_mi(HeyValue *collection, const HeyStr *key, HeyValue *value);
HeyValue *hey_llvm_json_put_str_mi_take_receiver(HeyValue *collection, const HeyStr *key, HeyValue *value);
HeyValue *hey_llvm_map_update_str_value(HeyValue *map, const HeyStr *key, HeyValue *default_value, HeyValue *updater);
HeyValue *hey_llvm_map_update_str_value_take_receiver(HeyValue *map, const HeyStr *key, HeyValue *default_value, HeyValue *updater);
HeyValue *hey_map_update_probe_take_receiver(HeyValue *map, const HeyStr *key, HeyValue **out_slot, HeyValue **out_map);
HeyValue *hey_map_update_probe_value_take_receiver(HeyValue *map, HeyValue *key, HeyValue **out_slot, HeyValue **out_map);
void hey_map_update_commit_slot_take(HeyValue *map, HeyValue *slot, HeyValue *val_take);
void hey_map_update_commit_slot_clone(HeyValue *map, HeyValue *slot, HeyValue *val_borrow);
int64_t hey_llvm_i64_less_value_i64(int64_t left, HeyValue *right);
int64_t hey_llvm_i64_greater_value_i64(int64_t left, HeyValue *right);
HeyValue *hey_llvm_value_add_i64(HeyValue *left, int64_t right);
HeyValue *hey_llvm_value_add_i64_into(HeyValue *left, int64_t right, HeyValue *tmp);
HeyValue *hey_llvm_array_push_str(HeyValue *collection, const HeyStr *value);
HeyValue *hey_llvm_array_push_str_owned(HeyValue *collection, const HeyStr *value);
HeyValue *hey_llvm_array_push_str_take_receiver(HeyValue *collection, const HeyStr *value);
int64_t hey_llvm_value_equal_str_i64(HeyValue *left, const HeyStr *right);
int64_t hey_llvm_value_not_equal_str_i64(HeyValue *left, const HeyStr *right);
HeyValue *hey_llvm_map_increment_str_i64(HeyValue *map, const HeyStr *key, int64_t delta);
HeyValue *hey_llvm_map_increment_str_i64_take_receiver(HeyValue *map, const HeyStr *key, int64_t delta);
HeyValue *hey_llvm_map_increment_str_mi(HeyValue *map, const HeyStr *key, HeyValue *delta);
HeyValue *hey_llvm_map_increment_str_mi_take_receiver(HeyValue *map, const HeyStr *key, HeyValue *delta);
HeyValue *hey_llvm_split_str_value(const HeyStr *text, const HeyStr *separator);
HeyValue *hey_llvm_split_value_str_value(HeyValue *text, const HeyStr *separator);
int64_t hey_str_split_once_raw(const HeyStr *text, const HeyStr *separator, HeyStr *out_left, HeyStr *out_right);
HeyValue *hey_llvm_text_split_once_str_value(const HeyStr *text, const HeyStr *separator);
HeyValue *hey_llvm_text_split_once_value(HeyValue *text, HeyValue *separator);
HeyValue *hey_llvm_stream_read_line_i64_value(HeyValue *handle, int64_t limit);
HeyValue *hey_llvm_stream_each_line_value(HeyValue *handle, int64_t limit, HeyValue *cb);
HeyValue *hey_llvm_stream_each_line_fold_value(HeyValue *init, HeyValue *handle, int64_t limit, int64_t max_rows, HeyValue *cb);
HeyValue *hey_llvm_stream_each_line_fold_take_value(HeyValue *init, HeyValue *handle, int64_t limit, int64_t max_rows, HeyValue *cb);
HeyValue *hey_llvm_stream_each_line_fold_direct_take(HeyValue *init, HeyValue *handle, int64_t limit, int64_t max_rows, HeyValue *(*cb)(HeyValue *, const HeyStr *));
int64_t hey_llvm_parse_fixed_str_i64(const HeyStr *text, int64_t scale);
HeyStr hey_llvm_format_fixed_str(int64_t value, int64_t scale);

#ifdef __cplusplus
}
#endif

#endif
