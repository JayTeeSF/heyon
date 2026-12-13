// SPDX-License-Identifier: Apache-2.0
#ifndef JYT_STR_H
#define JYT_STR_H

/* JytStr: the 16-byte String value (runbook Phase S, step S1; docs/agents/hey-str.md).
 *
 *   short (length <= 12):  [ u32 length | 12 bytes inline, zero after the last byte ]
 *   long  (length  > 12):  [ u32 length | 4-byte prefix | 8-byte word = address | class << 54 ]
 *
 * A long String's bytes live in an SDS block (runtime/jyt_runtime.h: 32-byte header before the bytes, NUL after)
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
typedef struct JytValue JytValue;

#define JYT_STR_INLINE_MAX 12u
#define JYT_STR_MAX_LENGTH ((size_t)UINT32_MAX)

typedef struct JytStr {
  _Alignas(8) uint32_t length;
  /* short: the bytes, zero-filled after length. long: bytes[0..4) prefix, bytes[4..12) the tagged word. */
  unsigned char bytes[12];
} JytStr;

_Static_assert(sizeof(JytStr) == 16, "JytStr is exactly 16 bytes (two registers)");
_Static_assert(_Alignof(JytStr) == 8, "JytStr is 8-byte aligned");
_Static_assert(offsetof(JytStr, bytes) == 4, "the prefix follows the 32-bit length");

typedef enum {
  JYT_STR_OWNED = 0,    /* data pointer of a refcounted SDS block */
  JYT_STR_STATIC = 1,   /* data pointer of an immortal SDS literal */
  JYT_STR_BORROWED = 2, /* pointer into another String's bytes: never stored, never outlives its parent */
  JYT_STR_CONCAT = 3,   /* reserved for step S8; no constructor makes one */
  JYT_STR_SHORT = 4     /* not a tag: the bytes are inline in the value */
} JytStrClass;

/* Mirror of the runtime's SDS header (struct JytStringBacking in jyt_rt_internal.h), for the inline refcount paths. */
typedef struct {
  atomic_size_t refs;
  char *base;
  size_t length;
  size_t cap_origin;
} JytStrSdsHeader;
_Static_assert(sizeof(JytStrSdsHeader) == 32, "SDS header is 32 bytes before the data pointer");

/* An SDS literal's count starts at 2^62 (JYT_SDS); anything at or above 2^61 is immortal. */
#define JYT_STR_IMMORTAL_REFS ((size_t)1 << 61)
/* Sticky shared-atomic RC flag bit inside JytStrSdsHeader::refs (matches JYT_RC_SHARED_ATOMIC_BIT_SZ). */
#define JYT_STR_SHARED_ATOMIC_BIT ((size_t)1u << 29)
#define JYT_STR_CLASS_SHIFT 54
#define JYT_STR_CLASS_BITS (((uint64_t)3) << JYT_STR_CLASS_SHIFT)

#if defined(__GNUC__) || defined(__clang__)
#define JYT_STR_ALWAYS_INLINE __attribute__((always_inline))
#else
#define JYT_STR_ALWAYS_INLINE
#endif

static inline JYT_STR_ALWAYS_INLINE uint64_t jyt_str_word_pack(uintptr_t address, JytStrClass klass) {
  return (uint64_t)address | ((uint64_t)klass << JYT_STR_CLASS_SHIFT);
}

static inline JYT_STR_ALWAYS_INLINE uint64_t jyt_str_word_address(uint64_t word) { return word & ~JYT_STR_CLASS_BITS; }

static inline JYT_STR_ALWAYS_INLINE JytStrClass jyt_str_word_class(uint64_t word) { return (JytStrClass)((word >> JYT_STR_CLASS_SHIFT) & 3u); }

/* ---- the tagged word ---- */

static inline JYT_STR_ALWAYS_INLINE uint64_t jyt_str_word(const JytStr *s) {
  uint64_t word;
  memcpy(&word, s->bytes + 4, sizeof word);
  return word;
}

static inline JYT_STR_ALWAYS_INLINE int jyt_str_is_short(const JytStr *s) { return s->length <= JYT_STR_INLINE_MAX; }

/* The JytStr arm of the one length accessor (jyt_string_length in jyt_runtime.h); WP12 routes it there. */
static inline JYT_STR_ALWAYS_INLINE size_t jyt_str_length(const JytStr *s) { return s->length; }

static inline JYT_STR_ALWAYS_INLINE JytStrClass jyt_str_class(const JytStr *s) {
  if (jyt_str_is_short(s)) return JYT_STR_SHORT;
  return jyt_str_word_class(jyt_str_word(s));
}

/* The bytes: inside the value for a short String (valid while *s is), else the block or the parent's bytes. */
static inline JYT_STR_ALWAYS_INLINE const char *jyt_str_data(const JytStr *s) {
  if (jyt_str_is_short(s)) return (const char *)s->bytes;
  return (const char *)(uintptr_t)jyt_str_word_address(jyt_str_word(s));
}

/* The first four bytes (zero-filled past the end) as a big-endian number: comparing two prefixes as integers
 * orders them like memcmp. */
static inline JYT_STR_ALWAYS_INLINE uint32_t jyt_str_prefix(const JytStr *s) {
  return ((uint32_t)s->bytes[0] << 24) | ((uint32_t)s->bytes[1] << 16) | ((uint32_t)s->bytes[2] << 8) | (uint32_t)s->bytes[3];
}

static inline JYT_STR_ALWAYS_INLINE JytStr jyt_str_empty(void) {
  JytStr s;
  memset(&s, 0, sizeof s);
  return s;
}

/* ---- ownership ---- */

static inline JYT_STR_ALWAYS_INLINE JytStrSdsHeader *jyt_str_sds_header_of(const char *data) { return (JytStrSdsHeader *)(uintptr_t)data - 1; }

/* Mark an owned SDS backing shared-atomic strictly BEFORE cross-thread publication
 * (globals, actor sends, Web.serve routes/closures, worker handoffs). Once set,
 * JYT_STR_SHARED_ATOMIC_BIT is permanent so all threads take the atomic RMW path. */
static inline void jyt_str_sds_mark_shared(const char *data) {
  if (!data) return;
  JytStrSdsHeader *hdr = jyt_str_sds_header_of(data);
  size_t refs = atomic_load_explicit(&hdr->refs, memory_order_acquire);
  if (refs >= JYT_STR_IMMORTAL_REFS || (refs & JYT_STR_SHARED_ATOMIC_BIT) != 0u) return;
  atomic_fetch_or_explicit(&hdr->refs, JYT_STR_SHARED_ATOMIC_BIT, memory_order_acq_rel);
}

/* A new reference. Short, STATIC and BORROWED cost nothing (BORROWED is never retained: it owns nothing).
 * Thread-local OWNED blocks use non-atomic load/store; cross-thread shared blocks carry JYT_STR_SHARED_ATOMIC_BIT. */
static inline JYT_STR_ALWAYS_INLINE void jyt_str_retain(const JytStr *s) {
  if (jyt_str_is_short(s)) return;
  uint64_t word = jyt_str_word(s);
  if (jyt_str_word_class(word) != JYT_STR_OWNED) return;
  JytStrSdsHeader *hdr = jyt_str_sds_header_of((const char *)(uintptr_t)jyt_str_word_address(word));
  size_t refs = atomic_load_explicit(&hdr->refs, memory_order_relaxed);
  if (__builtin_expect(refs >= JYT_STR_IMMORTAL_REFS, 0)) return;
  if (__builtin_expect((refs & JYT_STR_SHARED_ATOMIC_BIT) == 0u, 1)) {
    atomic_store_explicit(&hdr->refs, refs + 1u, memory_order_relaxed);
    return;
  }
  atomic_fetch_add_explicit(&hdr->refs, 1u, memory_order_relaxed);
}

void jyt_str_release_last(const char *data);
/* JYT_ALLOC_STATS accounting of one compiled-code String release: owned is 1 when it drops an owner of a heap backing. */
void jyt_alloc_note_string_release(int owned);

/* Drop a reference. The last OWNED reference frees the block through the runtime (jyt_sds_release). */
static inline JYT_STR_ALWAYS_INLINE void jyt_str_release(const JytStr *s) {
  if (jyt_str_is_short(s)) return;
  uint64_t word = jyt_str_word(s);
  if (jyt_str_word_class(word) != JYT_STR_OWNED) return;
  const char *data = (const char *)(uintptr_t)jyt_str_word_address(word);
  JytStrSdsHeader *hdr = jyt_str_sds_header_of(data);
  size_t refs = atomic_load_explicit(&hdr->refs, memory_order_relaxed);
  if (__builtin_expect(refs >= JYT_STR_IMMORTAL_REFS, 0)) return;
  if (__builtin_expect((refs & JYT_STR_SHARED_ATOMIC_BIT) == 0u, 1)) {
    if (refs > 1u) {
      atomic_store_explicit(&hdr->refs, refs - 1u, memory_order_relaxed);
      return;
    }
    jyt_str_release_last(data);
    return;
  }
  if ((atomic_fetch_sub_explicit(&hdr->refs, 1u, memory_order_acq_rel) & ~JYT_STR_SHARED_ATOMIC_BIT) == 1u) {
    jyt_str_release_last(data);
  }
}

/* ---- comparison ---- */

/* Equal bytes and length. The first 8 bytes (length and prefix) decide most unequal pairs in one compare; a short
 * pair is decided by the second 8 bytes; a long pair with the same address is equal; otherwise memcmp of the rest. */
static inline int jyt_str_eq(const JytStr *a, const JytStr *b) {
  uint64_t a_head, b_head;
  memcpy(&a_head, a, 8);
  memcpy(&b_head, b, 8);
  if (a_head != b_head) return 0;
  uint64_t a_tail = jyt_str_word(a), b_tail = jyt_str_word(b);
  if (jyt_str_is_short(a)) return a_tail == b_tail;
  if (jyt_str_word_address(a_tail ^ b_tail) == 0) return 1;
  return memcmp(jyt_str_data(a) + 4, jyt_str_data(b) + 4, a->length - 4) == 0;
}

/* -1, 0 or 1 by unsigned byte order, a shorter String first when it is a prefix of the longer (memcmp order). */
static inline int jyt_str_cmp(const JytStr *a, const JytStr *b) {
  uint32_t a_prefix = jyt_str_prefix(a), b_prefix = jyt_str_prefix(b);
  if (a_prefix != b_prefix) return a_prefix < b_prefix ? -1 : 1;
  size_t a_length = a->length, b_length = b->length;
  size_t shared = a_length < b_length ? a_length : b_length;
  if (shared > 4) {
    int order = memcmp(jyt_str_data(a) + 4, jyt_str_data(b) + 4, shared - 4);
    if (order) return order < 0 ? -1 : 1;
  }
  return (a_length > b_length) - (a_length < b_length);
}

/* ---- the rest (jyt_str.c) ---- */

/* A String holding BYTES[0..length): short inline, else a new OWNED SDS block. Over 4 GiB aborts. */
JytStr jyt_str_from_bytes(const char *bytes, size_t length);
/* A String sharing the SDS String DATA: takes a NEW reference (the caller keeps its own). An immortal literal
 * becomes STATIC; 12 bytes or less are copied inline. */
JytStr jyt_str_from_sds(const char *data);
/* The same, but CONSUMES the caller's reference (a short copy releases it). */
JytStr jyt_str_adopt_sds(char *data);
/* A STATIC String over an immortal SDS literal (JYT_SDS or an emitter literal global); aborts on any other block. */
JytStr jyt_str_from_static(const char *sds_literal);

/* A piece [start, start + length) of S; out of range aborts. 12 bytes or less: a short String (a copy in the value,
 * no allocation). Longer: a BORROWED view into S's bytes. A BORROWED view MUST NOT outlive its parent and is
 * never stored (collection, field, return, message): call jyt_str_to_owned first. Slicing a BORROWED view gives
 * another view of the same parent. */
JytStr jyt_str_slice(const JytStr *s, size_t start, size_t length);
/* A String over BYTES[0..length) that the caller keeps alive and unchanged: 12 bytes or less are copied into the
 * value; longer is a BORROWED view with the same lifetime rule as a slice (no allocation, no reference). */
JytStr jyt_str_borrow_bytes(const char *bytes, size_t length);
/* A String safe to store: BORROWED is copied into a new OWNED block; short is returned as is (it is a value);
 * OWNED and STATIC are returned with a new reference. The caller releases the result. */
JytStr jyt_str_to_owned(const JytStr *s);
/* An SDS data pointer holding S (a new reference for the caller to jyt_sds_release): OWNED and STATIC share, short
 * and BORROWED are copied. The bridge to today's `str` lane. */
char *jyt_str_to_sds(const JytStr *s);
/* Append BYTES[0..length) to *S, which holds one reference and keeps holding one (copy-on-write). The only
 * operation that changes a String's bytes, and only when nothing else can see them: an OWNED block whose count is
 * one is grown in place (it may move, so any BORROWED view of it dies); a shared, STATIC or BORROWED String is
 * copied into a new OWNED block and its own reference released; a short result stays inline. Over 4 GiB aborts. */
void jyt_str_append(JytStr *s, const char *bytes, size_t length);

/* THE C BOUNDARY. A NUL-terminated view of S for a `const char *` C API:
 *   - OWNED / STATIC long: the block itself (SDS keeps a NUL after the bytes), no copy;
 *   - short under 12 bytes: the value's own inline bytes (zero-filled, so NUL-terminated), no copy; valid only
 *     while *s is, so pass a String that stays put;
 *   - short of exactly 12 bytes, and BORROWED: copied into SCRATCH when length + 1 <= scratch_size, else into a
 *     new malloc block stored in *heap_out.
 * *heap_out is set to NULL or to the block the caller must free(). Embedded NUL stays in the bytes: a C API would
 * stop at it, so a boundary that needs a whole C string must refuse jyt_str_has_nul first (as
 * jyt_cstr_value_require does today). */
const char *jyt_str_cstr(const JytStr *s, char *scratch, size_t scratch_size, char **heap_out);
int jyt_str_has_nul(const JytStr *s);

/* Canonical compiled String primitives. Addresses borrow stable JytStr values;
 * retain/release change exactly one owner credit, not the value's location.
 * Box/unbox bridge the current boxed payload during its in-place migration. */
int64_t jyt_llvm_string_equal(const JytStr *left, const JytStr *right);
int64_t jyt_llvm_string_not_equal(const JytStr *left, const JytStr *right);
int64_t jyt_llvm_string_less(const JytStr *left, const JytStr *right);
int64_t jyt_llvm_string_less_equal(const JytStr *left, const JytStr *right);
int64_t jyt_llvm_string_greater(const JytStr *left, const JytStr *right);
int64_t jyt_llvm_string_greater_equal(const JytStr *left, const JytStr *right);
JytStr jyt_llvm_string_concat(const JytStr *left, const JytStr *right);
/* Consumes exactly the left credit after all managed-failure preconditions;
 * right is borrowed. Caller cleanup storage holds left until return. */
JytStr jyt_llvm_string_append_owned(const JytStr *left, const JytStr *right);
void jyt_llvm_string_retain(const JytStr *value);
void jyt_llvm_string_release(const JytStr *value);
JytValue *jyt_llvm_string_box(const JytStr *value);
JytStr jyt_llvm_string_unbox(const JytValue *value);

/* Unboxed JytStr / i64 Map, Stream, and Text fast paths for compiled physical MIR. */
int64_t jyt_llvm_json_has_str_i64(JytValue *collection, const JytStr *key);
JytValue *jyt_llvm_json_get_str_value(JytValue *collection, const JytStr *key);
JytValue *jyt_llvm_json_get_str_borrowed_value(JytValue *collection, const JytStr *key);
JytValue *jyt_llvm_json_get_str_borrowed_into(JytValue *collection, const JytStr *key, JytValue *tmp);
JytValue *jyt_llvm_index_read_str_value(JytValue *collection, const JytStr *key);
JytValue *jyt_llvm_index_read_str_borrowed_value(JytValue *collection, const JytStr *key);
JytValue *jyt_llvm_index_read_str_borrowed_into(JytValue *collection, const JytStr *key, JytValue *tmp);
JytValue *jyt_llvm_json_put_str_value(JytValue *collection, const JytStr *key, JytValue *value);
JytValue *jyt_llvm_json_put_str_value_take_receiver(JytValue *collection, const JytStr *key, JytValue *value);
JytValue *jyt_llvm_json_put_str_str(JytValue *collection, const JytStr *key, const JytStr *value);
JytValue *jyt_llvm_json_put_str_str_take_receiver(JytValue *collection, const JytStr *key, const JytStr *value);
JytValue *jyt_llvm_json_put_str_i64(JytValue *collection, const JytStr *key, int64_t value);
JytValue *jyt_llvm_json_put_str_i64_take_receiver(JytValue *collection, const JytStr *key, int64_t value);
JytValue *jyt_llvm_json_put_str_f64(JytValue *collection, const JytStr *key, double value);
JytValue *jyt_llvm_json_put_str_f64_take_receiver(JytValue *collection, const JytStr *key, double value);
JytValue *jyt_llvm_json_put_str_bool(JytValue *collection, const JytStr *key, int64_t value);
JytValue *jyt_llvm_json_put_str_bool_take_receiver(JytValue *collection, const JytStr *key, int64_t value);
JytValue *jyt_llvm_json_put_str_mi(JytValue *collection, const JytStr *key, JytValue *value);
JytValue *jyt_llvm_json_put_str_mi_take_receiver(JytValue *collection, const JytStr *key, JytValue *value);
JytValue *jyt_llvm_map_update_str_value(JytValue *map, const JytStr *key, JytValue *default_value, JytValue *updater);
JytValue *jyt_llvm_map_update_str_value_take_receiver(JytValue *map, const JytStr *key, JytValue *default_value, JytValue *updater);
JytValue *jyt_map_update_probe_take_receiver(JytValue *map, const JytStr *key, JytValue **out_slot, JytValue **out_map);
JytValue *jyt_map_update_probe_value_take_receiver(JytValue *map, JytValue *key, JytValue **out_slot, JytValue **out_map);
void jyt_map_update_commit_slot_take(JytValue *map, JytValue *slot, JytValue *val_take);
void jyt_map_update_commit_slot_clone(JytValue *map, JytValue *slot, JytValue *val_borrow);
int64_t jyt_llvm_i64_less_value_i64(int64_t left, JytValue *right);
int64_t jyt_llvm_i64_greater_value_i64(int64_t left, JytValue *right);
JytValue *jyt_llvm_value_add_i64(JytValue *left, int64_t right);
JytValue *jyt_llvm_value_add_i64_into(JytValue *left, int64_t right, JytValue *tmp);
JytValue *jyt_llvm_array_push_str(JytValue *collection, const JytStr *value);
JytValue *jyt_llvm_array_push_str_owned(JytValue *collection, const JytStr *value);
JytValue *jyt_llvm_array_push_str_take_receiver(JytValue *collection, const JytStr *value);
int64_t jyt_llvm_value_equal_str_i64(JytValue *left, const JytStr *right);
int64_t jyt_llvm_value_not_equal_str_i64(JytValue *left, const JytStr *right);
JytValue *jyt_llvm_map_increment_str_i64(JytValue *map, const JytStr *key, int64_t delta);
JytValue *jyt_llvm_map_increment_str_i64_take_receiver(JytValue *map, const JytStr *key, int64_t delta);
JytValue *jyt_llvm_map_increment_str_mi(JytValue *map, const JytStr *key, JytValue *delta);
JytValue *jyt_llvm_map_increment_str_mi_take_receiver(JytValue *map, const JytStr *key, JytValue *delta);
JytValue *jyt_llvm_split_str_value(const JytStr *text, const JytStr *separator);
JytValue *jyt_llvm_split_value_str_value(JytValue *text, const JytStr *separator);
int64_t jyt_str_split_once_raw(const JytStr *text, const JytStr *separator, JytStr *out_left, JytStr *out_right);
JytValue *jyt_llvm_text_split_once_str_value(const JytStr *text, const JytStr *separator);
JytValue *jyt_llvm_text_split_once_value(JytValue *text, JytValue *separator);
JytValue *jyt_llvm_stream_read_line_i64_value(JytValue *handle, int64_t limit);
JytValue *jyt_llvm_stream_each_line_value(JytValue *handle, int64_t limit, JytValue *cb);
JytValue *jyt_llvm_stream_each_line_fold_value(JytValue *init, JytValue *handle, int64_t limit, int64_t max_rows, JytValue *cb);
JytValue *jyt_llvm_stream_each_line_fold_take_value(JytValue *init, JytValue *handle, int64_t limit, int64_t max_rows, JytValue *cb);
JytValue *jyt_llvm_stream_each_line_fold_direct_take(JytValue *init, JytValue *handle, int64_t limit, int64_t max_rows, JytValue *(*cb)(JytValue *, const JytStr *));
int64_t jyt_llvm_parse_fixed_str_i64(const JytStr *text, int64_t scale);
JytStr jyt_llvm_format_fixed_str(int64_t value, int64_t scale);

#ifdef __cplusplus
}
#endif

#endif
