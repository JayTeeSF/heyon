// SPDX-License-Identifier: Apache-2.0
#include "hey_rt_internal.h"

/* Tagged, borrowing interfaces for the declared bytes arity alternatives.
 * The language builtins consume values, so clone payload ownership, never the
 * caller's box. Even a bytes pass-through returns a separate owned carrier.
 * The semantic owner validates types/encodings and supplies the unary behavior. */
HeyValue *hey_llvm_bytes_value(HeyValue *value) {
  return hey_llvm_box_value(hey_bytes_builtin(value ? hey_value_clone(*value) : hey_nil()));
}

HeyValue *hey_llvm_bytes_encoding_value(HeyValue *value, HeyValue *encoding) {
  HeyValue input = value ? hey_value_clone(*value) : hey_nil();
  HeyValue codec = encoding ? hey_value_clone(*encoding) : hey_nil();
  return hey_llvm_box_value(hey_bytes_builtin2(input, codec));
}

/* A Bytes literal: its immortal static hex digits, decoded into an owned Bytes value. */
HeyValue *hey_llvm_bytes_from_hex_static(const char *hex) {
  return hey_llvm_box_value(hey_bytes_from_hex_cstr(hex));
}

HeyValue *hey_llvm_slice_boxed_value(HeyValue *value, HeyValue *start, HeyValue *count) {
  if (value && start && count && start->kind == HEY_INT && count->kind == HEY_INT &&
      start->as.int_value >= 0 && count->as.int_value >= 0 &&
      (value->kind == HEY_STRING || value->kind == HEY_BYTES)) {
    return hey_llvm_slice_value(value, start->as.int_value, count->as.int_value);
  }
  return hey_llvm_box_value(hey_slice_builtin(value ? hey_value_clone(*value) : hey_nil(),
                                            start ? hey_value_clone(*start) : hey_nil(),
                                            count ? hey_value_clone(*count) : hey_nil()));
}

HeyValue *hey_llvm_slice_value(HeyValue *value, long start, long count) {
  if (!value) return hey_llvm_box_value(hey_nil());
  if (value->kind == HEY_STRING && start >= 0 && count >= 0) {
    HeyStr val_s = hey_value_to_heystr_borrowed(value);
    HeyStr piece = hey_str_slice(&val_s, (size_t)start, (size_t)count);
    return hey_llvm_box_value(hey_string_from_str_owned(hey_str_to_owned(&piece)));
  }
  /* A Bytes slice is a view, made here straight from the borrowed source with one retain of its backing. The
   * general path below clones the source first (a retain), views the clone (a second retain) and drops the
   * clone (a release): three atomic updates of one reference count per slice, and when several workers
   * slice one shared file mapping, every one of them is a cache line they fight over. The clipping is
   * hey_slice_builtin's and hey_bytes_view's. */
  if (value->kind == HEY_BYTES && start >= 0 && count >= 0) {
    size_t total = hey_bytes_value_length(value);
    size_t offset = (size_t)start;
    size_t length = (size_t)count;
    if (offset > total) offset = total;
    if (length > total - offset) length = total - offset;
    HeyBytesBacking *backing = hey_bytes_value_backing(value);
    unsigned char *bdata = hey_bytes_value_data(value);
    size_t backing_offset = 0;
    if (backing && backing->base && bdata)
      backing_offset = (size_t)(bdata - backing->base);
    return hey_llvm_box_value(hey_bytes_from_backing(backing, backing_offset + offset, length, 1));
  }
  return hey_llvm_box_value(hey_slice_builtin(hey_value_clone(*value), hey_int(start), hey_int(count)));
}

/* hey_llvm_sha256_text_boxed_string lives in pal_crypto.c (rt_tls_crypto). */

/* The canonical constructors borrow their actual tagged operands and return
 * one owned length-bearing String carrier. The consuming semantic owners keep
 * all validation/encoding diagnostics; the LLVM boundary must not render tags
 * or rematerialize a decoded String through a C string. */
static HeyValue hey_llvm_text_borrowed_result(HeyValue *value, HeyValue *encoding, int encoded) {
  HeyValue input = value ? hey_value_clone(*value) : hey_nil();
  if (encoded) {
    HeyValue label = encoding ? hey_value_clone(*encoding) : hey_nil();
    return hey_text_builtin2(input, label);
  }
  return hey_text_builtin(input);
}

HeyValue *hey_llvm_text_boxed_value(HeyValue *value) {
  return hey_llvm_box_value(hey_llvm_text_borrowed_result(value, NULL, 0));
}

HeyValue *hey_llvm_text_encoding_boxed_value(HeyValue *value, HeyValue *encoding) {
  return hey_llvm_box_value(hey_llvm_text_borrowed_result(value, encoding, 1));
}

__attribute__((noinline, cold))
static long hey_llvm_byte_at_value_slow(HeyValue *value, long index) {
  if (!value || value->kind != HEY_BYTES) {
    hey_runtime_error("Bytes.at expects bytes");
    return 0;
  }
  char message[128];
  snprintf(message, sizeof(message), "index %ld is %s a Bytes of %zu", index,
           index < 0 ? "before the start of" : "past the end of", hey_bytes_value_length(value));
  hey_runtime_fail(HEY_FAILURE_INDEX, message);
  return 0;
}

long hey_llvm_byte_at_value_i64(HeyValue *value, long index) {
  if (__builtin_expect(value != NULL && value->kind == HEY_BYTES &&
                       (uint64_t)index < (uint64_t)hey_bytes_value_length(value), 1)) {
    return (long)hey_bytes_value_data(value)[(size_t)index];
  }
  return hey_llvm_byte_at_value_slow(value, index);
}

/* hey_llvm_actors_value, hey_llvm_scheduler_info_value, hey_llvm_actor_pid_i64 live in hey_rt_actors.c (rt_actors_jobs). */


/* ---- Zero-copy Bytes scanning & parsing (`[000.105]`) ---- */

long hey_llvm_bytes_slice_equals_i64(HeyValue *bytes, long offset, HeyValue *other) {
  HeyValue b1 = bytes ? *bytes : hey_nil();
  HeyValue b2 = other ? *other : hey_nil();
  if (b1.kind != HEY_BYTES || b2.kind != HEY_BYTES) {
    hey_runtime_error("Bytes.slice_equals? expects bytes, integer offset, and bytes");
    return 0;
  }
  if (offset < 0) return 0;
  size_t off = (size_t)offset;
  size_t len1 = hey_bytes_value_length(&b1);
  size_t len2 = hey_bytes_value_length(&b2);
  if (off > len1 || len2 > len1 - off) return 0;
  if (len2 == 0) return 1;
  return memcmp(hey_bytes_value_data(&b1) + off, hey_bytes_value_data(&b2), len2) == 0 ? 1 : 0;
}

__attribute__((noinline, cold))
static long hey_llvm_bytes_find_byte_slow(void) {
  hey_runtime_error("find_byte expects bytes, a byte value, and non-negative bounds");
  return -1;
}

long hey_llvm_bytes_find_byte_i64(HeyValue *bytes, long byte_val, long start) {
  if (__builtin_expect(!bytes || bytes->kind != HEY_BYTES ||
                       (uint64_t)byte_val > 255u || start < 0, 0)) {
    return hey_llvm_bytes_find_byte_slow();
  }
  size_t n = hey_bytes_value_length(bytes);
  size_t s = (size_t)start;
  if (__builtin_expect(s >= n, 0)) return -1;
  const unsigned char *data = hey_bytes_value_data(bytes);
  const unsigned char *p = data + s;
  size_t rem = n - s;
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
  /* 64-bit SWAR fast prefix for short spans (lines/delimiters); falls through to SIMD memchr for long spans. */
  size_t fast_n = rem < 32u ? rem : 32u;
  uint64_t mask = (uint64_t)(unsigned char)byte_val * 0x0101010101010101ULL;
  size_t i = 0u;
  while (i + 8u <= fast_n) {
    uint64_t word = 0u;
    memcpy(&word, p + i, 8u);
    uint64_t x = word ^ mask;
    uint64_t has = (x - 0x0101010101010101ULL) & ~x & 0x8080808080808080ULL;
    if (has) return (long)(s + i + ((unsigned)__builtin_ctzll(has) >> 3));
    i += 8u;
  }
  if (rem <= 32u) {
    unsigned char target = (unsigned char)byte_val;
    for (; i < rem; i++) {
      if (p[i] == target) return (long)(s + i);
    }
    return -1;
  }
  p += i;
  rem -= i;
#endif
  const unsigned char *hit = (const unsigned char *)memchr(p, (int)byte_val, rem);
  return hit ? (long)(hit - data) : -1;
}

static inline uint64_t hey_read_u64_le_unaligned(const unsigned char *p) {
  uint64_t v = 0u;
  memcpy(&v, p, 8u);
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
  v = __builtin_bswap64(v);
#endif
  return v;
}

static inline uint32_t hey_read_u32_le_unaligned(const unsigned char *p) {
  uint32_t v = 0u;
  memcpy(&v, p, 4u);
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
  v = __builtin_bswap32(v);
#endif
  return v;
}

static inline uint16_t hey_read_u16_le_unaligned(const unsigned char *p) {
  uint16_t v = 0u;
  memcpy(&v, p, 2u);
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
  v = __builtin_bswap16(v);
#endif
  return v;
}

__attribute__((noinline, cold))
static long hey_llvm_bytes_equals_slice_slow(HeyValue *a, HeyValue *b) {
  if (!a || a->kind != HEY_BYTES || !b || b->kind != HEY_BYTES) {
    hey_runtime_error("Bytes.equals_slice expects two Bytes values and non-negative offsets and length");
    return 0;
  }
  hey_runtime_fail(HEY_FAILURE_INDEX, "Bytes.equals_slice slice out of bounds");
  return 0;
}

long hey_llvm_bytes_equals_slice_i64(HeyValue *a, long a_off, HeyValue *b, long b_off, long length) {
  if (__builtin_expect(!a || a->kind != HEY_BYTES || !b || b->kind != HEY_BYTES ||
                       a_off < 0 || b_off < 0 || length < 0, 0)) {
    return hey_llvm_bytes_equals_slice_slow(a, b);
  }
  size_t la = hey_bytes_value_length(a);
  size_t lb = hey_bytes_value_length(b);
  size_t oa = (size_t)a_off;
  size_t ob = (size_t)b_off;
  size_t n = (size_t)length;
  if (__builtin_expect(oa > la || n > la - oa || ob > lb || n > lb - ob, 0)) {
    return hey_llvm_bytes_equals_slice_slow(a, b);
  }
  if (n == 0u) return 1;
  return memcmp(hey_bytes_value_data(a) + oa, hey_bytes_value_data(b) + ob, n) == 0 ? 1 : 0;
}

__attribute__((noinline, cold))
static long hey_llvm_binary_read_slow(HeyValue *bytes, long offset, size_t width) {
  if (!bytes || bytes->kind != HEY_BYTES) {
    hey_runtime_error("Bytes.at expects bytes");
    return 0;
  }
  size_t total = hey_bytes_value_length(bytes);
  long bad_idx = offset < 0 ? offset : (long)(offset + (long)width - 1L);
  if (offset >= 0 && (size_t)offset >= total) bad_idx = offset;
  char message[128];
  snprintf(message, sizeof(message), "index %ld is %s a Bytes of %zu", bad_idx,
           bad_idx < 0 ? "before the start of" : "past the end of", total);
  hey_runtime_fail(HEY_FAILURE_INDEX, message);
  return 0;
}

long hey_llvm_binary_read_u16_le_i64(HeyValue *bytes, long offset) {
  if (__builtin_expect(bytes != NULL && bytes->kind == HEY_BYTES && offset >= 0, 1)) {
    size_t total = hey_bytes_value_length(bytes);
    size_t off = (size_t)offset;
    if (__builtin_expect(off <= total && total - off >= 2u, 1)) {
      return (long)hey_read_u16_le_unaligned(hey_bytes_value_data(bytes) + off);
    }
  }
  return hey_llvm_binary_read_slow(bytes, offset, 2u);
}

long hey_llvm_binary_read_u16_be_i64(HeyValue *bytes, long offset) {
  if (__builtin_expect(bytes != NULL && bytes->kind == HEY_BYTES && offset >= 0, 1)) {
    size_t total = hey_bytes_value_length(bytes);
    size_t off = (size_t)offset;
    if (__builtin_expect(off <= total && total - off >= 2u, 1)) {
      uint16_t v = hey_read_u16_le_unaligned(hey_bytes_value_data(bytes) + off);
      return (long)__builtin_bswap16(v);
    }
  }
  return hey_llvm_binary_read_slow(bytes, offset, 2u);
}

long hey_llvm_binary_read_u32_le_i64(HeyValue *bytes, long offset) {
  if (__builtin_expect(bytes != NULL && bytes->kind == HEY_BYTES && offset >= 0, 1)) {
    size_t total = hey_bytes_value_length(bytes);
    size_t off = (size_t)offset;
    if (__builtin_expect(off <= total && total - off >= 4u, 1)) {
      return (long)(uint64_t)hey_read_u32_le_unaligned(hey_bytes_value_data(bytes) + off);
    }
  }
  return hey_llvm_binary_read_slow(bytes, offset, 4u);
}

long hey_llvm_binary_read_u32_be_i64(HeyValue *bytes, long offset) {
  if (__builtin_expect(bytes != NULL && bytes->kind == HEY_BYTES && offset >= 0, 1)) {
    size_t total = hey_bytes_value_length(bytes);
    size_t off = (size_t)offset;
    if (__builtin_expect(off <= total && total - off >= 4u, 1)) {
      uint32_t v = hey_read_u32_le_unaligned(hey_bytes_value_data(bytes) + off);
      return (long)(uint64_t)__builtin_bswap32(v);
    }
  }
  return hey_llvm_binary_read_slow(bytes, offset, 4u);
}

long hey_llvm_binary_read_i64_le_i64(HeyValue *bytes, long offset) {
  if (__builtin_expect(bytes != NULL && bytes->kind == HEY_BYTES && offset >= 0, 1)) {
    size_t total = hey_bytes_value_length(bytes);
    size_t off = (size_t)offset;
    if (__builtin_expect(off <= total && total - off >= 8u, 1)) {
      return (long)(int64_t)hey_read_u64_le_unaligned(hey_bytes_value_data(bytes) + off);
    }
  }
  return hey_llvm_binary_read_slow(bytes, offset, 8u);
}

long hey_llvm_binary_read_i64_be_i64(HeyValue *bytes, long offset) {
  if (__builtin_expect(bytes != NULL && bytes->kind == HEY_BYTES && offset >= 0, 1)) {
    size_t total = hey_bytes_value_length(bytes);
    size_t off = (size_t)offset;
    if (__builtin_expect(off <= total && total - off >= 8u, 1)) {
      uint64_t v = hey_read_u64_le_unaligned(hey_bytes_value_data(bytes) + off);
      return (long)(int64_t)__builtin_bswap64(v);
    }
  }
  return hey_llvm_binary_read_slow(bytes, offset, 8u);
}

static long hey_bytes_parse_int_range_checked(const unsigned char *data, size_t len) {
  if (!data || len == 0) {
    hey_runtime_fail(HEY_FAILURE_CONVERSION, "parse_int found invalid integer text");
    return 0;
  }
  size_t i = 0;
  int negative = 0;
  if (data[0] == '-') {
    negative = 1;
    i = 1;
  }
  if (i >= len) {
    hey_runtime_fail(HEY_FAILURE_CONVERSION, "parse_int found invalid integer text");
    return 0;
  }
  long value = 0;
  int overflow = 0;
  for (; i < len; i++) {
    unsigned char ch = data[i];
    if (ch < '0' || ch > '9') {
      hey_runtime_fail(HEY_FAILURE_CONVERSION, "parse_int found invalid integer text");
      return 0;
    }
    int digit = (int)(ch - '0');
    if (!overflow) {
      if (value < (LONG_MIN + digit) / 10) overflow = 1;
      else value = value * 10 - digit;
    }
  }
  if (!negative && !overflow) {
    if (value == LONG_MIN) overflow = 1;
    else value = -value;
  }
  if (overflow) {
    hey_runtime_fail(HEY_FAILURE_CONVERSION, "parse_int found an integer outside the 64-bit range");
    return 0;
  }
  return value;
}

long hey_llvm_bytes_parse_int_slice_i64(HeyValue *bytes, long offset, long length) {
  HeyValue b = bytes ? *bytes : hey_nil();
  if (b.kind != HEY_BYTES) {
    hey_runtime_error("Bytes.parse_int_slice expects bytes, non-negative offset, and non-negative length");
    return 0;
  }
  size_t total = hey_bytes_value_length(&b);
  if (offset < 0 || length < 0 || (size_t)offset > total || (size_t)length > total - (size_t)offset) {
    hey_runtime_fail(HEY_FAILURE_INDEX, "Bytes.parse_int_slice slice out of bounds");
    return 0;
  }
  return hey_bytes_parse_int_range_checked(hey_bytes_value_data(&b) + (size_t)offset, (size_t)length);
}

long hey_llvm_bytes_parse_fixed_slice_i64(HeyValue *bytes, long offset, long length, long scale) {
  HeyValue b = bytes ? *bytes : hey_nil();
  if (b.kind != HEY_BYTES || scale < 0 || scale > 9) {
    hey_runtime_error("Bytes.parse_fixed_slice expects bytes, offset, length, and scale 0..9");
    return 0;
  }
  size_t total = hey_bytes_value_length(&b);
  if (offset < 0 || length < 0 || (size_t)offset > total || (size_t)length > total - (size_t)offset) {
    hey_runtime_fail(HEY_FAILURE_INDEX, "Bytes.parse_fixed_slice slice out of bounds");
    return 0;
  }
  const char *p = (const char *)(hey_bytes_value_data(&b) + (size_t)offset);
  const char *end = p + (size_t)length;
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
  unsigned long factor = 1;
  for (long i = 0; i < scale; i++) factor *= 10;
  unsigned long frac = 0;
  long digits = 0;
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
  return out;
}

HeyValue *hey_llvm_bytes_each_line_value(HeyValue *bytes, HeyValue *fn) {
  HeyValue b = bytes ? *bytes : hey_nil();
  if (b.kind != HEY_BYTES) {
    hey_runtime_error("Bytes.each_line expects bytes and a 2-argument function");
    return hey_llvm_nil_value();
  }
  if (!fn || fn->kind != HEY_CALLABLE || !fn->as.callable_value) {
    hey_rt_non_callable_error(fn);
    return hey_llvm_nil_value();
  }
  const unsigned char *data = hey_bytes_value_data(&b);
  size_t total = hey_bytes_value_length(&b);
  if (total == 0) return hey_llvm_nil_value();

  HeyCallable *def = fn->as.callable_value;
  long bound = hey_callable_bound_count(*fn);
  int fast_direct = (def->entry != NULL && def->binding == HEY_CALLABLE_BINDS_BY_POSITION &&
                     def->arity == 2 && bound == 0);
  HeyValue arg0 = hey_int(0);
  HeyValue arg1 = hey_int(0);
  HeyValue *argv[2] = {&arg0, &arg1};

  size_t start = 0;
  while (start < total) {
    if ((uintptr_t)__builtin_frame_address(0) < hey_unit_guard) hey_safepoint_slow(0);
    const unsigned char *hit = (const unsigned char *)memchr(data + start, '\n', total - start);
    size_t end_off = hit ? (size_t)(hit - data) : total;
    arg0.as.int_value = (long)start;
    arg1.as.int_value = (long)end_off;
    HeyValue *ignored = fast_direct ? def->entry(argv, 2) : hey_llvm_callable_invoke(fn, argv, 2);
    hey_llvm_release_value_ptr(ignored);
    if (!hit) break;
    start = end_off + 1u;
  }
  return hey_llvm_nil_value();
}

/* ---- v614a S4 & D1: IEEE-754 Bitcast, Hardware/Table CRC32C, BytesBuilder & Fast Binary Codec ---- */

long hey_llvm_float_to_bits_i64(double value) {
  uint64_t bits = 0;
  memcpy(&bits, &value, sizeof(bits));
  return (long)(int64_t)bits;
}

double hey_llvm_float_from_bits_f64(long bits) {
  uint64_t u = (uint64_t)(int64_t)bits;
  double out = 0.0;
  memcpy(&out, &u, sizeof(out));
  return out;
}

#if defined(__ARM_FEATURE_CRC32)
#include <arm_acle.h>
#else
static uint32_t hey_crc32c_table[256];
static pthread_once_t hey_crc32c_once = PTHREAD_ONCE_INIT;

static void hey_crc32c_init_table(void) {
  for (uint32_t i = 0; i < 256u; i++) {
    uint32_t c = i;
    for (int k = 0; k < 8; k++) {
      c = (c & 1u) ? ((c >> 1) ^ 0x82F63B78u) : (c >> 1);
    }
    hey_crc32c_table[i] = c;
  }
}
#endif

HEY_RT_INTERNAL uint32_t hey_crc32c_update(uint32_t crc, const unsigned char *data, size_t len) {
  if (!data || len == 0) return crc;
  uint32_t c = ~crc;
#if defined(__ARM_FEATURE_CRC32)
  size_t i = 0;
  while (i + 8 <= len) {
    uint64_t w = 0;
    memcpy(&w, data + i, 8);
    c = __crc32cd(c, w);
    i += 8;
  }
  while (i < len) {
    c = __crc32cb(c, data[i]);
    i++;
  }
#else
  pthread_once(&hey_crc32c_once, hey_crc32c_init_table);
  for (size_t i = 0; i < len; i++) {
    c = hey_crc32c_table[(c ^ data[i]) & 0xFFu] ^ (c >> 8);
  }
#endif
  return ~c;
}

long hey_llvm_crc32c_bytes_i64(HeyValue *bytes) {
  if (!bytes || bytes->kind != HEY_BYTES) {
    hey_runtime_error("Binary.crc32c expects bytes");
    return 0;
  }
  return (long)(uint64_t)hey_crc32c_update(0u, hey_bytes_value_data(bytes), hey_bytes_value_length(bytes));
}

typedef struct HeyBytesBuilder {
  unsigned char *buf;
  size_t len;
  size_t cap;
  int heap_owned;
  unsigned char inline_buf[512];
} HeyBytesBuilder;

static void hey_bb_init(HeyBytesBuilder *bb) {
  bb->buf = bb->inline_buf;
  bb->len = 0;
  bb->cap = sizeof(bb->inline_buf);
  bb->heap_owned = 0;
}

static void hey_bb_free(HeyBytesBuilder *bb) {
  if (bb->heap_owned && bb->buf) free(bb->buf);
  bb->buf = NULL;
  bb->len = 0;
  bb->cap = 0;
  bb->heap_owned = 0;
}

static void hey_bb_reserve(HeyBytesBuilder *bb, size_t extra) {
  if (bb->cap - bb->len >= extra) return;
  size_t needed = bb->len + extra;
  size_t next_cap = bb->cap * 2u;
  while (next_cap < needed) next_cap *= 2u;
  unsigned char *next = (unsigned char *)hey_xmalloc(next_cap);
  if (bb->len > 0) memcpy(next, bb->buf, bb->len);
  if (bb->heap_owned) free(bb->buf);
  bb->buf = next;
  bb->cap = next_cap;
  bb->heap_owned = 1;
}

static inline void hey_bb_put_u8(HeyBytesBuilder *bb, unsigned char b) {
  hey_bb_reserve(bb, 1);
  bb->buf[bb->len++] = b;
}

static inline void hey_bb_put_u64_be(HeyBytesBuilder *bb, uint64_t v) {
  hey_bb_reserve(bb, 8);
  unsigned char *p = bb->buf + bb->len;
  p[0] = (unsigned char)((v >> 56) & 0xFFu);
  p[1] = (unsigned char)((v >> 48) & 0xFFu);
  p[2] = (unsigned char)((v >> 40) & 0xFFu);
  p[3] = (unsigned char)((v >> 32) & 0xFFu);
  p[4] = (unsigned char)((v >> 24) & 0xFFu);
  p[5] = (unsigned char)((v >> 16) & 0xFFu);
  p[6] = (unsigned char)((v >> 8) & 0xFFu);
  p[7] = (unsigned char)(v & 0xFFu);
  bb->len += 8;
}

static inline void hey_bb_put_varint(HeyBytesBuilder *bb, size_t n) {
  hey_bb_reserve(bb, 10);
  unsigned char *p = bb->buf + bb->len;
  if (n == 0) {
    *p = 0;
    bb->len += 1;
    return;
  }
  while (n > 0) {
    unsigned char low = (unsigned char)(n & 0x7Fu);
    n >>= 7;
    *p++ = n > 0 ? (unsigned char)(low | 0x80u) : low;
  }
  bb->len = (size_t)(p - bb->buf);
}

static inline void hey_bb_put_slice(HeyBytesBuilder *bb, const void *src, size_t n) {
  if (n == 0) return;
  hey_bb_reserve(bb, n);
  memcpy(bb->buf + bb->len, src, n);
  bb->len += n;
}

static HeyValue hey_bb_finish_bytes(HeyBytesBuilder *bb) {
  HeyBytesBacking *backing = hey_bytes_backing_new_uninit(bb->len);
  if (bb->len > 0 && backing && backing->base) {
    memcpy(backing->base, bb->buf, bb->len);
  }
  size_t final_len = bb->len;
  hey_bb_free(bb);
  return hey_bytes_from_backing(backing, 0, final_len, 0);
}

typedef struct HeyCodecEncCtx {
  HeyBytesBuilder bb;
  int used_actor_ref;
  const char *err_code;
  char err_msg[160];
} HeyCodecEncCtx;

static int hey_codec_enc_value(HeyCodecEncCtx *ctx, const HeyValue *v) {
  if (!v || v->kind == HEY_NIL) {
    hey_bb_put_u8(&ctx->bb, 0u);
    return 1;
  }
  switch (v->kind) {
    case HEY_BOOL:
      hey_bb_put_u8(&ctx->bb, v->as.bool_value ? 2u : 1u);
      return 1;
    case HEY_INT:
      hey_bb_put_u8(&ctx->bb, 3u);
      hey_bb_put_u64_be(&ctx->bb, (uint64_t)(int64_t)v->as.int_value);
      return 1;
    case HEY_FLOAT: {
      double d = v->as.float_value;
      if (isnan(d) || isinf(d)) {
        ctx->err_code = "non_finite";
        snprintf(ctx->err_msg, sizeof(ctx->err_msg), "cannot serialize non-finite float (NaN/Inf) in v0");
        return 0;
      }
      uint64_t bits = 0;
      memcpy(&bits, &d, 8);
      hey_bb_put_u8(&ctx->bb, 4u);
      hey_bb_put_u64_be(&ctx->bb, bits);
      return 1;
    }
    case HEY_STRING: {
      const char *s = hey_string_value_data(v);
      size_t slen = hey_string_value_length(v);
      hey_bb_put_u8(&ctx->bb, 5u);
      hey_bb_put_varint(&ctx->bb, slen);
      hey_bb_put_slice(&ctx->bb, s, slen);
      return 1;
    }
    case HEY_BYTES:
      hey_bb_put_u8(&ctx->bb, 6u);
      hey_bb_put_varint(&ctx->bb, hey_bytes_value_length(v));
      hey_bb_put_slice(&ctx->bb, hey_bytes_value_data(v), hey_bytes_value_length(v));
      return 1;
    case HEY_ARRAY: {
      HeyJsonArray *arr = v->as.array_value;
      size_t count = arr ? arr->count : 0;
      hey_bb_put_u8(&ctx->bb, 7u);
      hey_bb_put_varint(&ctx->bb, count);
      if (count == 0) return 1;
      HeyArrayRepr repr = hey_json_array_repr(arr);
      if (repr == HEY_ARRAY_REPR_I64) {
        hey_bb_reserve(&ctx->bb, count * 9u);
        unsigned char *p = ctx->bb.buf + ctx->bb.len;
        const int64_t *items = arr->storage.i64_items;
        for (size_t i = 0; i < count; i++) {
          uint64_t u = (uint64_t)items[i];
          p[0] = 3u;
          p[1] = (unsigned char)((u >> 56) & 0xFFu);
          p[2] = (unsigned char)((u >> 48) & 0xFFu);
          p[3] = (unsigned char)((u >> 40) & 0xFFu);
          p[4] = (unsigned char)((u >> 32) & 0xFFu);
          p[5] = (unsigned char)((u >> 24) & 0xFFu);
          p[6] = (unsigned char)((u >> 16) & 0xFFu);
          p[7] = (unsigned char)((u >> 8) & 0xFFu);
          p[8] = (unsigned char)(u & 0xFFu);
          p += 9;
        }
        ctx->bb.len = (size_t)(p - ctx->bb.buf);
        return 1;
      }
      if (repr == HEY_ARRAY_REPR_F64) {
        const double *items = arr->storage.f64_items;
        for (size_t i = 0; i < count; i++) {
          double d = items[i];
          if (isnan(d) || isinf(d)) {
            ctx->err_code = "non_finite";
            snprintf(ctx->err_msg, sizeof(ctx->err_msg), "cannot serialize non-finite float (NaN/Inf) in v0");
            return 0;
          }
          uint64_t bits = 0;
          memcpy(&bits, &d, 8);
          hey_bb_put_u8(&ctx->bb, 4u);
          hey_bb_put_u64_be(&ctx->bb, bits);
        }
        return 1;
      }
      for (size_t i = 0; i < count; i++) {
        int rel = 0;
        HeyValue elem = hey_json_array_borrow_elem(arr, i, &rel);
        int ok = hey_codec_enc_value(ctx, &elem);
        if (rel) hey_value_release(elem);
        if (!ok) return 0;
      }
      return 1;
    }
    case HEY_JSON: {
      HeyJsonObject *obj = v->as.json_value;
      size_t live = 0;
      if (obj) {
        HEY_JSON_FOREACH_KV(k, val, obj) {
          (void)k; (void)val;
          live++;
        }
      }
      hey_bb_put_u8(&ctx->bb, 8u);
      hey_bb_put_varint(&ctx->bb, live);
      if (obj && live > 0) {
        HEY_JSON_FOREACH_KV(k, val, obj) {
          size_t klen = hey_json_key_length_at(obj, k__i);
          hey_bb_put_varint(&ctx->bb, klen);
          hey_bb_put_slice(&ctx->bb, k, klen);
          if (!hey_codec_enc_value(ctx, val)) return 0;
        }
      }
      return 1;
    }
    case HEY_ACTOR: {
      HeyDistActorWireRef ref;
      char *o_name = NULL, *o_host = NULL, *o_inc = NULL, *o_aname = NULL;
      if (v->as.actor_value && hey_rt_actor_ops && hey_rt_actor_ops->dist_export_wire_ref &&
          hey_rt_actor_ops->dist_export_wire_ref(v->as.actor_value, &ref, &o_name, &o_host, &o_inc, &o_aname)) {
        ctx->used_actor_ref = 1;
        hey_bb_put_u8(&ctx->bb, 9u);
        hey_bb_put_varint(&ctx->bb, ref.node_name_len);
        hey_bb_put_slice(&ctx->bb, ref.node_name, ref.node_name_len);
        hey_bb_put_varint(&ctx->bb, ref.node_host_len);
        hey_bb_put_slice(&ctx->bb, ref.node_host, ref.node_host_len);
        hey_bb_put_u64_be(&ctx->bb, (uint64_t)(int64_t)ref.node_port);
        hey_bb_put_varint(&ctx->bb, ref.node_incarnation_len);
        hey_bb_put_slice(&ctx->bb, ref.node_incarnation, ref.node_incarnation_len);
        hey_bb_put_u64_be(&ctx->bb, (uint64_t)(int64_t)ref.remote_pid);
        hey_bb_put_varint(&ctx->bb, ref.actor_name_len);
        hey_bb_put_slice(&ctx->bb, ref.actor_name, ref.actor_name_len);
        free(o_name); free(o_host); free(o_inc); free(o_aname);
        return 1;
      }
      free(o_name); free(o_host); free(o_inc); free(o_aname);
      ctx->err_code = "not_serializable";
      snprintf(ctx->err_msg, sizeof(ctx->err_msg), "cannot serialize value of kind actor");
      return 0;
    }
    default: {
      const char *tname = hey_type_name_borrowed(v);
      ctx->err_code = "not_serializable";
      snprintf(ctx->err_msg, sizeof(ctx->err_msg), "cannot serialize value of kind %s", tname ? tname : "unknown");
      return 0;
    }
  }
}

HeyValue *hey_llvm_codec_encode_value(HeyValue *value) {
  HeyCodecEncCtx ctx;
  hey_bb_init(&ctx.bb);
  ctx.used_actor_ref = 0;
  ctx.err_code = NULL;
  ctx.err_msg[0] = '\0';
  static const unsigned char hdr0[10] = {72, 69, 89, 68, 73, 83, 84, 0, 0, 0};
  hey_bb_put_slice(&ctx.bb, hdr0, 10);
  if (!hey_codec_enc_value(&ctx, value)) {
    hey_bb_free(&ctx.bb);
    return hey_llvm_box_value(hey_result_error_cstr(ctx.err_code, ctx.err_msg));
  }
  if (ctx.used_actor_ref) ctx.bb.buf[9] = 1u;
  return hey_llvm_box_value(hey_result_ok_take(hey_bb_finish_bytes(&ctx.bb)));
}

typedef struct HeyCodecDecCtx {
  const unsigned char *data;
  size_t blen;
  HeyBytesBacking *backing;
  size_t backing_off;
  size_t pos;
  int64_t budget;
  int64_t max_frame;
  int64_t max_depth;
  int64_t max_collection;
  int64_t max_string;
  int64_t max_bytes;
  unsigned char caps;
  const char *err_code;
  const char *err_msg;
} HeyCodecDecCtx;

static int hey_codec_dec_fail(HeyCodecDecCtx *c, const char *code, const char *msg) {
  c->err_code = code;
  c->err_msg = msg;
  return 0;
}

static int hey_codec_read_varint(HeyCodecDecCtx *c, size_t *out) {
  uint64_t result = 0;
  uint64_t mult = 1;
  int count = 0;
  for (;;) {
    if (c->pos >= c->blen) return hey_codec_dec_fail(c, "truncated", "truncated varint");
    if (count >= 5) return hey_codec_dec_fail(c, "overflow", "varint exceeds 5-byte ceiling");
    unsigned char byte = c->data[c->pos++];
    count++;
    result += (uint64_t)(byte & 0x7Fu) * mult;
    mult *= 128ULL;
    if (c->max_frame < 0 || result > (uint64_t)c->max_frame) {
      return hey_codec_dec_fail(c, "overflow", "varint value exceeds cap");
    }
    if (byte < 128u) {
      *out = (size_t)result;
      return 1;
    }
  }
}

static uint64_t hey_codec_read_u64_be(const unsigned char *p) {
  return ((uint64_t)p[0] << 56) | ((uint64_t)p[1] << 48) |
         ((uint64_t)p[2] << 40) | ((uint64_t)p[3] << 32) |
         ((uint64_t)p[4] << 24) | ((uint64_t)p[5] << 16) |
         ((uint64_t)p[6] << 8)  | (uint64_t)p[7];
}

static int hey_codec_read_utf8_slice(HeyCodecDecCtx *c, const char **ptr_out, size_t *len_out) {
  size_t n = 0;
  if (!hey_codec_read_varint(c, &n)) return 0;
  if ((int64_t)n > c->max_string) return hey_codec_dec_fail(c, "limit_length", "string exceeds max_string");
  if (n > c->blen - c->pos) return hey_codec_dec_fail(c, "truncated", "string body truncated");
  if (c->budget < (int64_t)n) return hey_codec_dec_fail(c, "limit_alloc", "allocation budget exceeded (string)");
  c->budget -= (int64_t)n;
  const unsigned char *raw = c->data + c->pos;
  if (!hey_bytes_are_utf8(raw, n)) return hey_codec_dec_fail(c, "bad_utf8", "string is not valid UTF-8");
  c->pos += n;
  *ptr_out = (const char *)raw;
  *len_out = n;
  return 1;
}

static int hey_codec_dec_value(HeyCodecDecCtx *c, int64_t depth, HeyValue *out) {
  c->budget -= 1;
  if (c->budget < 0) return hey_codec_dec_fail(c, "limit_alloc", "allocation budget exceeded");
  if (c->pos >= c->blen) return hey_codec_dec_fail(c, "truncated", "expected a tag but frame ended");
  unsigned char tag = c->data[c->pos++];
  switch (tag) {
    case 0u: *out = hey_nil(); return 1;
    case 1u: *out = hey_bool(0); return 1;
    case 2u: *out = hey_bool(1); return 1;
    case 3u: {
      if (c->blen - c->pos < 8) return hey_codec_dec_fail(c, "truncated", "truncated int64");
      int64_t iv = (int64_t)hey_codec_read_u64_be(c->data + c->pos);
      c->pos += 8;
      *out = hey_i64_to_value(iv);
      return 1;
    }
    case 4u: {
      if (c->blen - c->pos < 8) return hey_codec_dec_fail(c, "truncated", "truncated float64");
      uint64_t bits = hey_codec_read_u64_be(c->data + c->pos);
      c->pos += 8;
      if (((bits >> 52) & 0x7FFULL) == 0x7FFULL) {
        return hey_codec_dec_fail(c, "non_finite", "decoded float is non-finite");
      }
      double fv = 0.0;
      memcpy(&fv, &bits, 8);
      *out = hey_float(fv);
      return 1;
    }
    case 5u: {
      const char *sp = NULL;
      size_t slen = 0;
      if (!hey_codec_read_utf8_slice(c, &sp, &slen)) return 0;
      *out = hey_string_from_range(sp, slen);
      return 1;
    }
    case 6u: {
      size_t n = 0;
      if (!hey_codec_read_varint(c, &n)) return 0;
      if ((int64_t)n > c->max_bytes) return hey_codec_dec_fail(c, "limit_length", "bytes exceeds max_bytes");
      if (n > c->blen - c->pos) return hey_codec_dec_fail(c, "truncated", "bytes body truncated");
      if (c->budget < (int64_t)n) return hey_codec_dec_fail(c, "limit_alloc", "allocation budget exceeded (bytes)");
      c->budget -= (int64_t)n;
      size_t start = c->pos;
      c->pos += n;
      if (c->backing) {
        *out = hey_bytes_from_backing(c->backing, c->backing_off + start, n, 1);
      } else {
        HeyBytesBacking *bk = hey_bytes_backing_new_owned(c->data + start, n);
        *out = hey_bytes_from_backing(bk, 0, n, 0);
      }
      return 1;
    }
    case 7u: {
      if (depth + 1 > c->max_depth) return hey_codec_dec_fail(c, "limit_depth", "nesting exceeds max_depth");
      size_t count = 0;
      if (!hey_codec_read_varint(c, &count)) return 0;
      if ((int64_t)count > c->max_collection) return hey_codec_dec_fail(c, "limit_length", "array exceeds max_collection");
      if ((int64_t)count > c->budget) return hey_codec_dec_fail(c, "limit_alloc", "array element count exceeds allocation budget");
      HeyJsonArray *arr = hey_json_array_new();
      for (size_t i = 0; i < count; i++) {
        HeyValue elem = hey_nil();
        if (!hey_codec_dec_value(c, depth + 1, &elem)) {
          hey_json_array_release(arr);
          return 0;
        }
        hey_json_array_append_take(arr, elem);
      }
      *out = hey_json_array_value_take(arr);
      return 1;
    }
    case 8u: {
      if (depth + 1 > c->max_depth) return hey_codec_dec_fail(c, "limit_depth", "nesting exceeds max_depth");
      size_t count = 0;
      if (!hey_codec_read_varint(c, &count)) return 0;
      if ((int64_t)count > c->max_collection) return hey_codec_dec_fail(c, "limit_length", "object exceeds max_collection");
      if ((int64_t)count > c->budget) return hey_codec_dec_fail(c, "limit_alloc", "object pair count exceeds allocation budget");
      HeyJsonObject *obj = hey_json_object_new();
      if (count > 0 && count <= 65536u) hey_json_object_reserve(obj, count);
      for (size_t i = 0; i < count; i++) {
        const char *kp = NULL;
        size_t klen = 0;
        if (!hey_codec_read_utf8_slice(c, &kp, &klen)) {
          hey_json_object_release(obj);
          return 0;
        }
        HeyValue val = hey_nil();
        if (!hey_codec_dec_value(c, depth + 1, &val)) {
          hey_json_object_release(obj);
          return 0;
        }
        hey_json_object_set_take_sds(obj, hey_sds_new(kp, klen), val);
      }
      *out = hey_json_value_take(obj);
      return 1;
    }
    case 9u: {
      if ((c->caps & 1u) == 0u) return hey_codec_dec_fail(c, "unknown_tag", "unknown value tag 9");
      HeyDistActorWireRef ref;
      memset(&ref, 0, sizeof(ref));
      if (!hey_codec_read_utf8_slice(c, &ref.node_name, &ref.node_name_len)) return 0;
      if (!hey_codec_read_utf8_slice(c, &ref.node_host, &ref.node_host_len)) return 0;
      if (c->blen - c->pos < 8) return hey_codec_dec_fail(c, "truncated", "truncated actor_ref port");
      ref.node_port = (long)(int64_t)hey_codec_read_u64_be(c->data + c->pos);
      c->pos += 8;
      if (!hey_codec_read_utf8_slice(c, &ref.node_incarnation, &ref.node_incarnation_len)) return 0;
      if (c->blen - c->pos < 8) return hey_codec_dec_fail(c, "truncated", "truncated actor_ref pid");
      ref.remote_pid = (long)(int64_t)hey_codec_read_u64_be(c->data + c->pos);
      c->pos += 8;
      if (!hey_codec_read_utf8_slice(c, &ref.actor_name, &ref.actor_name_len)) return 0;
      if (hey_rt_actor_ops && hey_rt_actor_ops->dist_import_wire_ref) {
        *out = hey_rt_actor_ops->dist_import_wire_ref(&ref);
        return 1;
      }
      return hey_codec_dec_fail(c, "unsupported_actor_ref", "actor runtime not initialized");
    }
    default:
      return hey_codec_dec_fail(c, "unknown_tag", "unknown value tag");
  }
}

static int64_t hey_codec_limit_field(HeyJsonObject *lim, const char *key, int64_t fallback) {
  if (!lim) return fallback;
  HeyValue *v = hey_json_find_value(lim, key);
  if (!v) return fallback;
  int64_t out = fallback;
  if (hey_mi_fits_i64(v, &out)) return out;
  return fallback;
}

HeyValue *hey_llvm_codec_decode_value(HeyValue *buf, HeyValue *limits) {
  if (!buf || buf->kind != HEY_BYTES) {
    return hey_llvm_box_value(hey_result_error_cstr("bad_input", "decode expects a bytes value"));
  }
  HeyJsonObject *lim_obj = (limits && limits->kind == HEY_JSON) ? limits->as.json_value : NULL;
  HeyCodecDecCtx c;
  memset(&c, 0, sizeof(c));
  c.data = hey_bytes_value_data(buf);
  c.blen = hey_bytes_value_length(buf);
  c.backing = hey_bytes_value_backing(buf);
  if (c.backing && c.backing->base && c.data) {
    c.backing_off = (size_t)(c.data - c.backing->base);
  }
  c.max_frame = hey_codec_limit_field(lim_obj, "max_frame", 16777216);
  c.max_depth = hey_codec_limit_field(lim_obj, "max_depth", 64);
  c.max_collection = hey_codec_limit_field(lim_obj, "max_collection", 1048576);
  c.max_string = hey_codec_limit_field(lim_obj, "max_string", 16777216);
  c.max_bytes = hey_codec_limit_field(lim_obj, "max_bytes", 16777216);
  c.budget = hey_codec_limit_field(lim_obj, "max_alloc", 33554432);

  if (c.max_frame < 0 || (int64_t)c.blen > c.max_frame) {
    return hey_llvm_box_value(hey_result_error_cstr("limit_frame", "frame exceeds max_frame"));
  }
  if (c.blen < 10) {
    return hey_llvm_box_value(hey_result_error_cstr("truncated", "frame shorter than header"));
  }
  static const unsigned char magic[7] = {72, 69, 89, 68, 73, 83, 84};
  if (memcmp(c.data, magic, 7) != 0) {
    return hey_llvm_box_value(hey_result_error_cstr("bad_magic", "bad frame magic"));
  }
  if (c.data[7] != 0u) {
    return hey_llvm_box_value(hey_result_error_cstr("bad_version", "unsupported format version"));
  }
  if (c.data[8] != 0u) {
    return hey_llvm_box_value(hey_result_error_cstr("bad_version", "unsupported value-format"));
  }
  if ((c.data[9] & ~1u) != 0u) {
    return hey_llvm_box_value(hey_result_error_cstr("bad_version", "unsupported capabilities"));
  }
  c.caps = c.data[9];
  c.pos = 10;

  HeyValue decoded = hey_nil();
  if (!hey_codec_dec_value(&c, 0, &decoded)) {
    return hey_llvm_box_value(hey_result_error_cstr(c.err_code, c.err_msg));
  }
  if (c.pos != c.blen) {
    hey_value_release(decoded);
    return hey_llvm_box_value(hey_result_error_cstr("trailing_bytes", "unconsumed bytes after value"));
  }
  return hey_llvm_box_value(hey_result_ok_take(decoded));
}

