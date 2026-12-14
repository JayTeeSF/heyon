// SPDX-License-Identifier: Apache-2.0
#include "jyt_rt_internal.h"

/* Tagged, borrowing interfaces for the declared bytes arity alternatives.
 * The language builtins consume values, so clone payload ownership, never the
 * caller's box. Even a bytes pass-through returns a separate owned carrier.
 * The semantic owner validates types/encodings and supplies the unary behavior. */
JytValue *jyt_llvm_bytes_value(JytValue *value) {
  return jyt_llvm_box_value(jyt_bytes_builtin(value ? jyt_value_clone(*value) : jyt_nil()));
}

JytValue *jyt_llvm_bytes_encoding_value(JytValue *value, JytValue *encoding) {
  JytValue input = value ? jyt_value_clone(*value) : jyt_nil();
  JytValue codec = encoding ? jyt_value_clone(*encoding) : jyt_nil();
  return jyt_llvm_box_value(jyt_bytes_builtin2(input, codec));
}

/* A Bytes literal: its immortal static hex digits, decoded into an owned Bytes value. */
JytValue *jyt_llvm_bytes_from_hex_static(const char *hex) {
  return jyt_llvm_box_value(jyt_bytes_from_hex_cstr(hex));
}

JytValue *jyt_llvm_slice_boxed_value(JytValue *value, JytValue *start, JytValue *count) {
  if (value && start && count && start->kind == JYT_INT && count->kind == JYT_INT &&
      start->as.int_value >= 0 && count->as.int_value >= 0 &&
      (value->kind == JYT_STRING || value->kind == JYT_BYTES)) {
    return jyt_llvm_slice_value(value, start->as.int_value, count->as.int_value);
  }
  return jyt_llvm_box_value(jyt_slice_builtin(value ? jyt_value_clone(*value) : jyt_nil(),
                                            start ? jyt_value_clone(*start) : jyt_nil(),
                                            count ? jyt_value_clone(*count) : jyt_nil()));
}

JytValue *jyt_llvm_slice_value(JytValue *value, long start, long count) {
  if (!value) return jyt_llvm_box_value(jyt_nil());
  if (value->kind == JYT_STRING && start >= 0 && count >= 0) {
    JytStr val_s = jyt_value_to_heystr_borrowed(value);
    JytStr piece = jyt_str_slice(&val_s, (size_t)start, (size_t)count);
    return jyt_llvm_box_value(jyt_string_from_str_owned(jyt_str_to_owned(&piece)));
  }
  /* A Bytes slice is a view, made here straight from the borrowed source with one retain of its backing. The
   * general path below clones the source first (a retain), views the clone (a second retain) and drops the
   * clone (a release): three atomic updates of one reference count per slice, and when several workers
   * slice one shared file mapping, every one of them is a cache line they fight over. The clipping is
   * jyt_slice_builtin's and jyt_bytes_view's. */
  if (value->kind == JYT_BYTES && start >= 0 && count >= 0) {
    size_t total = jyt_bytes_value_length(value);
    size_t offset = (size_t)start;
    size_t length = (size_t)count;
    if (offset > total) offset = total;
    if (length > total - offset) length = total - offset;
    JytBytesBacking *backing = jyt_bytes_value_backing(value);
    unsigned char *bdata = jyt_bytes_value_data(value);
    size_t backing_offset = 0;
    if (backing && backing->base && bdata)
      backing_offset = (size_t)(bdata - backing->base);
    return jyt_llvm_box_value(jyt_bytes_from_backing(backing, backing_offset + offset, length, 1));
  }
  return jyt_llvm_box_value(jyt_slice_builtin(jyt_value_clone(*value), jyt_int(start), jyt_int(count)));
}

/* jyt_llvm_sha256_text_boxed_string lives in pal_crypto.c (rt_tls_crypto). */

/* The canonical constructors borrow their actual tagged operands and return
 * one owned length-bearing String carrier. The consuming semantic owners keep
 * all validation/encoding diagnostics; the LLVM boundary must not render tags
 * or rematerialize a decoded String through a C string. */
static JytValue jyt_llvm_text_borrowed_result(JytValue *value, JytValue *encoding, int encoded) {
  JytValue input = value ? jyt_value_clone(*value) : jyt_nil();
  if (encoded) {
    JytValue label = encoding ? jyt_value_clone(*encoding) : jyt_nil();
    return jyt_text_builtin2(input, label);
  }
  return jyt_text_builtin(input);
}

JytValue *jyt_llvm_text_boxed_value(JytValue *value) {
  return jyt_llvm_box_value(jyt_llvm_text_borrowed_result(value, NULL, 0));
}

JytValue *jyt_llvm_text_encoding_boxed_value(JytValue *value, JytValue *encoding) {
  return jyt_llvm_box_value(jyt_llvm_text_borrowed_result(value, encoding, 1));
}

__attribute__((noinline, cold))
static long jyt_llvm_byte_at_value_slow(JytValue *value, long index) {
  if (!value || value->kind != JYT_BYTES) {
    jyt_runtime_error("Bytes.at expects bytes");
    return 0;
  }
  char message[128];
  snprintf(message, sizeof(message), "index %ld is %s a Bytes of %zu", index,
           index < 0 ? "before the start of" : "past the end of", jyt_bytes_value_length(value));
  jyt_runtime_fail(JYT_FAILURE_INDEX, message);
  return 0;
}

long jyt_llvm_byte_at_value_i64(JytValue *value, long index) {
  if (__builtin_expect(value != NULL && value->kind == JYT_BYTES &&
                       (uint64_t)index < (uint64_t)jyt_bytes_value_length(value), 1)) {
    return (long)jyt_bytes_value_data(value)[(size_t)index];
  }
  return jyt_llvm_byte_at_value_slow(value, index);
}

/* jyt_llvm_actors_value, jyt_llvm_scheduler_info_value, jyt_llvm_actor_pid_i64 live in jyt_rt_actors.c (rt_actors_jobs). */


/* ---- Zero-copy Bytes scanning & parsing (`[000.105]`) ---- */

long jyt_llvm_bytes_slice_equals_i64(JytValue *bytes, long offset, JytValue *other) {
  JytValue b1 = bytes ? *bytes : jyt_nil();
  JytValue b2 = other ? *other : jyt_nil();
  if (b1.kind != JYT_BYTES || b2.kind != JYT_BYTES) {
    jyt_runtime_error("Bytes.slice_equals? expects bytes, integer offset, and bytes");
    return 0;
  }
  if (offset < 0) return 0;
  size_t off = (size_t)offset;
  size_t len1 = jyt_bytes_value_length(&b1);
  size_t len2 = jyt_bytes_value_length(&b2);
  if (off > len1 || len2 > len1 - off) return 0;
  if (len2 == 0) return 1;
  return memcmp(jyt_bytes_value_data(&b1) + off, jyt_bytes_value_data(&b2), len2) == 0 ? 1 : 0;
}

__attribute__((noinline, cold))
static long jyt_llvm_bytes_find_byte_slow(void) {
  jyt_runtime_error("find_byte expects bytes, a byte value, and non-negative bounds");
  return -1;
}

long jyt_llvm_bytes_find_byte_i64(JytValue *bytes, long byte_val, long start) {
  if (__builtin_expect(!bytes || bytes->kind != JYT_BYTES ||
                       (uint64_t)byte_val > 255u || start < 0, 0)) {
    return jyt_llvm_bytes_find_byte_slow();
  }
  size_t n = jyt_bytes_value_length(bytes);
  size_t s = (size_t)start;
  if (__builtin_expect(s >= n, 0)) return -1;
  const unsigned char *data = jyt_bytes_value_data(bytes);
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

static inline uint64_t jyt_wyhash_mix(uint64_t a, uint64_t b) {
#if defined(__SIZEOF_INT128__)
  __uint128_t r = (__uint128_t)a * (__uint128_t)b;
  return (uint64_t)r ^ (uint64_t)(r >> 64);
#else
  uint64_t x = a ^ b;
  x ^= x >> 30;
  x *= 0xbf58476d1ce4e5b9ULL;
  x ^= x >> 27;
  x *= 0x94d049bb133111ebULL;
  return x ^ (x >> 31);
#endif
}

static inline uint64_t jyt_read_u64_le_unaligned(const unsigned char *p) {
  uint64_t v = 0u;
  memcpy(&v, p, 8u);
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
  v = __builtin_bswap64(v);
#endif
  return v;
}

static inline uint32_t jyt_read_u32_le_unaligned(const unsigned char *p) {
  uint32_t v = 0u;
  memcpy(&v, p, 4u);
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
  v = __builtin_bswap32(v);
#endif
  return v;
}

static inline uint16_t jyt_read_u16_le_unaligned(const unsigned char *p) {
  uint16_t v = 0u;
  memcpy(&v, p, 2u);
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
  v = __builtin_bswap16(v);
#endif
  return v;
}

__attribute__((noinline, cold))
static long jyt_llvm_bytes_hash_slice_slow(JytValue *bytes) {
  if (!bytes || bytes->kind != JYT_BYTES) {
    jyt_runtime_error("Bytes.hash_slice expects bytes, non-negative start, and non-negative length");
    return 0;
  }
  jyt_runtime_fail(JYT_FAILURE_INDEX, "Bytes.hash_slice slice out of bounds");
  return 0;
}

long jyt_llvm_bytes_hash_slice_i64(JytValue *bytes, long start, long length) {
  if (__builtin_expect(!bytes || bytes->kind != JYT_BYTES || start < 0 || length < 0, 0)) {
    return jyt_llvm_bytes_hash_slice_slow(bytes);
  }
  size_t total = jyt_bytes_value_length(bytes);
  size_t off = (size_t)start;
  size_t len = (size_t)length;
  if (__builtin_expect(off > total || len > total - off, 0)) {
    return jyt_llvm_bytes_hash_slice_slow(bytes);
  }
  const unsigned char *p = jyt_bytes_value_data(bytes) + off;
  const uint64_t s0 = 0xa0761d6478bd642fULL;
  const uint64_t s1 = 0xe7037ed1a0b428dbULL;
  const uint64_t s2 = 0x8ebc6af09c88c6e3ULL;
  uint64_t seed = s0 ^ jyt_wyhash_mix((uint64_t)len, s1);
  uint64_t a = 0u, b = 0u;
  if (len <= 16u) {
    if (len >= 4u) {
      a = ((uint64_t)jyt_read_u32_le_unaligned(p) << 32) | jyt_read_u32_le_unaligned(p + ((len >> 3) << 2));
      b = ((uint64_t)jyt_read_u32_le_unaligned(p + len - 4u) << 32) | jyt_read_u32_le_unaligned(p + len - 4u - ((len >> 3) << 2));
    } else if (len > 0u) {
      a = ((uint64_t)p[0] << 16) | ((uint64_t)p[len >> 1] << 8) | (uint64_t)p[len - 1u];
      b = 0u;
    }
  } else {
    size_t i = len;
    const unsigned char *cur = p;
    while (i > 16u) {
      seed = jyt_wyhash_mix(jyt_read_u64_le_unaligned(cur) ^ s1, jyt_read_u64_le_unaligned(cur + 8u) ^ seed);
      cur += 16u;
      i -= 16u;
    }
    a = jyt_read_u64_le_unaligned(p + len - 16u);
    b = jyt_read_u64_le_unaligned(p + len - 8u);
  }
  uint64_t h = jyt_wyhash_mix(s1 ^ (uint64_t)len, jyt_wyhash_mix(a ^ s1, b ^ seed) ^ s2);
  return (long)(int64_t)h;
}

__attribute__((noinline, cold))
static long jyt_llvm_bytes_equals_slice_slow(JytValue *a, JytValue *b) {
  if (!a || a->kind != JYT_BYTES || !b || b->kind != JYT_BYTES) {
    jyt_runtime_error("Bytes.equals_slice expects two Bytes values and non-negative offsets and length");
    return 0;
  }
  jyt_runtime_fail(JYT_FAILURE_INDEX, "Bytes.equals_slice slice out of bounds");
  return 0;
}

long jyt_llvm_bytes_equals_slice_i64(JytValue *a, long a_off, JytValue *b, long b_off, long length) {
  if (__builtin_expect(!a || a->kind != JYT_BYTES || !b || b->kind != JYT_BYTES ||
                       a_off < 0 || b_off < 0 || length < 0, 0)) {
    return jyt_llvm_bytes_equals_slice_slow(a, b);
  }
  size_t la = jyt_bytes_value_length(a);
  size_t lb = jyt_bytes_value_length(b);
  size_t oa = (size_t)a_off;
  size_t ob = (size_t)b_off;
  size_t n = (size_t)length;
  if (__builtin_expect(oa > la || n > la - oa || ob > lb || n > lb - ob, 0)) {
    return jyt_llvm_bytes_equals_slice_slow(a, b);
  }
  if (n == 0u) return 1;
  return memcmp(jyt_bytes_value_data(a) + oa, jyt_bytes_value_data(b) + ob, n) == 0 ? 1 : 0;
}

__attribute__((noinline, cold))
static long jyt_llvm_binary_read_slow(JytValue *bytes, long offset, size_t width) {
  if (!bytes || bytes->kind != JYT_BYTES) {
    jyt_runtime_error("Bytes.at expects bytes");
    return 0;
  }
  size_t total = jyt_bytes_value_length(bytes);
  long bad_idx = offset < 0 ? offset : (long)(offset + (long)width - 1L);
  if (offset >= 0 && (size_t)offset >= total) bad_idx = offset;
  char message[128];
  snprintf(message, sizeof(message), "index %ld is %s a Bytes of %zu", bad_idx,
           bad_idx < 0 ? "before the start of" : "past the end of", total);
  jyt_runtime_fail(JYT_FAILURE_INDEX, message);
  return 0;
}

long jyt_llvm_binary_read_u16_le_i64(JytValue *bytes, long offset) {
  if (__builtin_expect(bytes != NULL && bytes->kind == JYT_BYTES && offset >= 0, 1)) {
    size_t total = jyt_bytes_value_length(bytes);
    size_t off = (size_t)offset;
    if (__builtin_expect(off <= total && total - off >= 2u, 1)) {
      return (long)jyt_read_u16_le_unaligned(jyt_bytes_value_data(bytes) + off);
    }
  }
  return jyt_llvm_binary_read_slow(bytes, offset, 2u);
}

long jyt_llvm_binary_read_u16_be_i64(JytValue *bytes, long offset) {
  if (__builtin_expect(bytes != NULL && bytes->kind == JYT_BYTES && offset >= 0, 1)) {
    size_t total = jyt_bytes_value_length(bytes);
    size_t off = (size_t)offset;
    if (__builtin_expect(off <= total && total - off >= 2u, 1)) {
      uint16_t v = jyt_read_u16_le_unaligned(jyt_bytes_value_data(bytes) + off);
      return (long)__builtin_bswap16(v);
    }
  }
  return jyt_llvm_binary_read_slow(bytes, offset, 2u);
}

long jyt_llvm_binary_read_u32_le_i64(JytValue *bytes, long offset) {
  if (__builtin_expect(bytes != NULL && bytes->kind == JYT_BYTES && offset >= 0, 1)) {
    size_t total = jyt_bytes_value_length(bytes);
    size_t off = (size_t)offset;
    if (__builtin_expect(off <= total && total - off >= 4u, 1)) {
      return (long)(uint64_t)jyt_read_u32_le_unaligned(jyt_bytes_value_data(bytes) + off);
    }
  }
  return jyt_llvm_binary_read_slow(bytes, offset, 4u);
}

long jyt_llvm_binary_read_u32_be_i64(JytValue *bytes, long offset) {
  if (__builtin_expect(bytes != NULL && bytes->kind == JYT_BYTES && offset >= 0, 1)) {
    size_t total = jyt_bytes_value_length(bytes);
    size_t off = (size_t)offset;
    if (__builtin_expect(off <= total && total - off >= 4u, 1)) {
      uint32_t v = jyt_read_u32_le_unaligned(jyt_bytes_value_data(bytes) + off);
      return (long)(uint64_t)__builtin_bswap32(v);
    }
  }
  return jyt_llvm_binary_read_slow(bytes, offset, 4u);
}

long jyt_llvm_binary_read_i64_le_i64(JytValue *bytes, long offset) {
  if (__builtin_expect(bytes != NULL && bytes->kind == JYT_BYTES && offset >= 0, 1)) {
    size_t total = jyt_bytes_value_length(bytes);
    size_t off = (size_t)offset;
    if (__builtin_expect(off <= total && total - off >= 8u, 1)) {
      return (long)(int64_t)jyt_read_u64_le_unaligned(jyt_bytes_value_data(bytes) + off);
    }
  }
  return jyt_llvm_binary_read_slow(bytes, offset, 8u);
}

long jyt_llvm_binary_read_i64_be_i64(JytValue *bytes, long offset) {
  if (__builtin_expect(bytes != NULL && bytes->kind == JYT_BYTES && offset >= 0, 1)) {
    size_t total = jyt_bytes_value_length(bytes);
    size_t off = (size_t)offset;
    if (__builtin_expect(off <= total && total - off >= 8u, 1)) {
      uint64_t v = jyt_read_u64_le_unaligned(jyt_bytes_value_data(bytes) + off);
      return (long)(int64_t)__builtin_bswap64(v);
    }
  }
  return jyt_llvm_binary_read_slow(bytes, offset, 8u);
}

long jyt_llvm_bits_ctz64_i64(long x) {
  uint64_t u = (uint64_t)(int64_t)x;
  return u == 0u ? 64L : (long)__builtin_ctzll(u);
}

long jyt_llvm_bits_clz64_i64(long x) {
  uint64_t u = (uint64_t)(int64_t)x;
  return u == 0u ? 64L : (long)__builtin_clzll(u);
}

long jyt_llvm_bits_popcount64_i64(long x) {
  uint64_t u = (uint64_t)(int64_t)x;
  return (long)__builtin_popcountll(u);
}

long jyt_llvm_bits_bswap64_i64(long x) {
  uint64_t u = (uint64_t)(int64_t)x;
  return (long)(int64_t)__builtin_bswap64(u);
}

static long jyt_bytes_parse_int_range_checked(const unsigned char *data, size_t len) {
  if (!data || len == 0) {
    jyt_runtime_fail(JYT_FAILURE_CONVERSION, "parse_int found invalid integer text");
    return 0;
  }
  size_t i = 0;
  int negative = 0;
  if (data[0] == '-') {
    negative = 1;
    i = 1;
  }
  if (i >= len) {
    jyt_runtime_fail(JYT_FAILURE_CONVERSION, "parse_int found invalid integer text");
    return 0;
  }
  long value = 0;
  int overflow = 0;
  for (; i < len; i++) {
    unsigned char ch = data[i];
    if (ch < '0' || ch > '9') {
      jyt_runtime_fail(JYT_FAILURE_CONVERSION, "parse_int found invalid integer text");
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
    jyt_runtime_fail(JYT_FAILURE_CONVERSION, "parse_int found an integer outside the 64-bit range");
    return 0;
  }
  return value;
}

long jyt_llvm_bytes_parse_int_slice_i64(JytValue *bytes, long offset, long length) {
  JytValue b = bytes ? *bytes : jyt_nil();
  if (b.kind != JYT_BYTES) {
    jyt_runtime_error("Bytes.parse_int_slice expects bytes, non-negative offset, and non-negative length");
    return 0;
  }
  size_t total = jyt_bytes_value_length(&b);
  if (offset < 0 || length < 0 || (size_t)offset > total || (size_t)length > total - (size_t)offset) {
    jyt_runtime_fail(JYT_FAILURE_INDEX, "Bytes.parse_int_slice slice out of bounds");
    return 0;
  }
  return jyt_bytes_parse_int_range_checked(jyt_bytes_value_data(&b) + (size_t)offset, (size_t)length);
}

long jyt_llvm_bytes_parse_fixed_slice_i64(JytValue *bytes, long offset, long length, long scale) {
  JytValue b = bytes ? *bytes : jyt_nil();
  if (b.kind != JYT_BYTES || scale < 0 || scale > 9) {
    jyt_runtime_error("Bytes.parse_fixed_slice expects bytes, offset, length, and scale 0..9");
    return 0;
  }
  size_t total = jyt_bytes_value_length(&b);
  if (offset < 0 || length < 0 || (size_t)offset > total || (size_t)length > total - (size_t)offset) {
    jyt_runtime_fail(JYT_FAILURE_INDEX, "Bytes.parse_fixed_slice slice out of bounds");
    return 0;
  }
  const char *p = (const char *)(jyt_bytes_value_data(&b) + (size_t)offset);
  const char *end = p + (size_t)length;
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
  int fits = whole_fits && jyt_fixed_compose(whole, factor, frac, negative, &out);
  if (excess) jyt_runtime_error("parse_fixed has too many fractional digits for scale");
  if (invalid) jyt_runtime_fail(JYT_FAILURE_CONVERSION, "parse_fixed found invalid fixed-point text");
  if (!fits && !excess && !invalid) jyt_runtime_fail(JYT_FAILURE_CONVERSION, "parse_fixed found a value outside the 64-bit range");
  return out;
}

JytValue *jyt_llvm_bytes_each_line_value(JytValue *bytes, JytValue *fn) {
  JytValue b = bytes ? *bytes : jyt_nil();
  if (b.kind != JYT_BYTES) {
    jyt_runtime_error("Bytes.each_line expects bytes and a 2-argument function");
    return jyt_llvm_nil_value();
  }
  if (!fn || fn->kind != JYT_CALLABLE || !fn->as.callable_value) {
    jyt_rt_non_callable_error(fn);
    return jyt_llvm_nil_value();
  }
  const unsigned char *data = jyt_bytes_value_data(&b);
  size_t total = jyt_bytes_value_length(&b);
  if (total == 0) return jyt_llvm_nil_value();

  JytCallable *def = fn->as.callable_value;
  long bound = jyt_callable_bound_count(*fn);
  int fast_direct = (def->entry != NULL && def->binding == JYT_CALLABLE_BINDS_BY_POSITION &&
                     def->arity == 2 && bound == 0);
  JytValue arg0 = jyt_int(0);
  JytValue arg1 = jyt_int(0);
  JytValue *argv[2] = {&arg0, &arg1};

  size_t start = 0;
  while (start < total) {
    if ((uintptr_t)__builtin_frame_address(0) < jyt_unit_guard) jyt_safepoint_slow(0);
    const unsigned char *hit = (const unsigned char *)memchr(data + start, '\n', total - start);
    size_t end_off = hit ? (size_t)(hit - data) : total;
    arg0.as.int_value = (long)start;
    arg1.as.int_value = (long)end_off;
    JytValue *ignored = fast_direct ? def->entry(argv, 2) : jyt_llvm_callable_invoke(fn, argv, 2);
    jyt_llvm_release_value_ptr(ignored);
    if (!hit) break;
    start = end_off + 1u;
  }
  return jyt_llvm_nil_value();
}

/* ---- v614a S4 & D1: IEEE-754 Bitcast, Hardware/Table CRC32C, BytesBuilder & Fast Binary Codec ---- */

long jyt_llvm_float_to_bits_i64(double value) {
  uint64_t bits = 0;
  memcpy(&bits, &value, sizeof(bits));
  return (long)(int64_t)bits;
}

double jyt_llvm_float_from_bits_f64(long bits) {
  uint64_t u = (uint64_t)(int64_t)bits;
  double out = 0.0;
  memcpy(&out, &u, sizeof(out));
  return out;
}

#if defined(__ARM_FEATURE_CRC32)
#include <arm_acle.h>
#else
static uint32_t jyt_crc32c_table[256];
static pthread_once_t jyt_crc32c_once = PTHREAD_ONCE_INIT;

static void jyt_crc32c_init_table(void) {
  for (uint32_t i = 0; i < 256u; i++) {
    uint32_t c = i;
    for (int k = 0; k < 8; k++) {
      c = (c & 1u) ? ((c >> 1) ^ 0x82F63B78u) : (c >> 1);
    }
    jyt_crc32c_table[i] = c;
  }
}
#endif

JYT_RT_INTERNAL uint32_t jyt_crc32c_update(uint32_t crc, const unsigned char *data, size_t len) {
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
  pthread_once(&jyt_crc32c_once, jyt_crc32c_init_table);
  for (size_t i = 0; i < len; i++) {
    c = jyt_crc32c_table[(c ^ data[i]) & 0xFFu] ^ (c >> 8);
  }
#endif
  return ~c;
}

long jyt_llvm_crc32c_bytes_i64(JytValue *bytes) {
  if (!bytes || bytes->kind != JYT_BYTES) {
    jyt_runtime_error("Binary.crc32c expects bytes");
    return 0;
  }
  return (long)(uint64_t)jyt_crc32c_update(0u, jyt_bytes_value_data(bytes), jyt_bytes_value_length(bytes));
}

typedef struct JytBytesBuilder {
  unsigned char *buf;
  size_t len;
  size_t cap;
  int heap_owned;
  unsigned char inline_buf[512];
} JytBytesBuilder;

static void jyt_bb_init(JytBytesBuilder *bb) {
  bb->buf = bb->inline_buf;
  bb->len = 0;
  bb->cap = sizeof(bb->inline_buf);
  bb->heap_owned = 0;
}

static void jyt_bb_free(JytBytesBuilder *bb) {
  if (bb->heap_owned && bb->buf) free(bb->buf);
  bb->buf = NULL;
  bb->len = 0;
  bb->cap = 0;
  bb->heap_owned = 0;
}

static void jyt_bb_reserve(JytBytesBuilder *bb, size_t extra) {
  if (bb->cap - bb->len >= extra) return;
  size_t needed = bb->len + extra;
  size_t next_cap = bb->cap * 2u;
  while (next_cap < needed) next_cap *= 2u;
  unsigned char *next = (unsigned char *)jyt_xmalloc(next_cap);
  if (bb->len > 0) memcpy(next, bb->buf, bb->len);
  if (bb->heap_owned) free(bb->buf);
  bb->buf = next;
  bb->cap = next_cap;
  bb->heap_owned = 1;
}

static inline void jyt_bb_put_u8(JytBytesBuilder *bb, unsigned char b) {
  jyt_bb_reserve(bb, 1);
  bb->buf[bb->len++] = b;
}

static inline void jyt_bb_put_u64_be(JytBytesBuilder *bb, uint64_t v) {
  jyt_bb_reserve(bb, 8);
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

static inline void jyt_bb_put_varint(JytBytesBuilder *bb, size_t n) {
  jyt_bb_reserve(bb, 10);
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

static inline void jyt_bb_put_slice(JytBytesBuilder *bb, const void *src, size_t n) {
  if (n == 0) return;
  jyt_bb_reserve(bb, n);
  memcpy(bb->buf + bb->len, src, n);
  bb->len += n;
}

static JytValue jyt_bb_finish_bytes(JytBytesBuilder *bb) {
  JytBytesBacking *backing = jyt_bytes_backing_new_uninit(bb->len);
  if (bb->len > 0 && backing && backing->base) {
    memcpy(backing->base, bb->buf, bb->len);
  }
  size_t final_len = bb->len;
  jyt_bb_free(bb);
  return jyt_bytes_from_backing(backing, 0, final_len, 0);
}

typedef struct JytCodecEncCtx {
  JytBytesBuilder bb;
  int used_actor_ref;
  const char *err_code;
  char err_msg[160];
} JytCodecEncCtx;

static int jyt_codec_enc_value(JytCodecEncCtx *ctx, const JytValue *v) {
  if (!v || v->kind == JYT_NIL) {
    jyt_bb_put_u8(&ctx->bb, 0u);
    return 1;
  }
  switch (v->kind) {
    case JYT_BOOL:
      jyt_bb_put_u8(&ctx->bb, v->as.bool_value ? 2u : 1u);
      return 1;
    case JYT_INT:
      jyt_bb_put_u8(&ctx->bb, 3u);
      jyt_bb_put_u64_be(&ctx->bb, (uint64_t)(int64_t)v->as.int_value);
      return 1;
    case JYT_FLOAT: {
      double d = v->as.float_value;
      if (isnan(d) || isinf(d)) {
        ctx->err_code = "non_finite";
        snprintf(ctx->err_msg, sizeof(ctx->err_msg), "cannot serialize non-finite float (NaN/Inf) in v0");
        return 0;
      }
      uint64_t bits = 0;
      memcpy(&bits, &d, 8);
      jyt_bb_put_u8(&ctx->bb, 4u);
      jyt_bb_put_u64_be(&ctx->bb, bits);
      return 1;
    }
    case JYT_STRING: {
      const char *s = jyt_string_value_data(v);
      size_t slen = jyt_string_value_length(v);
      jyt_bb_put_u8(&ctx->bb, 5u);
      jyt_bb_put_varint(&ctx->bb, slen);
      jyt_bb_put_slice(&ctx->bb, s, slen);
      return 1;
    }
    case JYT_BYTES:
      jyt_bb_put_u8(&ctx->bb, 6u);
      jyt_bb_put_varint(&ctx->bb, jyt_bytes_value_length(v));
      jyt_bb_put_slice(&ctx->bb, jyt_bytes_value_data(v), jyt_bytes_value_length(v));
      return 1;
    case JYT_ARRAY: {
      JytJsonArray *arr = v->as.array_value;
      size_t count = arr ? arr->count : 0;
      jyt_bb_put_u8(&ctx->bb, 7u);
      jyt_bb_put_varint(&ctx->bb, count);
      if (count == 0) return 1;
      JytArrayRepr repr = jyt_json_array_repr(arr);
      if (repr == JYT_ARRAY_REPR_I64) {
        jyt_bb_reserve(&ctx->bb, count * 9u);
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
      if (repr == JYT_ARRAY_REPR_F64) {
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
          jyt_bb_put_u8(&ctx->bb, 4u);
          jyt_bb_put_u64_be(&ctx->bb, bits);
        }
        return 1;
      }
      for (size_t i = 0; i < count; i++) {
        int rel = 0;
        JytValue elem = jyt_json_array_borrow_elem(arr, i, &rel);
        int ok = jyt_codec_enc_value(ctx, &elem);
        if (rel) jyt_value_release(elem);
        if (!ok) return 0;
      }
      return 1;
    }
    case JYT_JSON: {
      JytJsonObject *obj = v->as.json_value;
      size_t live = 0;
      if (obj) {
        JYT_JSON_FOREACH_KV(k, val, obj) {
          (void)k; (void)val;
          live++;
        }
      }
      jyt_bb_put_u8(&ctx->bb, 8u);
      jyt_bb_put_varint(&ctx->bb, live);
      if (obj && live > 0) {
        JYT_JSON_FOREACH_KV(k, val, obj) {
          size_t klen = jyt_json_key_length_at(obj, k__i);
          jyt_bb_put_varint(&ctx->bb, klen);
          jyt_bb_put_slice(&ctx->bb, k, klen);
          if (!jyt_codec_enc_value(ctx, val)) return 0;
        }
      }
      return 1;
    }
    case JYT_ACTOR: {
      JytDistActorWireRef ref;
      char *o_name = NULL, *o_host = NULL, *o_inc = NULL, *o_aname = NULL;
      if (v->as.actor_value && jyt_rt_actor_ops && jyt_rt_actor_ops->dist_export_wire_ref &&
          jyt_rt_actor_ops->dist_export_wire_ref(v->as.actor_value, &ref, &o_name, &o_host, &o_inc, &o_aname)) {
        ctx->used_actor_ref = 1;
        jyt_bb_put_u8(&ctx->bb, 9u);
        jyt_bb_put_varint(&ctx->bb, ref.node_name_len);
        jyt_bb_put_slice(&ctx->bb, ref.node_name, ref.node_name_len);
        jyt_bb_put_varint(&ctx->bb, ref.node_host_len);
        jyt_bb_put_slice(&ctx->bb, ref.node_host, ref.node_host_len);
        jyt_bb_put_u64_be(&ctx->bb, (uint64_t)(int64_t)ref.node_port);
        jyt_bb_put_varint(&ctx->bb, ref.node_incarnation_len);
        jyt_bb_put_slice(&ctx->bb, ref.node_incarnation, ref.node_incarnation_len);
        jyt_bb_put_u64_be(&ctx->bb, (uint64_t)(int64_t)ref.remote_pid);
        jyt_bb_put_varint(&ctx->bb, ref.actor_name_len);
        jyt_bb_put_slice(&ctx->bb, ref.actor_name, ref.actor_name_len);
        free(o_name); free(o_host); free(o_inc); free(o_aname);
        return 1;
      }
      free(o_name); free(o_host); free(o_inc); free(o_aname);
      ctx->err_code = "not_serializable";
      snprintf(ctx->err_msg, sizeof(ctx->err_msg), "cannot serialize value of kind actor");
      return 0;
    }
    default: {
      const char *tname = jyt_type_name_borrowed(v);
      ctx->err_code = "not_serializable";
      snprintf(ctx->err_msg, sizeof(ctx->err_msg), "cannot serialize value of kind %s", tname ? tname : "unknown");
      return 0;
    }
  }
}

JytValue *jyt_llvm_codec_encode_value(JytValue *value) {
  JytCodecEncCtx ctx;
  jyt_bb_init(&ctx.bb);
  ctx.used_actor_ref = 0;
  ctx.err_code = NULL;
  ctx.err_msg[0] = '\0';
  static const unsigned char hdr0[10] = {72, 69, 89, 68, 73, 83, 84, 0, 0, 0};
  jyt_bb_put_slice(&ctx.bb, hdr0, 10);
  if (!jyt_codec_enc_value(&ctx, value)) {
    jyt_bb_free(&ctx.bb);
    return jyt_llvm_box_value(jyt_result_error_cstr(ctx.err_code, ctx.err_msg));
  }
  if (ctx.used_actor_ref) ctx.bb.buf[9] = 1u;
  return jyt_llvm_box_value(jyt_result_ok_take(jyt_bb_finish_bytes(&ctx.bb)));
}

typedef struct JytCodecDecCtx {
  const unsigned char *data;
  size_t blen;
  JytBytesBacking *backing;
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
} JytCodecDecCtx;

static int jyt_codec_dec_fail(JytCodecDecCtx *c, const char *code, const char *msg) {
  c->err_code = code;
  c->err_msg = msg;
  return 0;
}

static int jyt_codec_read_varint(JytCodecDecCtx *c, size_t *out) {
  uint64_t result = 0;
  uint64_t mult = 1;
  int count = 0;
  for (;;) {
    if (c->pos >= c->blen) return jyt_codec_dec_fail(c, "truncated", "truncated varint");
    if (count >= 5) return jyt_codec_dec_fail(c, "overflow", "varint exceeds 5-byte ceiling");
    unsigned char byte = c->data[c->pos++];
    count++;
    result += (uint64_t)(byte & 0x7Fu) * mult;
    mult *= 128ULL;
    if (c->max_frame < 0 || result > (uint64_t)c->max_frame) {
      return jyt_codec_dec_fail(c, "overflow", "varint value exceeds cap");
    }
    if (byte < 128u) {
      *out = (size_t)result;
      return 1;
    }
  }
}

static uint64_t jyt_codec_read_u64_be(const unsigned char *p) {
  return ((uint64_t)p[0] << 56) | ((uint64_t)p[1] << 48) |
         ((uint64_t)p[2] << 40) | ((uint64_t)p[3] << 32) |
         ((uint64_t)p[4] << 24) | ((uint64_t)p[5] << 16) |
         ((uint64_t)p[6] << 8)  | (uint64_t)p[7];
}

static int jyt_codec_read_utf8_slice(JytCodecDecCtx *c, const char **ptr_out, size_t *len_out) {
  size_t n = 0;
  if (!jyt_codec_read_varint(c, &n)) return 0;
  if ((int64_t)n > c->max_string) return jyt_codec_dec_fail(c, "limit_length", "string exceeds max_string");
  if (n > c->blen - c->pos) return jyt_codec_dec_fail(c, "truncated", "string body truncated");
  if (c->budget < (int64_t)n) return jyt_codec_dec_fail(c, "limit_alloc", "allocation budget exceeded (string)");
  c->budget -= (int64_t)n;
  const unsigned char *raw = c->data + c->pos;
  if (!jyt_bytes_are_utf8(raw, n)) return jyt_codec_dec_fail(c, "bad_utf8", "string is not valid UTF-8");
  c->pos += n;
  *ptr_out = (const char *)raw;
  *len_out = n;
  return 1;
}

static int jyt_codec_dec_value(JytCodecDecCtx *c, int64_t depth, JytValue *out) {
  c->budget -= 1;
  if (c->budget < 0) return jyt_codec_dec_fail(c, "limit_alloc", "allocation budget exceeded");
  if (c->pos >= c->blen) return jyt_codec_dec_fail(c, "truncated", "expected a tag but frame ended");
  unsigned char tag = c->data[c->pos++];
  switch (tag) {
    case 0u: *out = jyt_nil(); return 1;
    case 1u: *out = jyt_bool(0); return 1;
    case 2u: *out = jyt_bool(1); return 1;
    case 3u: {
      if (c->blen - c->pos < 8) return jyt_codec_dec_fail(c, "truncated", "truncated int64");
      int64_t iv = (int64_t)jyt_codec_read_u64_be(c->data + c->pos);
      c->pos += 8;
      *out = jyt_i64_to_value(iv);
      return 1;
    }
    case 4u: {
      if (c->blen - c->pos < 8) return jyt_codec_dec_fail(c, "truncated", "truncated float64");
      uint64_t bits = jyt_codec_read_u64_be(c->data + c->pos);
      c->pos += 8;
      if (((bits >> 52) & 0x7FFULL) == 0x7FFULL) {
        return jyt_codec_dec_fail(c, "non_finite", "decoded float is non-finite");
      }
      double fv = 0.0;
      memcpy(&fv, &bits, 8);
      *out = jyt_float(fv);
      return 1;
    }
    case 5u: {
      const char *sp = NULL;
      size_t slen = 0;
      if (!jyt_codec_read_utf8_slice(c, &sp, &slen)) return 0;
      *out = jyt_string_from_range(sp, slen);
      return 1;
    }
    case 6u: {
      size_t n = 0;
      if (!jyt_codec_read_varint(c, &n)) return 0;
      if ((int64_t)n > c->max_bytes) return jyt_codec_dec_fail(c, "limit_length", "bytes exceeds max_bytes");
      if (n > c->blen - c->pos) return jyt_codec_dec_fail(c, "truncated", "bytes body truncated");
      if (c->budget < (int64_t)n) return jyt_codec_dec_fail(c, "limit_alloc", "allocation budget exceeded (bytes)");
      c->budget -= (int64_t)n;
      size_t start = c->pos;
      c->pos += n;
      if (c->backing) {
        *out = jyt_bytes_from_backing(c->backing, c->backing_off + start, n, 1);
      } else {
        JytBytesBacking *bk = jyt_bytes_backing_new_owned(c->data + start, n);
        *out = jyt_bytes_from_backing(bk, 0, n, 0);
      }
      return 1;
    }
    case 7u: {
      if (depth + 1 > c->max_depth) return jyt_codec_dec_fail(c, "limit_depth", "nesting exceeds max_depth");
      size_t count = 0;
      if (!jyt_codec_read_varint(c, &count)) return 0;
      if ((int64_t)count > c->max_collection) return jyt_codec_dec_fail(c, "limit_length", "array exceeds max_collection");
      if ((int64_t)count > c->budget) return jyt_codec_dec_fail(c, "limit_alloc", "array element count exceeds allocation budget");
      JytJsonArray *arr = jyt_json_array_new();
      for (size_t i = 0; i < count; i++) {
        JytValue elem = jyt_nil();
        if (!jyt_codec_dec_value(c, depth + 1, &elem)) {
          jyt_json_array_release(arr);
          return 0;
        }
        jyt_json_array_append_take(arr, elem);
      }
      *out = jyt_json_array_value_take(arr);
      return 1;
    }
    case 8u: {
      if (depth + 1 > c->max_depth) return jyt_codec_dec_fail(c, "limit_depth", "nesting exceeds max_depth");
      size_t count = 0;
      if (!jyt_codec_read_varint(c, &count)) return 0;
      if ((int64_t)count > c->max_collection) return jyt_codec_dec_fail(c, "limit_length", "object exceeds max_collection");
      if ((int64_t)count > c->budget) return jyt_codec_dec_fail(c, "limit_alloc", "object pair count exceeds allocation budget");
      JytJsonObject *obj = jyt_json_object_new();
      if (count > 0 && count <= 65536u) jyt_json_object_reserve(obj, count);
      for (size_t i = 0; i < count; i++) {
        const char *kp = NULL;
        size_t klen = 0;
        if (!jyt_codec_read_utf8_slice(c, &kp, &klen)) {
          jyt_json_object_release(obj);
          return 0;
        }
        JytValue val = jyt_nil();
        if (!jyt_codec_dec_value(c, depth + 1, &val)) {
          jyt_json_object_release(obj);
          return 0;
        }
        jyt_json_object_set_take_sds(obj, jyt_sds_new(kp, klen), val);
      }
      *out = jyt_json_value_take(obj);
      return 1;
    }
    case 9u: {
      if ((c->caps & 1u) == 0u) return jyt_codec_dec_fail(c, "unknown_tag", "unknown value tag 9");
      JytDistActorWireRef ref;
      memset(&ref, 0, sizeof(ref));
      if (!jyt_codec_read_utf8_slice(c, &ref.node_name, &ref.node_name_len)) return 0;
      if (!jyt_codec_read_utf8_slice(c, &ref.node_host, &ref.node_host_len)) return 0;
      if (c->blen - c->pos < 8) return jyt_codec_dec_fail(c, "truncated", "truncated actor_ref port");
      ref.node_port = (long)(int64_t)jyt_codec_read_u64_be(c->data + c->pos);
      c->pos += 8;
      if (!jyt_codec_read_utf8_slice(c, &ref.node_incarnation, &ref.node_incarnation_len)) return 0;
      if (c->blen - c->pos < 8) return jyt_codec_dec_fail(c, "truncated", "truncated actor_ref pid");
      ref.remote_pid = (long)(int64_t)jyt_codec_read_u64_be(c->data + c->pos);
      c->pos += 8;
      if (!jyt_codec_read_utf8_slice(c, &ref.actor_name, &ref.actor_name_len)) return 0;
      if (jyt_rt_actor_ops && jyt_rt_actor_ops->dist_import_wire_ref) {
        *out = jyt_rt_actor_ops->dist_import_wire_ref(&ref);
        return 1;
      }
      return jyt_codec_dec_fail(c, "unsupported_actor_ref", "actor runtime not initialized");
    }
    default:
      return jyt_codec_dec_fail(c, "unknown_tag", "unknown value tag");
  }
}

static int64_t jyt_codec_limit_field(JytJsonObject *lim, const char *key, int64_t fallback) {
  if (!lim) return fallback;
  JytValue *v = jyt_json_find_value(lim, key);
  if (!v) return fallback;
  int64_t out = fallback;
  if (jyt_mi_fits_i64(v, &out)) return out;
  return fallback;
}

JytValue *jyt_llvm_codec_decode_value(JytValue *buf, JytValue *limits) {
  if (!buf || buf->kind != JYT_BYTES) {
    return jyt_llvm_box_value(jyt_result_error_cstr("bad_input", "decode expects a bytes value"));
  }
  JytJsonObject *lim_obj = (limits && limits->kind == JYT_JSON) ? limits->as.json_value : NULL;
  JytCodecDecCtx c;
  memset(&c, 0, sizeof(c));
  c.data = jyt_bytes_value_data(buf);
  c.blen = jyt_bytes_value_length(buf);
  c.backing = jyt_bytes_value_backing(buf);
  if (c.backing && c.backing->base && c.data) {
    c.backing_off = (size_t)(c.data - c.backing->base);
  }
  c.max_frame = jyt_codec_limit_field(lim_obj, "max_frame", 16777216);
  c.max_depth = jyt_codec_limit_field(lim_obj, "max_depth", 64);
  c.max_collection = jyt_codec_limit_field(lim_obj, "max_collection", 1048576);
  c.max_string = jyt_codec_limit_field(lim_obj, "max_string", 16777216);
  c.max_bytes = jyt_codec_limit_field(lim_obj, "max_bytes", 16777216);
  c.budget = jyt_codec_limit_field(lim_obj, "max_alloc", 33554432);

  if (c.max_frame < 0 || (int64_t)c.blen > c.max_frame) {
    return jyt_llvm_box_value(jyt_result_error_cstr("limit_frame", "frame exceeds max_frame"));
  }
  if (c.blen < 10) {
    return jyt_llvm_box_value(jyt_result_error_cstr("truncated", "frame shorter than header"));
  }
  static const unsigned char magic[7] = {72, 69, 89, 68, 73, 83, 84};
  if (memcmp(c.data, magic, 7) != 0) {
    return jyt_llvm_box_value(jyt_result_error_cstr("bad_magic", "bad frame magic"));
  }
  if (c.data[7] != 0u) {
    return jyt_llvm_box_value(jyt_result_error_cstr("bad_version", "unsupported format version"));
  }
  if (c.data[8] != 0u) {
    return jyt_llvm_box_value(jyt_result_error_cstr("bad_version", "unsupported value-format"));
  }
  if ((c.data[9] & ~1u) != 0u) {
    return jyt_llvm_box_value(jyt_result_error_cstr("bad_version", "unsupported capabilities"));
  }
  c.caps = c.data[9];
  c.pos = 10;

  JytValue decoded = jyt_nil();
  if (!jyt_codec_dec_value(&c, 0, &decoded)) {
    return jyt_llvm_box_value(jyt_result_error_cstr(c.err_code, c.err_msg));
  }
  if (c.pos != c.blen) {
    jyt_value_release(decoded);
    return jyt_llvm_box_value(jyt_result_error_cstr("trailing_bytes", "unconsumed bytes after value"));
  }
  return jyt_llvm_box_value(jyt_result_ok_take(decoded));
}

