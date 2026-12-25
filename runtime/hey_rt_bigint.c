// SPDX-License-Identifier: Apache-2.0
#include "hey_rt_internal.h"

static int hey_is_number(HeyValue value) { return value.kind == HEY_INT || value.kind == HEY_FLOAT || value.kind == HEY_BIGINT; }
static double hey_number_as_double(HeyValue value) {
  if (value.kind == HEY_BIGINT) {
    double d = 0.0;
    return hey_bigint_to_double(value.as.bigint_value, &d) ? d : 0.0;
  }
  return value.kind == HEY_FLOAT ? value.as.float_value : (double)value.as.int_value;
}
/* Both operands are Ints and at least one is big, or the i64 operation overflowed: the exact operation. */
static int hey_int_pair_needs_big(HeyValue left, HeyValue right) {
  return hey_value_is_int(left) && hey_value_is_int(right) && (left.kind == HEY_BIGINT || right.kind == HEY_BIGINT);
}

/* ---- Big integers (L-LAN-30, docket C3: integers keep counting) --------------------------------------------
 * One language type, Int, with two runtime
 * forms: HEY_INT (i64) and HEY_BIGINT (a pointer to an immutable, reference-counted block of 64-bit limbs, least
 * significant first, sign-magnitude, no leading zero limb). CANONICAL INVARIANT: a HEY_BIGINT never holds a value
 * that fits i64; every constructor below normalizes, so equality, hashing and Map keys need no cross-form case.
 * The algorithms are the schoolbook ones (Knuth TAOCP vol. 2, 4.3.1, Algorithm D for division); speed is 608. */

struct HeyBigInt {
  atomic_size_t refs;
  uint32_t size;
  uint32_t negative;
  uint64_t limbs[];
};

/* A big integer above 2^32 bits fails fast, as the 4 GiB String cap does: a runaway `**` stops, it does not eat
 * the machine. */
#define HEY_BIGINT_MAX_LIMBS ((size_t)1 << 26)

/* A read-only signed magnitude: either a HeyBigInt's limbs or one limb holding an i64's magnitude. */
typedef struct {
  const uint64_t *d;
  size_t n;
  int neg;
  uint64_t one;
} HeyBigView;

static void hey_bigint_fail(const char *message) {
  hey_runtime_error(message);
}

static size_t hey_mag_trim(const uint64_t *d, size_t n) {
  while (n > 0 && d[n - 1] == 0) n--;
  return n;
}

static void hey_big_view_i64(HeyBigView *v, long x) {
  v->neg = x < 0;
  v->one = x < 0 ? 0ULL - (uint64_t)x : (uint64_t)x;
  v->d = &v->one;
  v->n = v->one ? 1 : 0;
}

/* Fills v from an Int of either form; returns 0 when the value is not an Int. */
static int hey_big_view(HeyBigView *v, const HeyValue *value) {
  if (value->kind == HEY_INT) { hey_big_view_i64(v, value->as.int_value); return 1; }
  if (value->kind == HEY_BIGINT && value->as.bigint_value) {
    v->d = value->as.bigint_value->limbs;
    v->n = value->as.bigint_value->size;
    v->neg = value->as.bigint_value->negative != 0;
    v->one = 0;
    return 1;
  }
  return 0;
}

/* Array/Bytes offsets are bounded by actual addressable storage, not C long.
 * Range cursors never use this conversion: they stay exact Int values. */
HEY_RT_INTERNAL int hey_int_index_size_borrowed(const HeyValue *value, size_t *index) {
  HeyBigView view;
  if (!hey_big_view(&view, value) || view.neg || view.n > 1) return 0;
  uint64_t magnitude = view.n ? view.d[0] : 0;
  if (magnitude > SIZE_MAX) return 0;
  *index = (size_t)magnitude;
  return 1;
}

int hey_value_is_int(HeyValue value) {
  return value.kind == HEY_INT || value.kind == HEY_BIGINT;
}

static const HeyRtBigIntOps hey_rt_bigint_ops_table = {
  hey_bigint_retain,
  hey_bigint_release,
  hey_bigint_to_decimal
};

#if defined(__GNUC__) || defined(__clang__)
__attribute__((constructor))
#endif
static void hey_rt_bigint_ensure_ops(void) {
  if (__builtin_expect(hey_rt_bigint_ops == NULL, 0)) {
    hey_rt_bigint_ops = &hey_rt_bigint_ops_table;
  }
}

/* Builds the canonical value of sign * d[0..n): HEY_INT when it fits i64, else a fresh block (copying d). */
HEY_RT_INTERNAL HeyValue hey_big_make(const uint64_t *d, size_t n, int neg) {
  n = hey_mag_trim(d, n);
  if (n == 0) return hey_int(0);
  if (n == 1) {
    if (!neg && d[0] <= (uint64_t)LONG_MAX) return hey_int((long)d[0]);
    if (neg && d[0] <= (uint64_t)LONG_MAX + 1ULL) return hey_int((long)(0ULL - d[0]));
  }
  if (n > HEY_BIGINT_MAX_LIMBS) {
    hey_bigint_fail("Int is too large: a big integer is capped at 2^32 bits");
    return hey_int(0);
  }
  hey_rt_bigint_ensure_ops();
  HeyBigInt *b = (HeyBigInt *)hey_xmalloc(sizeof(HeyBigInt) + n * sizeof(uint64_t));
  atomic_init(&b->refs, 1);
  b->size = (uint32_t)n;
  b->negative = neg ? 1u : 0u;
  memcpy(b->limbs, d, n * sizeof(uint64_t));
  HeyValue out;
  memset(&out, 0, sizeof(out));
  out.kind = HEY_BIGINT;
  out.as.bigint_value = b;
  return out;
}

void hey_bigint_retain(HeyBigInt *b) {
  if (b) atomic_fetch_add_explicit(&b->refs, 1, memory_order_relaxed);
}

void hey_bigint_release(HeyBigInt *b) {
  if (b && atomic_fetch_sub_explicit(&b->refs, 1, memory_order_acq_rel) == 1) free(b);
}

static uint64_t *hey_limbs_alloc(size_t n) {
  if (n > HEY_BIGINT_MAX_LIMBS + 2) {
    hey_bigint_fail("Int is too large: a big integer is capped at 2^32 bits");
    return NULL;
  }
  uint64_t *limbs = (uint64_t *)hey_xmalloc((n ? n : 1) * sizeof(uint64_t));
  memset(limbs, 0, (n ? n : 1) * sizeof(uint64_t));
  return limbs;
}

static int hey_mag_cmp(const uint64_t *a, size_t an, const uint64_t *b, size_t bn) {
  if (an != bn) return an < bn ? -1 : 1;
  for (size_t i = an; i-- > 0;) {
    if (a[i] != b[i]) return a[i] < b[i] ? -1 : 1;
  }
  return 0;
}

/* out[0..max(an,bn)] = a + b; out has max(an,bn)+1 limbs. */
static void hey_mag_add(const uint64_t *a, size_t an, const uint64_t *b, size_t bn, uint64_t *out) {
  if (an < bn) { const uint64_t *t = a; a = b; b = t; size_t tn = an; an = bn; bn = tn; }
  uint64_t carry = 0;
  for (size_t i = 0; i < an; i++) {
    uint64_t x = a[i], y = i < bn ? b[i] : 0;
    uint64_t s = x + y;
    uint64_t c1 = s < x;
    uint64_t s2 = s + carry;
    uint64_t c2 = s2 < s;
    out[i] = s2;
    carry = c1 | c2;
  }
  out[an] = carry;
}

/* out[0..an) = a - b, requires a >= b. */
static void hey_mag_sub(const uint64_t *a, size_t an, const uint64_t *b, size_t bn, uint64_t *out) {
  uint64_t borrow = 0;
  for (size_t i = 0; i < an; i++) {
    uint64_t x = a[i], y = i < bn ? b[i] : 0;
    uint64_t d = x - y;
    uint64_t b1 = x < y;
    uint64_t d2 = d - borrow;
    uint64_t b2 = d < borrow;
    out[i] = d2;
    borrow = b1 | b2;
  }
}

/* out[0..an+bn) = a * b; out must not alias a or b. */
static void hey_mag_mul(const uint64_t *a, size_t an, const uint64_t *b, size_t bn, uint64_t *out) {
  memset(out, 0, (an + bn) * sizeof(uint64_t));
  for (size_t i = 0; i < an; i++) {
    unsigned __int128 carry = 0;
    for (size_t j = 0; j < bn; j++) {
      unsigned __int128 t = (unsigned __int128)a[i] * b[j] + out[i + j] + carry;
      out[i + j] = (uint64_t)t;
      carry = t >> 64;
    }
    out[i + bn] = (uint64_t)carry;
  }
}

/* q = a / d, returns a % d, for one limb d != 0. q may alias a. */
static uint64_t hey_mag_divmod_1(const uint64_t *a, size_t an, uint64_t d, uint64_t *q) {
  unsigned __int128 r = 0;
  for (size_t i = an; i-- > 0;) {
    unsigned __int128 cur = (r << 64) | a[i];
    q[i] = (uint64_t)(cur / d);
    r = cur % d;
  }
  return (uint64_t)r;
}

static int hey_clz64(uint64_t x) { return x ? __builtin_clzll(x) : 64; }

/* Knuth Algorithm D. a has an limbs, b has bn >= 2 limbs with a nonzero top limb, an >= bn.
 * q gets an - bn + 1 limbs, r gets bn limbs. */
static void hey_mag_divmod_knuth(const uint64_t *a, size_t an, const uint64_t *b, size_t bn, uint64_t *q, uint64_t *r) {
  int s = hey_clz64(b[bn - 1]);
  uint64_t *v = hey_limbs_alloc(bn);
  uint64_t *u = hey_limbs_alloc(an + 1);
  if (!v || !u) { free(v); free(u); return; }
  /* D1: normalize so the divisor's top bit is set. */
  for (size_t i = bn; i-- > 0;) v[i] = (b[i] << s) | (s && i ? b[i - 1] >> (64 - s) : 0);
  u[an] = s ? a[an - 1] >> (64 - s) : 0;
  for (size_t i = an; i-- > 0;) u[i] = (a[i] << s) | (s && i ? a[i - 1] >> (64 - s) : 0);
  uint64_t vtop = v[bn - 1], vnext = v[bn - 2];
  for (size_t j = an - bn + 1; j-- > 0;) {
    /* D3: estimate qhat from the top two limbs, then correct it with the third. */
    unsigned __int128 num = ((unsigned __int128)u[j + bn] << 64) | u[j + bn - 1];
    unsigned __int128 qhat = num / vtop;
    unsigned __int128 rhat = num % vtop;
    while (qhat >> 64 || qhat * vnext > ((rhat << 64) | u[j + bn - 2])) {
      qhat--;
      rhat += vtop;
      if (rhat >> 64) break;
    }
    /* D4: multiply and subtract. */
    uint64_t borrow = 0, carry = 0;
    for (size_t i = 0; i < bn; i++) {
      unsigned __int128 p = (unsigned __int128)(uint64_t)qhat * v[i] + carry;
      carry = (uint64_t)(p >> 64);
      uint64_t lo = (uint64_t)p;
      uint64_t t = u[i + j] - lo;
      uint64_t b1 = u[i + j] < lo;
      uint64_t t2 = t - borrow;
      uint64_t b2 = t < borrow;
      u[i + j] = t2;
      borrow = b1 + b2;
    }
    uint64_t top = u[j + bn];
    uint64_t t = top - carry;
    uint64_t b1 = top < carry;
    uint64_t t2 = t - borrow;
    uint64_t b2 = t < borrow;
    u[j + bn] = t2;
    q[j] = (uint64_t)qhat;
    if (b1 | b2) {
      /* D6: the rare add-back (probability about 2/2^64). */
      q[j]--;
      uint64_t c = 0;
      for (size_t i = 0; i < bn; i++) {
        uint64_t x = u[i + j];
        uint64_t s1 = x + v[i];
        uint64_t c1 = s1 < x;
        uint64_t s2 = s1 + c;
        uint64_t c2 = s2 < s1;
        u[i + j] = s2;
        c = c1 | c2;
      }
      u[j + bn] += c;
    }
  }
  /* D8: unnormalize the remainder. */
  for (size_t i = 0; i < bn; i++) r[i] = (u[i] >> s) | (s ? u[i + 1] << (64 - s) : 0);
  free(u);
  free(v);
}

/* Magnitude division: one-limb divisors divide directly, longer ones take Algorithm D. */
static void hey_mag_divmod(const uint64_t *a, size_t an, const uint64_t *b, size_t bn, uint64_t *q, uint64_t *r) {
  /* q has max(an - bn + 1, 1) limbs, r has bn limbs; both zeroed by the caller. Requires bn >= 1, b[bn-1] != 0. */
  if (an < bn) { memcpy(r, a, an * sizeof(uint64_t)); return; }
  if (bn == 1) { r[0] = hey_mag_divmod_1(a, an, b[0], q); return; }
  hey_mag_divmod_knuth(a, an, b, bn, q, r);
}

/* Signed add of two views: a + (flip ? -b : b). */
static HeyValue hey_big_add_views(const HeyBigView *a, const HeyBigView *b, int flip) {
  int bneg = flip ? !b->neg : b->neg;
  if (b->n == 0) return hey_big_make(a->d, a->n, a->neg);
  if (a->n == 0) return hey_big_make(b->d, b->n, bneg);
  size_t m = a->n > b->n ? a->n : b->n;
  uint64_t *out = hey_limbs_alloc(m + 1);
  if (!out) return hey_int(0);
  HeyValue result;
  if (a->neg == bneg) {
    hey_mag_add(a->d, a->n, b->d, b->n, out);
    result = hey_big_make(out, m + 1, a->neg);
  } else if (hey_mag_cmp(a->d, a->n, b->d, b->n) >= 0) {
    hey_mag_sub(a->d, a->n, b->d, b->n, out);
    result = hey_big_make(out, a->n, a->neg);
  } else {
    hey_mag_sub(b->d, b->n, a->d, a->n, out);
    result = hey_big_make(out, b->n, bneg);
  }
  free(out);
  return result;
}

static HeyValue hey_big_mul_views(const HeyBigView *a, const HeyBigView *b) {
  if (a->n == 0 || b->n == 0) return hey_int(0);
  uint64_t *out = hey_limbs_alloc(a->n + b->n);
  if (!out) return hey_int(0);
  hey_mag_mul(a->d, a->n, b->d, b->n, out);
  HeyValue result = hey_big_make(out, a->n + b->n, a->neg != b->neg);
  free(out);
  return result;
}

/* Truncating division, as Int `/` and `%` are (LLVM sdiv/srem): the quotient rounds toward zero and the remainder
 * takes the dividend's sign. Returns 0 after a runtime error for a zero divisor. */
static int hey_big_divmod_views(const HeyBigView *a, const HeyBigView *b, HeyValue *quotient, HeyValue *remainder) {
  if (b->n == 0) return 0;
  size_t qn = a->n >= b->n ? a->n - b->n + 1 : 1;
  uint64_t *q = hey_limbs_alloc(qn);
  uint64_t *r = hey_limbs_alloc(b->n);
  if (!q || !r) { free(q); free(r); return 0; }
  hey_mag_divmod(a->d, a->n, b->d, b->n, q, r);
  if (quotient) *quotient = hey_big_make(q, qn, a->neg != b->neg);
  if (remainder) *remainder = hey_big_make(r, b->n, a->neg);
  free(q);
  free(r);
  return 1;
}

/* Exact comparison of two Int views. */
static int hey_big_cmp_views(const HeyBigView *a, const HeyBigView *b) {
  int an = a->n ? (a->neg ? -1 : 1) : 0;
  int bn = b->n ? (b->neg ? -1 : 1) : 0;
  if (an != bn) return an < bn ? -1 : 1;
  int c = hey_mag_cmp(a->d, a->n, b->d, b->n);
  return a->neg ? -c : c;
}

/* Two's complement of a signed magnitude into w limbs (w > n), for the bitwise operators' infinite
 * two's-complement model. */
static void hey_big_to_twos(const HeyBigView *v, uint64_t *out, size_t w) {
  for (size_t i = 0; i < w; i++) out[i] = i < v->n ? v->d[i] : 0;
  if (v->neg) {
    uint64_t carry = 1;
    for (size_t i = 0; i < w; i++) {
      uint64_t x = ~out[i];
      out[i] = x + carry;
      carry = carry && out[i] == 0;
    }
  }
}

static HeyValue hey_big_from_twos(uint64_t *t, size_t w) {
  int neg = (t[w - 1] >> 63) != 0;
  if (neg) {
    uint64_t carry = 1;
    for (size_t i = 0; i < w; i++) {
      uint64_t x = ~t[i];
      t[i] = x + carry;
      carry = carry && t[i] == 0;
    }
  }
  return hey_big_make(t, w, neg);
}

static HeyValue hey_big_bitwise_views(const HeyBigView *a, const HeyBigView *b, char op) {
  size_t w = (a->n > b->n ? a->n : b->n) + 1;
  uint64_t *x = hey_limbs_alloc(w), *y = hey_limbs_alloc(w);
  if (!x || !y) { free(x); free(y); return hey_int(0); }
  hey_big_to_twos(a, x, w);
  hey_big_to_twos(b, y, w);
  for (size_t i = 0; i < w; i++) x[i] = op == '&' ? (x[i] & y[i]) : op == '|' ? (x[i] | y[i]) : (x[i] ^ y[i]);
  HeyValue result = hey_big_from_twos(x, w);
  free(x);
  free(y);
  return result;
}

/* a * 2^count, exactly. */
static HeyValue hey_big_shl_view(const HeyBigView *a, unsigned long count) {
  if (a->n == 0) return hey_int(0);
  size_t words = count / 64;
  unsigned bits = (unsigned)(count % 64);
  size_t n = a->n + words + 1;
  uint64_t *out = hey_limbs_alloc(n);
  if (!out) return hey_int(0);
  for (size_t i = 0; i < a->n; i++) {
    out[i + words] |= a->d[i] << bits;
    if (bits) out[i + words + 1] |= a->d[i] >> (64 - bits);
  }
  HeyValue result = hey_big_make(out, n, a->neg);
  free(out);
  return result;
}

/* Floor division by 2^count: for a negative value with nonzero shifted-out bits, the magnitude rounds up. */
static HeyValue hey_big_shr_view(const HeyBigView *a, unsigned long count) {
  size_t words = count / 64;
  unsigned bits = (unsigned)(count % 64);
  if (words >= a->n) return hey_int(a->neg && a->n ? -1 : 0);
  size_t n = a->n - words;
  uint64_t *out = hey_limbs_alloc(n + 1);
  if (!out) return hey_int(0);
  int lost = 0;
  for (size_t i = 0; i < words; i++) lost |= a->d[i] != 0;
  if (bits) lost |= (a->d[words] & ((1ULL << bits) - 1)) != 0;
  for (size_t i = 0; i < n; i++) {
    out[i] = a->d[i + words] >> bits;
    if (bits && i + words + 1 < a->n) out[i] |= a->d[i + words + 1] << (64 - bits);
  }
  if (a->neg && lost) {
    uint64_t one = 1;
    uint64_t *bumped = hey_limbs_alloc(n + 1);
    if (!bumped) { free(out); return hey_int(0); }
    hey_mag_add(out, n, &one, 1, bumped);
    free(out);
    out = bumped;
    n++;
  }
  HeyValue result = hey_big_make(out, n, a->neg);
  free(out);
  return result;
}

/* Decimal text, exact: repeated division by 10^19. Returns a malloc'd NUL-terminated string. */
char *hey_bigint_to_decimal(const HeyBigInt *b) {
  size_t n = b->size;
  uint64_t *work = hey_limbs_alloc(n);
  if (!work) return hey_strdup("0");
  memcpy(work, b->limbs, n * sizeof(uint64_t));
  /* Each limb holds at most 19.27 decimal digits. */
  size_t cap = n * 20 + 3;
  char *text = (char *)hey_xmalloc(cap);
  size_t pos = cap - 1;
  text[pos] = '\0';
  while (n > 0) {
    uint64_t chunk = hey_mag_divmod_1(work, n, 10000000000000000000ULL, work);
    n = hey_mag_trim(work, n);
    for (int k = 0; k < 19; k++) {
      text[--pos] = (char)('0' + chunk % 10);
      chunk /= 10;
      if (n == 0 && chunk == 0) break;
    }
  }
  if (b->negative) text[--pos] = '-';
  memmove(text, text + pos, cap - pos);
  free(work);
  return text;
}

static int hey_radix_digit(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'z') return c - 'a' + 10;
  if (c >= 'A' && c <= 'Z') return c - 'A' + 10;
  return 99;
}

/* Strict integer text (docket C2): an optional sign, then digits of the base and nothing else -- no spaces, no
 * trailing text, no empty digits. Base 0 takes Hey's prefixes (0b, 0o, 0d, 0x) and a leading-zero octal; an explicit
 * base also accepts its own prefix. Returns 0 when the text is not exactly that. The result is exact (a big Int when
 * it does not fit i64) and canonical. */
int hey_bigint_parse_radix(const char *text, size_t length, int base, HeyValue *out) {
  size_t i = 0;
  int neg = 0;
  if (base != 0 && (base < 2 || base > 36)) return 0;
  if (i < length && (text[i] == '-' || text[i] == '+')) { neg = text[i] == '-'; i++; }
  if (i + 1 < length && text[i] == '0') {
    int prefix = 0;
    switch (text[i + 1]) {
    case 'b': case 'B': prefix = 2; break;
    case 'o': case 'O': prefix = 8; break;
    case 'd': case 'D': prefix = 10; break;
    case 'x': case 'X': prefix = 16; break;
    }
    if (prefix && (base == 0 || base == prefix)) { base = prefix; i += 2; }
    else if (base == 0) base = 8;
  }
  if (base == 0) base = 10;
  if (i >= length) return 0;
  for (size_t k = i; k < length; k++) if (hey_radix_digit(text[k]) >= base) return 0;
  /* Chunks of digits that fit one limb: base^per <= 2^64. */
  int per = 0;
  uint64_t chunk_scale_max = 1;
  while (chunk_scale_max <= UINT64_MAX / (uint64_t)base) { chunk_scale_max *= (uint64_t)base; per++; }
  size_t n = (length - i) / (size_t)per + 2;
  uint64_t *mag = hey_limbs_alloc(n);
  if (!mag) return 0;
  size_t used = 0;
  while (i < length) {
    size_t take = length - i < (size_t)per ? length - i : (size_t)per;
    uint64_t chunk = 0, scale = 1;
    for (size_t k = 0; k < take; k++) { chunk = chunk * (uint64_t)base + (uint64_t)hey_radix_digit(text[i + k]); scale *= (uint64_t)base; }
    i += take;
    unsigned __int128 carry = chunk;
    for (size_t k = 0; k < used; k++) {
      unsigned __int128 t = (unsigned __int128)mag[k] * scale + carry;
      mag[k] = (uint64_t)t;
      carry = t >> 64;
    }
    if (carry) mag[used++] = (uint64_t)carry;
  }
  *out = hey_big_make(mag, used, neg);
  free(mag);
  return 1;
}

int hey_bigint_parse_decimal(const char *text, size_t length, HeyValue *out) {
  return hey_bigint_parse_radix(text, length, 10, out);
}

/* Strict Float text (docket C2): an optional sign, digits, optionally a dot and digits, optionally an exponent; the
 * whole text and nothing else, and the value must be finite (C1). Returns 0 otherwise.
 * Uses Clinger's exact IEEE-754 decimal fast path (mantissa <= 2^53-1 and |exp10| <= 22 => 100% bit-identical to
 * strtod with single IEEE rounding) and a stack buffer fallback to strtod (zero heap alloc for lengths < 128). */
int hey_float_parse_text(const char *text, size_t length, double *out) {
  size_t i = 0;
  int neg = 0;
  if (i < length && (text[i] == '-' || text[i] == '+')) {
    neg = (text[i] == '-');
    i++;
  }
  size_t digits = 0;
  uint64_t mantissa = 0;
  int sig_digits = 0;
  int truncated = 0;
  int frac_exp = 0;
  while (i < length && text[i] >= '0' && text[i] <= '9') {
    unsigned d = (unsigned)(text[i] - '0');
    i++;
    digits++;
    if (!truncated) {
      if (mantissa != 0u || d != 0u) {
        if (sig_digits < 19) {
          mantissa = mantissa * 10u + d;
          sig_digits++;
        } else {
          truncated = 1;
        }
      }
    }
  }
  if (!digits) return 0;
  if (i < length && text[i] == '.') {
    i++;
    size_t fraction = 0;
    while (i < length && text[i] >= '0' && text[i] <= '9') {
      unsigned d = (unsigned)(text[i] - '0');
      i++;
      fraction++;
      if (!truncated) {
        if (mantissa == 0u && d == 0u) {
          if (frac_exp > -100000) frac_exp--;
        } else if (sig_digits < 19) {
          mantissa = mantissa * 10u + d;
          sig_digits++;
          if (frac_exp > -100000) frac_exp--;
        } else {
          truncated = 1;
        }
      }
    }
    if (!fraction) return 0;
  }
  int exp_val = 0;
  int exp_neg = 0;
  if (i < length && (text[i] == 'e' || text[i] == 'E')) {
    i++;
    if (i < length && (text[i] == '-' || text[i] == '+')) {
      exp_neg = (text[i] == '-');
      i++;
    }
    size_t exponent = 0;
    while (i < length && text[i] >= '0' && text[i] <= '9') {
      if (exp_val < 10000) exp_val = exp_val * 10 + (int)(text[i] - '0');
      i++;
      exponent++;
    }
    if (!exponent) return 0;
  }
  if (i != length) return 0;
  if (!truncated) {
    int exp10 = frac_exp + (exp_neg ? -exp_val : exp_val);
    if (hey_fast_decimal_to_f64(mantissa, exp10, neg, out)) return 1;
  }
  char stack_buf[128];
  char *copy = (length < sizeof(stack_buf)) ? stack_buf : (char *)hey_xmalloc(length + 1);
  memcpy(copy, text, length);
  copy[length] = '\0';
  double value = strtod(copy, NULL);
  if (copy != stack_buf) free(copy);
  if (!isfinite(value)) return 0;
  *out = value;
  return 1;
}

/* A finite Float truncated toward zero, exactly: a big Int when it does not fit i64. */
HeyValue hey_int_from_double_trunc(double value) {
  if (!isfinite(value)) { hey_runtime_fail(HEY_FAILURE_CONVERSION, "a Float that is not finite has no Int value"); return hey_int(0); }
  double t = trunc(value);
  if (t >= -9223372036854775808.0 && t < 9223372036854775808.0) return hey_int((long)t);
  int exponent = 0;
  double m = frexp(fabs(t), &exponent);
  HeyBigView v;
  hey_big_view_i64(&v, 0);
  v.one = (uint64_t)ldexp(m, 64);
  v.d = &v.one;
  v.n = 1;
  v.neg = t < 0;
  return hey_big_shl_view(&v, (unsigned long)(exponent - 64));
}

/* Nearest double; fails fast beyond the Float range (C1: floats are finite). */
int hey_bigint_to_double(const HeyBigInt *b, double *out) {
  size_t n = b->size;
  int lead = hey_clz64(b->limbs[n - 1]);
  size_t bitlen = n * 64 - (size_t)lead;
  /* Top 64 significant bits, then OR a sticky bit for anything below so one rounding is exact. */
  size_t shift = bitlen - 64;
  size_t w = shift / 64;
  unsigned bits = (unsigned)(shift % 64);
  uint64_t top = b->limbs[w] >> bits;
  if (bits && w + 1 < n) top |= b->limbs[w + 1] << (64 - bits);
  int sticky = bits ? (b->limbs[w] & ((1ULL << bits) - 1)) != 0 : 0;
  for (size_t i = 0; i < w && !sticky; i++) sticky = b->limbs[i] != 0;
  if (sticky) top |= 1;
  double d = ldexp((double)top, (int)shift);
  if (!isfinite(d)) {
    hey_bigint_fail("Int is too large to convert to Float");
    return 0;
  }
  *out = b->negative ? -d : d;
  return 1;
}

/* Exact Int-versus-Float comparison: no rounding of the big value through binary64. Requires finite f. */
static int hey_big_cmp_double(const HeyBigView *a, double f) {
  if (f != f) return 0;
  /* Every double with magnitude >= 2^63 is an integer; below that, a big value is larger in magnitude. */
  if (fabs(f) < 9223372036854775808.0) return a->neg ? -1 : 1;
  int fexp = 0;
  double m = frexp(fabs(f), &fexp);
  uint64_t mant = (uint64_t)ldexp(m, 64);
  HeyBigView fv;
  hey_big_view_i64(&fv, 0);
  fv.one = mant;
  fv.d = &fv.one;
  fv.n = 1;
  fv.neg = f < 0;
  HeyValue fb = hey_big_shl_view(&fv, (unsigned long)(fexp - 64));
  HeyBigView fbv;
  hey_big_view(&fbv, &fb);
  int c = hey_big_cmp_views(a, &fbv);
  hey_value_release(fb);
  return c;
}

/* ---- Int operations over both forms. Each consumes its operands. A non-Int operand gives kind 0. ---- */

typedef enum { HEY_BIG_ADD, HEY_BIG_SUB, HEY_BIG_MUL, HEY_BIG_DIV, HEY_BIG_MOD, HEY_BIG_AND, HEY_BIG_OR, HEY_BIG_XOR } HeyBigOp;

/* Stable owned argument slots follow the same V cleanup contract as compiled
 * owner frames. Taking a slot is nonfallible and detaches its one credit. */
HEY_RT_INTERNAL HeyValue hey_owned_binary_take(HeyValue *slot) {
  HeyValue value = *slot;
  *slot = hey_nil();
  return value;
}

static void hey_owned_binary_drop(HeyValue *slot) {
  if (slot->kind != HEY_NIL) hey_value_release(*slot);
  *slot = hey_nil();
}

HEY_RT_INTERNAL HeyValue hey_owned_binary_finish(HeyFrameCleanup *frame, HeyValue *left,
                                       HeyValue *right, HeyValue result) {
  hey_owned_binary_drop(left);
  hey_owned_binary_drop(right);
  hey_frame_cleanup_pop(frame);
  return result;
}

static HeyValue hey_int_binary_any(HeyBigOp op, HeyValue left, HeyValue right) {
  if (left.kind == HEY_INT && right.kind == HEY_INT) {
    long a = left.as.int_value;
    long b = right.as.int_value;
    long out = 0;
    switch (op) {
    case HEY_BIG_ADD:
      if (!__builtin_add_overflow(a, b, &out)) return hey_int(out);
      break;
    case HEY_BIG_SUB:
      if (!__builtin_sub_overflow(a, b, &out)) return hey_int(out);
      break;
    case HEY_BIG_MUL:
      if (!__builtin_mul_overflow(a, b, &out)) return hey_int(out);
      break;
    case HEY_BIG_AND: return hey_int(a & b);
    case HEY_BIG_OR: return hey_int(a | b);
    case HEY_BIG_XOR: return hey_int(a ^ b);
    case HEY_BIG_DIV:
    case HEY_BIG_MOD:
      break;
    }
  }
  void *owned_slots[] = {&left, &right};
  HeyFrameCleanup owned_frame;
  hey_frame_cleanup_push(&owned_frame, owned_slots, "VV", 2);
  HeyBigView a, b;
  if (!hey_big_view(&a, &left) || !hey_big_view(&b, &right)) {
    hey_runtime_error("integer operation expects two integers");
    hey_owned_binary_drop(&left);
    hey_owned_binary_drop(&right);
    return hey_owned_binary_finish(&owned_frame, &left, &right, hey_nil());
  }
  HeyValue result = hey_int(0);
  switch (op) {
  case HEY_BIG_ADD: result = hey_big_add_views(&a, &b, 0); break;
  case HEY_BIG_SUB: result = hey_big_add_views(&a, &b, 1); break;
  case HEY_BIG_MUL: result = hey_big_mul_views(&a, &b); break;
  case HEY_BIG_DIV:
    if (!hey_big_divmod_views(&a, &b, &result, NULL)) hey_runtime_fail(HEY_FAILURE_ARITHMETIC, "/ by zero");
    break;
  case HEY_BIG_MOD:
    if (!hey_big_divmod_views(&a, &b, NULL, &result)) hey_runtime_fail(HEY_FAILURE_ARITHMETIC, "% by zero");
    break;
  case HEY_BIG_AND: result = hey_big_bitwise_views(&a, &b, '&'); break;
  case HEY_BIG_OR: result = hey_big_bitwise_views(&a, &b, '|'); break;
  case HEY_BIG_XOR: result = hey_big_bitwise_views(&a, &b, '^'); break;
  }
  hey_owned_binary_drop(&left);
  hey_owned_binary_drop(&right);
  return hey_owned_binary_finish(&owned_frame, &left, &right, result);
}

HeyValue hey_int_add_any(HeyValue left, HeyValue right) { return hey_int_binary_any(HEY_BIG_ADD, left, right); }
HeyValue hey_int_sub_any(HeyValue left, HeyValue right) { return hey_int_binary_any(HEY_BIG_SUB, left, right); }
HeyValue hey_int_mul_any(HeyValue left, HeyValue right) { return hey_int_binary_any(HEY_BIG_MUL, left, right); }
HeyValue hey_int_div_any(HeyValue left, HeyValue right) { return hey_int_binary_any(HEY_BIG_DIV, left, right); }
HeyValue hey_int_mod_any(HeyValue left, HeyValue right) { return hey_int_binary_any(HEY_BIG_MOD, left, right); }

HeyValue hey_int_neg_any(HeyValue value) {
  HeyBigView a;
  if (!hey_big_view(&a, &value)) { hey_value_release(value); hey_runtime_fail(HEY_FAILURE_ARITHMETIC, "`-` expects a number"); return hey_nil(); }
  HeyValue result = hey_big_make(a.d, a.n, !a.neg);
  hey_value_release(value);
  return result;
}

/* Exact comparison of two Ints of either form: -1, 0 or 1. Borrows. */
int hey_int_compare_any(HeyValue left, HeyValue right) {
  if (left.kind == HEY_INT && right.kind == HEY_INT) {
    long a = left.as.int_value;
    long b = right.as.int_value;
    return (a > b) - (a < b);
  }
  HeyBigView a, b;
  if (!hey_big_view(&a, &left) || !hey_big_view(&b, &right)) return 0;
  return hey_big_cmp_views(&a, &b);
}

/* Int (either form) against a finite Float, exactly. Borrows. */
int hey_int_compare_double(HeyValue left, double right) {
  HeyBigView a;
  if (!hey_big_view(&a, &left)) return 0;
  if (left.kind == HEY_INT) {
    double l = (double)left.as.int_value;
    if (l < right) return -1;
    if (l > right) return 1;
    /* Equal after rounding: compare exactly through the integral part. */
    if (right >= 9223372036854775808.0) return -1;
    if (right < -9223372036854775808.0) return 1;
    long r = (long)right;
    if (left.as.int_value != r) return left.as.int_value < r ? -1 : 1;
    double frac = right - (double)r;
    return frac > 0 ? -1 : frac < 0 ? 1 : 0;
  }
  return hey_big_cmp_double(&a, right);
}

/* `**` on Ints: square-and-multiply. A negative exponent fails fast (Int ** is an Int). */
HeyValue hey_int_pow_any(HeyValue base, HeyValue exponent) {
  HeyBigView e;
  if (!hey_value_is_int(base) || !hey_big_view(&e, &exponent)) {
    hey_runtime_fail(HEY_FAILURE_ARITHMETIC, "`**` expects two integers");
    hey_value_release(base);
    hey_value_release(exponent);
    return hey_nil();
  }
  if (e.neg && e.n) {
    hey_runtime_fail(HEY_FAILURE_ARITHMETIC, "`**` on integers needs a non-negative exponent");
    hey_value_release(base);
    hey_value_release(exponent);
    return hey_nil();
  }
  HeyBigView bv = {0};
  hey_big_view(&bv, &base);
  /* 0, 1 and -1 stay small for any exponent; anything else with an exponent beyond one limb exceeds the cap. */
  int trivial = bv.n == 0 || (bv.n == 1 && bv.d[0] == 1);
  if (!trivial && e.n > 1) {
    hey_bigint_fail("Int is too large: a big integer is capped at 2^32 bits");
    hey_value_release(base);
    hey_value_release(exponent);
    return hey_nil();
  }
  uint64_t n = e.n ? e.d[0] : 0;
  hey_value_release(exponent);
  if (trivial) {
    long r = bv.n == 0 ? (n == 0 ? 1 : 0) : (bv.neg && (n & 1) ? -1 : 1);
    hey_value_release(base);
    return hey_int(r);
  }
  HeyValue result = hey_int(1);
  HeyValue square = base;
  while (n) {
    if (n & 1) {
      result = hey_int_mul_any(result, hey_value_clone(square));
      if (hey_runtime_error_count() && result.kind == HEY_NIL) break;
    }
    n >>= 1;
    if (n) square = hey_int_mul_any(hey_value_clone(square), square);
  }
  hey_value_release(square);
  return result;
}

/* `<<` on Ints of either form; the count is 0..63 (outside fails fast, BIT-a), except that 0 << n is 0. */
HeyValue hey_int_shl_any(HeyValue value, long count) {
  HeyBigView a;
  if (!hey_big_view(&a, &value)) { hey_value_release(value); hey_runtime_fail(HEY_FAILURE_ARITHMETIC, "`<<` expects two integers"); return hey_nil(); }
  if (count < 0) { hey_value_release(value); hey_runtime_fail(HEY_FAILURE_ARITHMETIC, "`<<` shift count must be non-negative"); return hey_nil(); }
  if (a.n == 0) { hey_value_release(value); return hey_int(0); }
  if (count > 63) { hey_value_release(value); hey_runtime_fail(HEY_FAILURE_ARITHMETIC, "`<<` shift count must be 0..63"); return hey_nil(); }
  HeyValue result = hey_big_shl_view(&a, (unsigned long)count);
  hey_value_release(value);
  return result;
}

/* `>>` on Ints of either form: floor division by 2^count for any count >= 0. */
HeyValue hey_int_shr_any(HeyValue value, long count) {
  HeyBigView a;
  if (!hey_big_view(&a, &value)) { hey_value_release(value); hey_runtime_fail(HEY_FAILURE_ARITHMETIC, "`>>` expects two integers"); return hey_nil(); }
  if (count < 0) { hey_value_release(value); hey_runtime_fail(HEY_FAILURE_ARITHMETIC, "`>>` shift count must be non-negative"); return hey_nil(); }
  HeyValue result = hey_big_shr_view(&a, (unsigned long)count);
  hey_value_release(value);
  return result;
}

/* The redo entries MIR calls on the overflow edge of a typed i64 operation (design note, "The runtime interface").
 * Each returns a box holding the exact result in canonical form. */
double hey_llvm_float_pow_f64(double base, double exponent) {
  if (!isfinite(base) || !isfinite(exponent)) {
    hey_runtime_fail(HEY_FAILURE_ARITHMETIC, "`**` requires finite numbers");
    return 0.0;
  }
  if (exponent == 0.0) return 1.0;
  if (base == 0.0) {
    if (exponent < 0.0) {
      hey_runtime_fail(HEY_FAILURE_ARITHMETIC, "/ by zero");
      return 0.0;
    }
    return 0.0;
  }
  if (base < 0.0 && floor(exponent) != exponent) {
    hey_runtime_fail(HEY_FAILURE_ARITHMETIC, "`**` on a negative number with a fractional exponent is a complex number; Hey has none");
    return 0.0;
  }
  double out = pow(base, exponent);
  if (!isfinite(out)) {
    hey_runtime_fail(HEY_FAILURE_ARITHMETIC, "`**` overflow");
    return 0.0;
  }
  return out;
}

HeyValue *hey_llvm_int_pow_value(long a, long b) {
  if (b < 0) return hey_llvm_box_value(hey_float(hey_llvm_float_pow_f64((double)a, (double)b)));
  return hey_llvm_box_value(hey_int_pow_any(hey_int(a), hey_int(b)));
}

/* The unit gate's check of the canonical invariant: a HEY_BIGINT never holds an i64-sized value or a leading zero
 * limb. Returns 1 when the value is a well-formed Int. */
int hey_int_is_canonical(HeyValue value) {
  if (value.kind == HEY_INT) return 1;
  if (value.kind != HEY_BIGINT || !value.as.bigint_value) return 0;
  const HeyBigInt *b = value.as.bigint_value;
  if (b->size == 0 || b->limbs[b->size - 1] == 0) return 0;
  if (b->size == 1) {
    if (!b->negative && b->limbs[0] <= (uint64_t)LONG_MAX) return 0;
    if (b->negative && b->limbs[0] <= (uint64_t)LONG_MAX + 1ULL) return 0;
  }
  return 1;
}
/* ---- end of big integers ---- */

/* The text one side of a String concatenation contributes: a String's own bytes, an Int's digits written into
 * DIGITS (at least 24 bytes), or for any other kind its rendered text, returned in *OWNED for the caller to free. */
static const char *hey_add_text_run(const HeyValue *value, char *digits, char **owned, size_t *length) {
  if (value->kind == HEY_STRING) {
    *length = hey_string_value_length(value);
    return hey_string_value_data(value);
  }
  if (value->kind == HEY_INT) {
    *length = (size_t)hey_i64_to_decimal(digits, value->as.int_value);
    return digits;
  }
  *owned = hey_value_to_owned_cstr(*value);
  *length = strlen(*owned);
  return *owned;
}

/* ---- Secret (docket C6) ----------------------------------------------------------------------------------------
 * A Secret holds a String or Bytes that must not leak by accident: it prints, logs and interpolates as `[secret]`,
 * JSON encoding refuses it (fails fast), `==` between two Secrets compares their bytes in constant time, ordering is
 * refused, and the only way to the value is an explicit reveal. The block is immutable and reference-counted like a
 * big Int's, so sending a Secret to another actor shares it safely; the last release wipes the bytes it owned
 * alone. Prior art: Rust's secrecy crate (Debug prints [REDACTED]), pydantic SecretStr, Ecto's redact: true. */

/* Secret primitives live in pal_crypto.c (rt_tls_crypto) and dispatch via hey_rt_secret_ops. */

HeyValue hey_add(HeyValue left, HeyValue right) {
  if (left.kind == HEY_INT && right.kind == HEY_INT) {
    long sum;
    if (__builtin_add_overflow(left.as.int_value, right.as.int_value, &sum)) return hey_int_add_any(left, right);
    return hey_int(sum);
  }
  void *owned_slots[] = {&left, &right};
  HeyFrameCleanup owned_frame;
  hey_frame_cleanup_push(&owned_frame, owned_slots, "VV", 2);

  if (hey_int_pair_needs_big(left, right)) return hey_owned_binary_finish(&owned_frame, &left, &right, hey_int_add_any(hey_owned_binary_take(&left), hey_owned_binary_take(&right)));
  /* Arithmetic on nil fails fast, naming the side (docket C2): nil + 1 is not "nil1". Text joined with nil stays
   * text ("missing: " + nil is "missing: nil", spec 070). */
  if ((left.kind == HEY_NIL || right.kind == HEY_NIL) && left.kind != HEY_STRING && right.kind != HEY_STRING) {
    hey_runtime_fail(HEY_FAILURE_ARITHMETIC, left.kind == HEY_NIL ? "the left operand of `+` is nil" : "the right operand of `+` is nil");
    hey_owned_binary_drop(&left);
    hey_owned_binary_drop(&right);
    return hey_owned_binary_finish(&owned_frame, &left, &right, hey_nil());
  }
  if (left.kind == HEY_BYTES && right.kind == HEY_BYTES) {
    size_t left_bytes = hey_bytes_value_length(&left), right_bytes = hey_bytes_value_length(&right);
    if (right_bytes > SIZE_MAX - left_bytes) { fprintf(stderr, "hey: Bytes concatenation too large\n"); abort(); }
    size_t total = left_bytes + right_bytes;
    HeyBytesBacking *backing = hey_bytes_backing_new_uninit(total);
    if (left_bytes) memcpy(backing->base, hey_bytes_value_data(&left), left_bytes);
    if (right_bytes) memcpy(backing->base + left_bytes, hey_bytes_value_data(&right), right_bytes);
    HeyValue result = hey_bytes_from_backing(backing, 0, total, 0);
    hey_owned_binary_drop(&left);
    hey_owned_binary_drop(&right);
    return hey_owned_binary_finish(&owned_frame, &left, &right, result);
  }
  /* Two lists concatenate into a new list, left's elements then right's; neither operand changes. Compiled code
   * whose operands are proven lists builds the list directly; this is the dynamic `+`. */
  if (left.kind == HEY_ARRAY && right.kind == HEY_ARRAY) {
    HeyJsonArray *joined = hey_json_array_new();
    const HeyJsonArray *sides[2] = { left.as.array_value, right.as.array_value };
    for (int side = 0; side < 2; side++) {
      size_t count = sides[side] ? sides[side]->count : 0;
      for (size_t i = 0; i < count; i++) hey_json_array_append_take(joined, hey_json_array_clone_elem(sides[side], i));
    }
    HeyValue result = hey_json_array_value_take(joined);
    hey_owned_binary_drop(&left);
    hey_owned_binary_drop(&right);
    return hey_owned_binary_finish(&owned_frame, &left, &right, result);
  }
  if (hey_is_number(left) && hey_is_number(right)) {
    double sum = hey_number_as_double(left) + hey_number_as_double(right);
    hey_owned_binary_drop(&left);
    hey_owned_binary_drop(&right);
    return hey_owned_binary_finish(&owned_frame, &left, &right, hey_float(sum));
  }

  /* Track C fast path: sole-owned string + string -> amortized in-place append.
     Sound ONLY when `left` is the unique owner (refs==1) and its window spans the
     entire backing (data==base && length==backing->length), so growing the buffer
     cannot disturb any other view. hey_add owns `left` by value, so we repurpose its
     buffer as the result rather than releasing it. The overlap guard rejects a `right`
     view aliasing left's buffer (realloc would dangle it). Output is byte-identical;
     without the fast path this same pair concatenates to the same bytes below. */
if (left.kind == HEY_STRING && right.kind == HEY_STRING) {
  left = hey_value_for_storage(left);
#ifdef HEY_VALUE_LAYOUT_COMPACT16
  HeyStr ls = hey_value_to_heystr_owned(&left);
  hey_value_str_release(&left);
  hey_str_append(&ls, hey_string_value_data(&right), hey_string_value_length(&right));
  hey_value_set_str_consume(&left, ls);
#else
  hey_str_append(&left.as.str, hey_string_value_data(&right), hey_string_value_length(&right));
#endif
  hey_owned_binary_drop(&right);
  return hey_owned_binary_finish(&owned_frame, &left, &right, hey_owned_binary_take(&left));
}

  /* The text-join rule: without a String side, and with Bytes on either side, `+` has no meaning. The compiler
   * refuses such a pair when it knows both types; this is the same refusal for dynamic operands. */
  if ((left.kind != HEY_STRING && right.kind != HEY_STRING) || left.kind == HEY_BYTES || right.kind == HEY_BYTES) {
    char message[160];
    snprintf(message, sizeof(message), "`+` cannot join %s and %s", hey_type_name_borrowed(&left), hey_type_name_borrowed(&right));
    hey_runtime_fail(HEY_FAILURE_ARITHMETIC, message);
    hey_owned_binary_drop(&left);
    hey_owned_binary_drop(&right);
    return hey_owned_binary_finish(&owned_frame, &left, &right, hey_nil());
  }

  /* A String side is read in place (its length is already known); an Int side is rendered into a stack
   * buffer, because its digits are only copied into the result; any other kind is rendered to owned text.
   * The two runs are copied once, straight into the result's own storage. */
  char left_digits[24], right_digits[24];
  size_t left_len = 0, right_len = 0;
  char *left_text = NULL, *right_text = NULL;
  const char *left_run = hey_add_text_run(&left, left_digits, &left_text, &left_len);
  const char *right_run = hey_add_text_run(&right, right_digits, &right_text, &right_len);
  HeyStringBacking *joined = hey_string_backing_new_uninit(left_len + right_len);
  memcpy(joined->base, left_run, left_len);
  memcpy(joined->base + left_len, right_run, right_len);
  HeyValue result = hey_string_from_backing(joined, 0, left_len + right_len, 0);

  free(left_text);
  free(right_text);
  hey_owned_binary_drop(&left);
  hey_owned_binary_drop(&right);
  return hey_owned_binary_finish(&owned_frame, &left, &right, result);
}

HeyValue hey_sub(HeyValue left, HeyValue right) {
  if (left.kind == HEY_INT && right.kind == HEY_INT) {
    long diff;
    if (__builtin_sub_overflow(left.as.int_value, right.as.int_value, &diff)) return hey_int_sub_any(left, right);
    return hey_int(diff);
  }
  void *owned_slots[] = {&left, &right};
  HeyFrameCleanup owned_frame;
  hey_frame_cleanup_push(&owned_frame, owned_slots, "VV", 2);

  if (hey_int_pair_needs_big(left, right)) return hey_owned_binary_finish(&owned_frame, &left, &right, hey_int_sub_any(hey_owned_binary_take(&left), hey_owned_binary_take(&right)));
  if (hey_is_number(left) && hey_is_number(right)) {
    double diff = hey_number_as_double(left) - hey_number_as_double(right);
    hey_owned_binary_drop(&left);
    hey_owned_binary_drop(&right);
    return hey_owned_binary_finish(&owned_frame, &left, &right, hey_float(diff));
  }
  hey_runtime_fail(HEY_FAILURE_ARITHMETIC, "`-` expects two integers");
  hey_owned_binary_drop(&left);
  hey_owned_binary_drop(&right);
  return hey_owned_binary_finish(&owned_frame, &left, &right, hey_nil());
}

HeyValue hey_mul(HeyValue left, HeyValue right) {
  if (left.kind == HEY_INT && right.kind == HEY_INT) {
    long product;
    if (__builtin_mul_overflow(left.as.int_value, right.as.int_value, &product)) return hey_int_mul_any(left, right);
    return hey_int(product);
  }
  void *owned_slots[] = {&left, &right};
  HeyFrameCleanup owned_frame;
  hey_frame_cleanup_push(&owned_frame, owned_slots, "VV", 2);

  if (hey_int_pair_needs_big(left, right)) return hey_owned_binary_finish(&owned_frame, &left, &right, hey_int_mul_any(hey_owned_binary_take(&left), hey_owned_binary_take(&right)));
  /* Doctrine 6b tier-3: boxed `*` dispatches on the left kind; a string operand repeats and the count must be an integer. */
  if (left.kind == HEY_STRING) {
    if (right.kind == HEY_INT) {
      long n = right.as.int_value < 0 ? 0 : right.as.int_value;
      size_t unit = hey_string_value_length(&left);
      if (unit && (size_t)n > (size_t)UINT32_MAX / unit) {
        hey_owned_binary_drop(&left);
        hey_owned_binary_drop(&right);
        hey_runtime_error("String is too large: a String holds at most 4 GiB (4294967295 bytes)");
        return hey_owned_binary_finish(&owned_frame, &left, &right, hey_string(""));
      }
      size_t total = unit * (size_t)n;
      HeyStr out = hey_str_empty();
      if (total <= HEY_STR_INLINE_MAX) {
        out.length = (uint32_t)total;
        for (long i = 0; unit && i < n; i++) memcpy(out.bytes + (size_t)i * unit, hey_string_value_data(&left), unit);
      } else {
        char *sds = hey_string_backing_new_uninit(total)->base;
        for (long i = 0; i < n; i++) memcpy(sds + (size_t)i * unit, hey_string_value_data(&left), unit);
        sds[total] = '\0';
        out = hey_str_adopt_sds(sds);
      }
      hey_owned_binary_drop(&left);
      hey_owned_binary_drop(&right);
      return hey_owned_binary_finish(&owned_frame, &left, &right, hey_string_from_str_owned(out));
    }
    hey_runtime_fail(HEY_FAILURE_ARITHMETIC, "`*` on a string expects an integer count (String repetition); a non-integer reached `*`. Convert with `to_i`");
    hey_owned_binary_drop(&left);
    hey_owned_binary_drop(&right);
    return hey_owned_binary_finish(&owned_frame, &left, &right, hey_nil());
  }
  if (hey_is_number(left) && hey_is_number(right)) {
    double product = hey_number_as_double(left) * hey_number_as_double(right);
    hey_owned_binary_drop(&left);
    hey_owned_binary_drop(&right);
    return hey_owned_binary_finish(&owned_frame, &left, &right, hey_float(product));
  }
  hey_runtime_fail(HEY_FAILURE_ARITHMETIC, "`*` expects two numbers, or a string and an integer count for repetition");
  hey_owned_binary_drop(&left);
  hey_owned_binary_drop(&right);
  return hey_owned_binary_finish(&owned_frame, &left, &right, hey_nil());
}

HeyValue hey_div_op(HeyValue left, HeyValue right) {
  if (left.kind == HEY_INT && right.kind == HEY_INT) {
    long divisor = right.as.int_value;
    long dividend = left.as.int_value;
    if (divisor == 0) { hey_runtime_fail(HEY_FAILURE_ARITHMETIC, "/ by zero"); return hey_int(0); }
    /* -2^63 / -1 is 2^63: integers keep counting. */
    if (divisor == -1 && dividend == LONG_MIN) return hey_int_div_any(left, right);
    return hey_int(dividend / divisor);
  }
  void *owned_slots[] = {&left, &right};
  HeyFrameCleanup owned_frame;
  hey_frame_cleanup_push(&owned_frame, owned_slots, "VV", 2);

  if (hey_int_pair_needs_big(left, right)) return hey_owned_binary_finish(&owned_frame, &left, &right, hey_int_div_any(hey_owned_binary_take(&left), hey_owned_binary_take(&right)));
  if (hey_is_number(left) && hey_is_number(right)) {
    double divisor = hey_number_as_double(right);
    double dividend = hey_number_as_double(left);
    hey_owned_binary_drop(&left);
    hey_owned_binary_drop(&right);
    if (divisor == 0.0) { hey_runtime_fail(HEY_FAILURE_ARITHMETIC, "/ by zero"); return hey_owned_binary_finish(&owned_frame, &left, &right, hey_float(0.0)); }
    return hey_owned_binary_finish(&owned_frame, &left, &right, hey_float(dividend / divisor));
  }
  hey_runtime_fail(HEY_FAILURE_ARITHMETIC, "`/` expects two numbers");
  hey_owned_binary_drop(&left);
  hey_owned_binary_drop(&right);
  return hey_owned_binary_finish(&owned_frame, &left, &right, hey_nil());
}

HeyValue hey_mod(HeyValue left, HeyValue right) {
  /* Small Ints carry no heap credits, so they need no recovery owner frame. */
  if (left.kind == HEY_INT && right.kind == HEY_INT) {
    long divisor = right.as.int_value;
    long dividend = left.as.int_value;
    hey_value_release(left);
    hey_value_release(right);
    if (divisor == 0) { hey_runtime_fail(HEY_FAILURE_ARITHMETIC, "% by zero"); return hey_int(0); }
    if (divisor == -1) return hey_int(0);
    return hey_int(dividend % divisor);
  }
  void *owned_slots[] = {&left, &right};
  HeyFrameCleanup owned_frame;
  hey_frame_cleanup_push(&owned_frame, owned_slots, "VV", 2);
  if (hey_int_pair_needs_big(left, right)) return hey_owned_binary_finish(&owned_frame, &left, &right, hey_int_mod_any(hey_owned_binary_take(&left), hey_owned_binary_take(&right)));
  if (hey_is_number(left) && hey_is_number(right)) {
    double divisor = hey_number_as_double(right);
    double dividend = hey_number_as_double(left);
    hey_owned_binary_drop(&left);
    hey_owned_binary_drop(&right);
    if (divisor == 0.0) { hey_runtime_fail(HEY_FAILURE_ARITHMETIC, "% by zero"); return hey_owned_binary_finish(&owned_frame, &left, &right, hey_float(0.0)); }
    return hey_owned_binary_finish(&owned_frame, &left, &right, hey_float(fmod(dividend, divisor)));
  }
  hey_runtime_fail(HEY_FAILURE_ARITHMETIC, "`%` expects two numbers");
  hey_owned_binary_drop(&left);
  hey_owned_binary_drop(&right);
  return hey_owned_binary_finish(&owned_frame, &left, &right, hey_nil());
}

HeyValue hey_pow(HeyValue left, HeyValue right) {
  if (left.kind == HEY_INT && right.kind == HEY_INT) {
    if (right.as.int_value < 0)
      return hey_float(hey_llvm_float_pow_f64((double)left.as.int_value, (double)right.as.int_value));
    return hey_int_pow_any(left, right);
  }
  void *owned_slots[] = {&left, &right};
  HeyFrameCleanup owned_frame;
  hey_frame_cleanup_push(&owned_frame, owned_slots, "VV", 2);
  if (hey_value_is_int(left) && hey_value_is_int(right)) {
    int neg_exp = (right.kind == HEY_INT && right.as.int_value < 0) ||
                  (right.kind == HEY_BIGINT && right.as.bigint_value && right.as.bigint_value->negative);
    if (!neg_exp)
      return hey_owned_binary_finish(&owned_frame, &left, &right, hey_int_pow_any(hey_owned_binary_take(&left), hey_owned_binary_take(&right)));
    double b = hey_number_as_double(left);
    double e = hey_number_as_double(right);
    hey_owned_binary_drop(&left);
    hey_owned_binary_drop(&right);
    return hey_owned_binary_finish(&owned_frame, &left, &right, hey_float(hey_llvm_float_pow_f64(b, e)));
  }
  if (hey_is_number(left) && hey_is_number(right)) {
    double b = hey_number_as_double(left);
    double e = hey_number_as_double(right);
    hey_owned_binary_drop(&left);
    hey_owned_binary_drop(&right);
    return hey_owned_binary_finish(&owned_frame, &left, &right, hey_float(hey_llvm_float_pow_f64(b, e)));
  }
  hey_runtime_fail(HEY_FAILURE_ARITHMETIC, "`**` expects two numbers");
  hey_owned_binary_drop(&left);
  hey_owned_binary_drop(&right);
  return hey_owned_binary_finish(&owned_frame, &left, &right, hey_nil());
}

static int hey_bitwise_operands(HeyValue left, HeyValue right, const char *operator_name,
                                long *left_out, long *right_out) {
  if (left.kind != HEY_INT || right.kind != HEY_INT) {
    char message[64];
    snprintf(message, sizeof(message), "`%s` expects two integers", operator_name);
    hey_runtime_error(message);
    hey_value_release(left);
    hey_value_release(right);
    return 0;
  }
  *left_out = left.as.int_value;
  *right_out = right.as.int_value;
  hey_value_release(left);
  hey_value_release(right);
  return 1;
}

HeyValue hey_bitwise_and(HeyValue left, HeyValue right) {
  if (hey_int_pair_needs_big(left, right)) return hey_int_binary_any(HEY_BIG_AND, left, right);
  long l = 0, r = 0;
  if (!hey_bitwise_operands(left, right, "&", &l, &r)) return hey_nil();
  return hey_int(l & r);
}

HeyValue hey_bitwise_or(HeyValue left, HeyValue right) {
  if (hey_int_pair_needs_big(left, right)) return hey_int_binary_any(HEY_BIG_OR, left, right);
  long l = 0, r = 0;
  if (!hey_bitwise_operands(left, right, "|", &l, &r)) return hey_nil();
  return hey_int(l | r);
}

HeyValue hey_bitwise_xor(HeyValue left, HeyValue right) {
  if (hey_int_pair_needs_big(left, right)) return hey_int_binary_any(HEY_BIG_XOR, left, right);
  long l = 0, r = 0;
  if (!hey_bitwise_operands(left, right, "^", &l, &r)) return hey_nil();
  return hey_int(l ^ r);
}

HeyValue hey_shift_left(HeyValue left, HeyValue right) {
  if (!hey_value_is_int(left) || right.kind != HEY_INT) {
    hey_runtime_error(right.kind == HEY_BIGINT ? "`<<` shift count must be 0..63" : "`<<` expects two integers");
    hey_value_release(left);
    hey_value_release(right);
    return hey_nil();
  }
  long count = right.as.int_value;
  /* Counts 0..63 promote like `*` does; 0 << n is 0; any other count fails fast (BIT-a). */
  if (left.kind == HEY_INT && count >= 0 && count <= 62) {
    long value = left.as.int_value;
    if (value == 0) return hey_int(0);
    long limit = LONG_MAX >> count;
    if (value <= limit && value >= -limit - 1) return hey_int((long)((unsigned long)value << (unsigned int)count));
  }
  return hey_int_shl_any(left, count);
}

HeyValue hey_shift_right(HeyValue left, HeyValue right) {
  if (!hey_value_is_int(left) || !hey_value_is_int(right)) {
    hey_runtime_fail(HEY_FAILURE_ARITHMETIC, "`>>` expects two integers");
    hey_value_release(left);
    hey_value_release(right);
    return hey_nil();
  }
  /* Floor division by 2^count for any count >= 0; a big count leaves 0 or -1. */
  if (right.kind == HEY_BIGINT) {
    int negative_count = right.as.bigint_value->negative;
    hey_value_release(right);
    if (negative_count) { hey_value_release(left); hey_runtime_fail(HEY_FAILURE_ARITHMETIC, "`>>` shift count must be non-negative"); return hey_nil(); }
    HeyBigView a = {0};
    hey_big_view(&a, &left);
    int neg = a.neg && a.n;
    hey_value_release(left);
    return hey_int(neg ? -1 : 0);
  }
  return hey_int_shr_any(left, right.as.int_value);
}

static int hey_value_equal_raw(HeyValue left, HeyValue right);

/* Two Arrays, or two Maps, compared structurally: an Array element by element in order, a Map by its key set and
 * then key by key in any order. Every nested value goes back through hey_value_equal_raw, so it compares exactly
 * as it does bare (1 == 1.0, actors and handles by identity, a Secret only with a Secret). Nothing is encoded. */
static inline HeyValue hey_record_array_slot_value_view(const HeyRecordArrayBuf *buf, const unsigned char *row, uint32_t k) {
  if (buf->desc) {
    uint8_t sk = buf->desc->slot_kinds[k];
    size_t foff = (size_t)(buf->desc->offsets[k] - HEY_JSON_SHAPED_VALUES_OFFSET);
    if (sk == HEY_FLAT_SLOT_I64) {
      int64_t iv;
      memcpy(&iv, row + foff, sizeof(iv));
      return hey_i64_to_value(iv);
    }
    if (sk == HEY_FLAT_SLOT_F64) {
      double fv;
      memcpy(&fv, row + foff, sizeof(fv));
      return hey_f64_to_value_unchecked(fv);
    }
    if (sk == HEY_FLAT_SLOT_BOOL) return hey_bool(row[foff] != 0u);
    if (sk == HEY_FLAT_SLOT_NIL) return hey_nil();
    return *(const HeyValue *)(const void *)(row + foff);
  }
  return ((const HeyValue *)(const void *)row)[k];
}

static int hey_record_array_row_equal_obj(const HeyRecordArrayBuf *buf, size_t idx, HeyJsonObject *obj) {
  if (!obj) return 0;
  size_t obj_live = 0;
  HEY_JSON_FOREACH_KV(rk, rv, obj) { (void)rk; (void)rv; obj_live++; }
  if (obj_live != (size_t)buf->field_count) return 0;
  const unsigned char *row = (const unsigned char *)(const void *)(buf + 1) + idx * (size_t)buf->elem_bytes;
  for (uint32_t k = 0; k < buf->field_count; k++) {
    const char *key = buf->keys[k] ? buf->keys[k] : "";
    HeyValue other_tmp;
    HeyValue *other = hey_json_find_value_range_into(obj, key, strlen(key), &other_tmp);
    if (!other) return 0;
    if (!hey_value_equal_raw(hey_record_array_slot_value_view(buf, row, k), *other)) return 0;
  }
  return 1;
}

static int hey_record_array_rows_equal(const HeyRecordArrayBuf *la, size_t lidx,
                                       const HeyRecordArrayBuf *ra, size_t ridx) {
  if (la->field_count != ra->field_count) return 0;
  const unsigned char *lrow = (const unsigned char *)(const void *)(la + 1) + lidx * (size_t)la->elem_bytes;
  const unsigned char *rrow = (const unsigned char *)(const void *)(ra + 1) + ridx * (size_t)ra->elem_bytes;
  if (la->shape_id == ra->shape_id && la->shape_id != 0u) {
    for (uint32_t k = 0; k < la->field_count; k++) {
      if (!hey_value_equal_raw(hey_record_array_slot_value_view(la, lrow, k),
                               hey_record_array_slot_value_view(ra, rrow, k))) return 0;
    }
    return 1;
  }
  for (uint32_t k = 0; k < la->field_count; k++) {
    const char *lk = la->keys[k] ? la->keys[k] : "";
    size_t lkl = strlen(lk);
    int found = 0;
    for (uint32_t j = 0; j < ra->field_count; j++) {
      const char *rk = ra->keys[j] ? ra->keys[j] : "";
      if (rk == lk || (strlen(rk) == lkl && memcmp(rk, lk, lkl) == 0)) {
        if (!hey_value_equal_raw(hey_record_array_slot_value_view(la, lrow, k),
                                 hey_record_array_slot_value_view(ra, rrow, j))) return 0;
        found = 1;
        break;
      }
    }
    if (!found) return 0;
  }
  return 1;
}

static int hey_container_equal_raw(HeyValue left, HeyValue right) {
  if (left.kind == HEY_ARRAY) {
    HeyJsonArray *left_array = left.as.array_value, *right_array = right.as.array_value;
    if (left_array == right_array) return 1;
    size_t count = left_array ? left_array->count : 0;
    if (count != (right_array ? right_array->count : 0)) return 0;
    if (!count) return 1;
    HeyArrayRepr lrepr = hey_json_array_repr(left_array);
    HeyArrayRepr rrepr = hey_json_array_repr(right_array);
    if (lrepr == HEY_ARRAY_REPR_I64 && rrepr == HEY_ARRAY_REPR_I64) {
      return memcmp(left_array->storage.i64_items, right_array->storage.i64_items, count * sizeof(int64_t)) == 0;
    }
    if (lrepr == HEY_ARRAY_REPR_RECORD && rrepr == HEY_ARRAY_REPR_RECORD) {
      const HeyRecordArrayBuf *lb = left_array->storage.rec_buf;
      const HeyRecordArrayBuf *rb = right_array->storage.rec_buf;
      for (size_t i = 0; i < count; i++) {
        if (!hey_record_array_rows_equal(lb, i, rb, i)) return 0;
      }
      return 1;
    }
    if (lrepr == HEY_ARRAY_REPR_RECORD) {
      const HeyRecordArrayBuf *lb = left_array->storage.rec_buf;
      for (size_t i = 0; i < count; i++) {
        HeyValue rv = hey_json_array_get_elem(right_array, i);
        if (rv.kind != HEY_JSON || !hey_record_array_row_equal_obj(lb, i, rv.as.json_value)) return 0;
      }
      return 1;
    }
    if (rrepr == HEY_ARRAY_REPR_RECORD) {
      const HeyRecordArrayBuf *rb = right_array->storage.rec_buf;
      for (size_t i = 0; i < count; i++) {
        HeyValue lv = hey_json_array_get_elem(left_array, i);
        if (lv.kind != HEY_JSON || !hey_record_array_row_equal_obj(rb, i, lv.as.json_value)) return 0;
      }
      return 1;
    }
    for (size_t i = 0; i < count; i++) {
      if (!hey_value_equal_raw(hey_json_array_get_elem(left_array, i), hey_json_array_get_elem(right_array, i))) return 0;
    }
    return 1;
  }
  HeyJsonObject *left_map = left.as.json_value, *right_map = right.as.json_value;
  if (left_map == right_map) return 1;
  size_t left_count = 0, right_count = 0;
  HEY_JSON_FOREACH_KV(left_key, left_value, left_map) left_count++;
  HEY_JSON_FOREACH_KV(right_key, right_value, right_map) right_count++;
  if (left_count != right_count) return 0;
  HEY_JSON_FOREACH_KV(key, value, left_map) {
    HeyValue other_tmp;
    HeyValue *other = hey_json_find_value_range_into(right_map, key, hey_json_key_length_at(left_map, key__i), &other_tmp);
    if (!other || !hey_value_equal_raw(*value, *other)) return 0;
  }
  return 1;
}

/* R5: hey_eq/hey_ne/hey_cmp_value are pure inspectors, so reading through a non-owning peek is sound and allocates nothing. */
static int hey_value_equal_raw(HeyValue left, HeyValue right) {
  /* Compare integers exactly, including against Float: widening even a small
   * Int to binary64 loses values above 2**53. */
  if (left.kind == HEY_INT && right.kind == HEY_INT) return left.as.int_value == right.as.int_value;
  if (hey_value_is_int(left) && hey_value_is_int(right)) return hey_int_compare_any(left, right) == 0;
  if (left.kind == HEY_SECRET && right.kind == HEY_SECRET) {
    return (hey_rt_secret_ops && hey_rt_secret_ops->equal) ? hey_rt_secret_ops->equal(left, right) : 0;
  }
  if (left.kind == HEY_SECRET || right.kind == HEY_SECRET) {
    hey_runtime_error("a Secret compares only with another Secret (constant-time); wrap the other side with Secret.new");
    return 0;
  }
  if (hey_value_is_int(left) && right.kind == HEY_FLOAT) return hey_int_compare_double(left, right.as.float_value) == 0;
  if (left.kind == HEY_FLOAT && hey_value_is_int(right)) return hey_int_compare_double(right, left.as.float_value) == 0;
  if (hey_is_number(left) && hey_is_number(right)) return hey_number_as_double(left) == hey_number_as_double(right);
  if (left.kind != right.kind) return 0;
  switch (left.kind) {
  case HEY_NIL: return 1;
  case HEY_STRING: return hey_value_str_eq(&left, &right);
  case HEY_BYTES: return hey_bytes_value_length(&left) == hey_bytes_value_length(&right) && (hey_bytes_value_length(&left) == 0 || memcmp(hey_bytes_value_data(&left), hey_bytes_value_data(&right), hey_bytes_value_length(&left)) == 0);
  case HEY_INT: return left.as.int_value == right.as.int_value;
  case HEY_FLOAT: return left.as.float_value == right.as.float_value;
  case HEY_BOOL: return left.as.bool_value == right.as.bool_value;
  case HEY_ACTOR: return left.as.actor_value == right.as.actor_value;
  case HEY_IO_HANDLE: return left.as.io_handle_value == right.as.io_handle_value;
  case HEY_CALLABLE:
  case HEY_ACTOR_DEFINITION:
    return (left.as.callable_value ? left.as.callable_value->entry : NULL) ==
             (right.as.callable_value ? right.as.callable_value->entry : NULL) &&
           (left.as.callable_value ? left.as.callable_value->actor_step : NULL) ==
             (right.as.callable_value ? right.as.callable_value->actor_step : NULL) &&
           strcmp(hey_callable_name(left), hey_callable_name(right)) == 0 &&
           hey_callable_arity(left) == hey_callable_arity(right) &&
           hey_value_equal_raw(hey_callable_environment(left), hey_callable_environment(right));
  case HEY_JSON:
  case HEY_ARRAY: return hey_container_equal_raw(left, right);
  case HEY_TENSOR: return (hey_rt_tensor_ops && hey_rt_tensor_ops->equal) ? hey_rt_tensor_ops->equal(left, right) : 0;
  case HEY_NATIVE_HANDLE: return (hey_rt_native_handle_ops && hey_rt_native_handle_ops->equal) ? hey_rt_native_handle_ops->equal(left, right) : (left.as.native_handle_value == right.as.native_handle_value);
  case HEY_STOP: return 1;
  default: return 0;
  }
}

static int hey_compare_raw(HeyValue left, HeyValue right, int *ok) {
  *ok = 1;
  if (left.kind == HEY_INT && right.kind == HEY_INT) {
    /* Compare directly: subtraction would overflow at opposite endpoints. */
    if (left.as.int_value < right.as.int_value) return -1;
    if (left.as.int_value > right.as.int_value) return 1;
    return 0;
  }
  if (left.kind == HEY_SECRET || right.kind == HEY_SECRET) {
    hey_runtime_error("a Secret has no order; only == compares Secrets");
    return 0;
  }
  if (hey_value_is_int(left) && hey_value_is_int(right)) return hey_int_compare_any(left, right);
  if (hey_value_is_int(left) && right.kind == HEY_FLOAT) return hey_int_compare_double(left, right.as.float_value);
  if (left.kind == HEY_FLOAT && hey_value_is_int(right)) return -hey_int_compare_double(right, left.as.float_value);
  if (hey_is_number(left) && hey_is_number(right)) {
    double l = hey_number_as_double(left);
    double r = hey_number_as_double(right);
    if (l < r) return -1;
    if (l > r) return 1;
    return 0;
  }
  if (left.kind == HEY_STRING && right.kind == HEY_STRING) return hey_value_str_cmp(&left, &right);
  *ok = 0;
  return 0;
}

/* T1: hey_value_equal_raw is the ONE equality rule list -- all lanes route through it, it stays static, and it copies nothing. */
int hey_value_equal_borrowed(HeyValue left, HeyValue right) {
  return hey_value_equal_raw(left, right);
}

HeyValue hey_neg(HeyValue value) {
  HeyValue view = value;
  if (view.kind == HEY_FLOAT) {
    double result = -view.as.float_value;
    hey_value_release(value);
    return hey_float(result);
  }
  if (view.kind == HEY_INT && view.as.int_value != LONG_MIN) {
    long result = -view.as.int_value;
    hey_value_release(value);
    return hey_int(result);
  }
  /* -(-2^63) and big Ints: integers keep counting. */
  if (view.kind == HEY_INT || view.kind == HEY_BIGINT) return hey_int_neg_any(value);
  /* Preserve invalid-kind arithmetic diagnostics. Float negation is its own
   * operation: subtracting from zero loses the zero sign. */
  return hey_sub(hey_int(0), value);
}

int hey_truthy(HeyValue value) {
  /* R5b: must peek through a live handle -- otherwise `if borrow` on a `false` field silently answers TRUE. Nothing is released. */
  HeyValue view = value;
  if (view.kind == HEY_NIL) return 0;
  if (view.kind == HEY_BOOL) return view.as.bool_value ? 1 : 0;
  /* Ruby-ergonomic: only nil and false are falsy. 0 and 0.0 (like '', [], {}) fall through to truthy. */
  return 1;
}

/* hey_sleep_ms lives in hey_rt_actors.c alongside hey_fiber_sleep and hey_worker_before_blocking
 * so bigint archive members do not pull actors_jobs into compute-only binaries. */

HEY_RT_INTERNAL int hey_value_is_string_literal(HeyValue value, const char *literal) {
  return value.kind == HEY_STRING && hey_string_value_compare_cstr(&value, literal) == 0;
}

HEY_RT_INTERNAL int hey_io_target_require_cstr(HeyValue target, const char *context) {
  if (!hey_cstr_value_require(target, context)) return 0;
  if (target.kind != HEY_JSON) return 1;
  const char *fields[] = {"path", "mode", "io"};
  for (size_t i = 0; i < sizeof(fields) / sizeof(fields[0]); i++) {
    HeyValue *value = hey_json_find_value(target.as.json_value, fields[i]);
    if (value && !hey_cstr_value_require(*value, context)) return 0;
  }
  return 1;
}

HEY_RT_INTERNAL char *hey_io_mode_cstr(HeyValue mode, const char *fallback) {
  if (mode.kind == HEY_NIL) return hey_strdup(fallback);
  if (mode.kind != HEY_STRING || hey_string_length(&mode) == 0) {
    hey_runtime_error("I/O mode must be a string such as \"r\", \"w\", \"a\", \"rb\", \"wb\", or \"ab\"");
    return hey_strdup(fallback);
  }
  HeyCstrLease lease;
  const char *text = hey_cstr_lease_open(&lease, &mode, "I/O mode");
  if (!text) return hey_strdup(fallback);
  char *copy = hey_strdup(text);
  hey_cstr_lease_close(&lease);
  return copy;
}

HEY_RT_INTERNAL char *hey_json_field_owned_cstr(HeyValue object, const char *key_name) {
  if (object.kind != HEY_JSON) return NULL;
  HeyValue key = hey_string(key_name);
  /* I4-a2: the borrowed sibling consumes neither argument, so the fresh `key` is released here instead of inside it. */
  HeyValue value = hey_json_get_borrowed(&object, &key);
  hey_value_release(key);
  if (value.kind == HEY_NIL) { hey_value_release(value); return NULL; }
  char *out = hey_value_to_owned_cstr(value);
  hey_value_release(value);
  return out;
}

HEY_RT_INTERNAL int hey_io_target_is_kind(HeyValue target, const char *kind) {
  char *io = hey_json_field_owned_cstr(target, "io");
  int ok = io && strcmp(io, kind) == 0;
  free(io);
  return ok;
}

/* hey_write_text_to_stream lives in hey_rt_errors.c (rt_core). */


/* `if <boxed>` lowers here and nowhere else; delegate to hey_truthy, never restate the falsy set. A stale borrow peeks nil and reads falsy; operand borrowed. */
/* A MIR-planned checked Bool boundary, not a truthiness conversion.
 * The caller owns the operand; a compiler-node borrow is viewed, not freed. */
static void hey_checked_arg_mismatch(const char *expected, const HeyValue *value) {
  const char *got = hey_type_name_borrowed(value);
  char msg[128];
  snprintf(msg, sizeof(msg), "argument type mismatch: expected %s, got %s", expected, got ? got : "unknown");
  hey_runtime_error(msg);
}

int64_t hey_llvm_checked_bool_i64(HeyValue *value) {
  HeyValue viewed = value ? *value : hey_nil();
  if (viewed.kind != HEY_BOOL)
    hey_runtime_error("return type mismatch: expected Bool payload at checked return boundary");
  return viewed.as.bool_value ? 1 : 0;
}

int64_t hey_llvm_checked_arg_bool_i64(HeyValue *value) {
  if (((uintptr_t)value & 1u) != 0u) {
    hey_runtime_error("argument type mismatch: expected Bool, got integer");
    return 0;
  }
  HeyValue viewed = value ? *value : hey_nil();
  if (viewed.kind != HEY_BOOL) hey_checked_arg_mismatch("Bool", &viewed);
  return viewed.as.bool_value ? 1 : 0;
}

/* The MIR-planned boxed-to-String return boundary (`ret str @checked:boxed`).
 * Only a String payload crosses it; anything else stops with a return type
 * mismatch rather than being rendered or reinterpreted. The caller owns the
 * operand. The _cstr form serves the raw char* result ABI and returns owned
 * text; the _check form serves the boxed String carrier, whose operand is
 * returned as is once checked. */
static HeyValue hey_llvm_checked_string_payload(HeyValue *value) {
  HeyValue viewed = value ? *value : hey_nil();
  if (viewed.kind != HEY_STRING)
    hey_runtime_error("return type mismatch: expected String payload at checked return boundary");
  return viewed;
}

/* Preserve counted bytes and an independent result owner after checking the
 * payload. The borrowed input remains the caller's owner throughout. */
HeyStr hey_llvm_checked_string_value(HeyValue *value) {
  HeyValue viewed = hey_llvm_checked_string_payload(value);
  return hey_value_to_heystr_owned(&viewed);
}

HeyStr hey_llvm_checked_arg_string_value(HeyValue *value) {
  if (((uintptr_t)value & 1u) != 0u) {
    hey_runtime_error("argument type mismatch: expected String, got integer");
    return hey_str_empty();
  }
  HeyValue viewed = value ? *value : hey_nil();
  if (viewed.kind != HEY_STRING) hey_checked_arg_mismatch("String", &viewed);
  return hey_value_to_heystr_owned(&viewed);
}

/* The MIR-planned boxed-to-Int and boxed-to-Float return boundaries (`ret i64|f64 @checked:boxed`).
 * Int takes only an Int payload. Float takes a Float, or an Int widened exactly as MIR widens an Int
 * expression under a Float return. Anything else stops with a return type mismatch; nil, a String or a
 * Bool is never read as 0. The caller owns the operand. */
/* Canonical Int keeps both SmallInt and BigInt at the language boundary. */

/* Compiler literal data is canonical digits derived from the decoded numeric
 * AST value, in a verified readonly counted constant. Never source syntax. */
HeyValue *hey_llvm_int_literal_range_value(const char *digits, int64_t length) {
  HeyValue decoded = hey_nil();
  if (!digits || length < 0 || !hey_bigint_parse_decimal(digits, (size_t)length, &decoded))
    hey_runtime_error("invalid canonical Int literal data");
  return hey_llvm_box_value(decoded);
}


long hey_llvm_checked_int_i64(HeyValue *value) {
  if (((uintptr_t)value & 1u) != 0u) return (long)(((int64_t)(intptr_t)value) >> 1);
  HeyValue viewed = value ? *value : hey_nil();
  if (viewed.kind != HEY_INT)
    hey_runtime_error("return type mismatch: expected Int payload at checked return boundary");
  return viewed.as.int_value;
}

long hey_llvm_checked_arg_int_i64(HeyValue *value) {
  if (((uintptr_t)value & 1u) != 0u) return (long)(((int64_t)(intptr_t)value) >> 1);
  HeyValue viewed = value ? *value : hey_nil();
  if (viewed.kind == HEY_INT) return viewed.as.int_value;
  if (viewed.kind == HEY_BIGINT)
    hey_runtime_error("argument type mismatch: Int value out of 64-bit integer range");
  hey_checked_arg_mismatch("Int", &viewed);
  return 0;
}

double hey_llvm_checked_float_f64(HeyValue *value) {
  if (((uintptr_t)value & 1u) != 0u) return (double)(((int64_t)(intptr_t)value) >> 1);
  HeyValue viewed = value ? *value : hey_nil();
  if (viewed.kind != HEY_FLOAT && !hey_int_is_canonical(viewed))
    hey_runtime_error("return type mismatch: expected Float payload at checked return boundary");
  return hey_float(hey_number_as_double(viewed)).as.float_value;
}

double hey_llvm_checked_arg_float_f64(HeyValue *value) {
  if (((uintptr_t)value & 1u) != 0u) return (double)(((int64_t)(intptr_t)value) >> 1);
  HeyValue viewed = value ? *value : hey_nil();
  if (viewed.kind != HEY_FLOAT && !hey_int_is_canonical(viewed))
    hey_checked_arg_mismatch("Float", &viewed);
  return hey_float(hey_number_as_double(viewed)).as.float_value;
}


/* Borrowed numeric comparison preserves the runtime's exact mixed Int/Float
 * comparison; widening a large integer first would lose ordering information. */
static int hey_llvm_numeric_comparison(HeyValue *left, HeyValue *right) {
  HeyValue a = left ? *left : hey_nil();
  HeyValue b = right ? *right : hey_nil();
  if ((a.kind != HEY_FLOAT && !hey_int_is_canonical(a)) ||
      (b.kind != HEY_FLOAT && !hey_int_is_canonical(b)))
    hey_runtime_fail(HEY_FAILURE_ARITHMETIC, "numeric comparison requires numbers");
  if (a.kind == HEY_FLOAT) (void)hey_float(a.as.float_value);
  if (b.kind == HEY_FLOAT) (void)hey_float(b.as.float_value);
  int ok = 0;
  int result = hey_compare_raw(a, b, &ok);
  if (!ok) hey_runtime_fail(HEY_FAILURE_ARITHMETIC, "numeric comparison requires numbers");
  return result;
}
int64_t hey_llvm_numeric_equal(HeyValue *left, HeyValue *right) { return hey_llvm_numeric_comparison(left, right) == 0; }
int64_t hey_llvm_numeric_not_equal(HeyValue *left, HeyValue *right) { return hey_llvm_numeric_comparison(left, right) != 0; }
int64_t hey_llvm_numeric_less(HeyValue *left, HeyValue *right) { return hey_llvm_numeric_comparison(left, right) < 0; }
int64_t hey_llvm_numeric_less_equal(HeyValue *left, HeyValue *right) { return hey_llvm_numeric_comparison(left, right) <= 0; }
int64_t hey_llvm_numeric_greater(HeyValue *left, HeyValue *right) { return hey_llvm_numeric_comparison(left, right) > 0; }
int64_t hey_llvm_numeric_greater_equal(HeyValue *left, HeyValue *right) { return hey_llvm_numeric_comparison(left, right) >= 0; }

int64_t hey_llvm_truthy_i64(HeyValue *value) {
  if (!value) return 0;
  return hey_truthy(*value) ? 1 : 0;
}

/* hey_llvm_nil_value lives in hey_rt_errors.c (rt_core). */

HeyValue *hey_llvm_value_clone_ptr(HeyValue *value) {
  if (((uintptr_t)value & 1u) != 0u) return value;
  HEY_VALUE_SEMANTICS_VIOLATION_SITE(value);  /* falsification-site spread-base-clone -- the borrowed base's clone, shared by object and array spreads */
  return hey_llvm_box_value(value ? hey_value_clone(*value) : hey_nil());
}

/* Path and async-read LLVM shims live alongside their implementations in pal_fs_io.c and pal_net_tls.c
 * so bigint archive members do not pull IO/TLS/Network frameworks into compute-only binaries. */

/* An operand of a boxed operator, cloned for the operator to consume; a missing box is nil, so the operator's own
 * check refuses it (nil + 1 fails fast, docket C2) instead of answering nil. */
static HeyValue hey_llvm_operand(const HeyValue *value) {
  return value ? hey_value_clone(*value) : hey_nil();
}

/* Clone in a defined order, protecting the first owner if the second clone
 * refuses. The consuming entry roots both transferred values before effects. */
static HeyValue *hey_llvm_owned_binary_value(HeyValue *left, HeyValue *right,
                                           HeyValue (*consume)(HeyValue, HeyValue)) {
  HeyValue owned_left = hey_nil(), owned_right = hey_nil();
  void *slots[] = {&owned_left, &owned_right};
  HeyFrameCleanup frame;
  hey_frame_cleanup_push(&frame, slots, "VV", 2);
  owned_left = hey_llvm_operand(left);
  owned_right = hey_llvm_operand(right);
  HeyValue result = consume(hey_owned_binary_take(&owned_left), hey_owned_binary_take(&owned_right));
  hey_frame_cleanup_pop(&frame);
  return hey_llvm_box_value(result);
}

__attribute__((noinline)) static HeyValue *hey_llvm_add_value_slow(HeyValue *left, HeyValue *right) {
  if (left && right && left->kind == HEY_INT && right->kind == HEY_INT) {
    return hey_llvm_box_value(hey_int_add_any(hey_int(left->as.int_value), hey_int(right->as.int_value)));
  }
  /* A String joined with a String or an Int: the bytes hey_add would produce, read straight from the borrowed
   * operands into one new block, without copying either operand into hey_add and releasing it again. */
  if (left && right && (left->kind == HEY_STRING || right->kind == HEY_STRING) &&
      (left->kind == HEY_STRING || left->kind == HEY_INT) && (right->kind == HEY_STRING || right->kind == HEY_INT)) {
    char left_digits[24], right_digits[24];
    char *left_owned = NULL, *right_owned = NULL;
    size_t left_len = 0, right_len = 0;
    const char *left_run = hey_add_text_run(left, left_digits, &left_owned, &left_len);
    const char *right_run = hey_add_text_run(right, right_digits, &right_owned, &right_len);
    if (left_len == SIZE_MAX || right_len > SIZE_MAX - left_len - 1) {
      fprintf(stderr, "hey: String concatenation too large\n");
      abort();
    }
    HeyStringBacking *joined = hey_string_backing_new_uninit(left_len + right_len);
    if (left_len) memcpy(joined->base, left_run, left_len);
    if (right_len) memcpy(joined->base + left_len, right_run, right_len);
    return hey_llvm_box_value(hey_string_from_backing(joined, 0, left_len + right_len, 0));
  }
  if (left && right && left->kind == HEY_BYTES && right->kind == HEY_BYTES) {
    size_t left_bytes = hey_bytes_value_length(left), right_bytes = hey_bytes_value_length(right);
    if (right_bytes > SIZE_MAX - left_bytes) { fprintf(stderr, "hey: Bytes concatenation too large\n"); abort(); }
    size_t total = left_bytes + right_bytes;
    HeyBytesBacking *backing = hey_bytes_backing_new_uninit(total);
    if (left_bytes) memcpy(backing->base, hey_bytes_value_data(left), left_bytes);
    if (right_bytes) memcpy(backing->base + left_bytes, hey_bytes_value_data(right), right_bytes);
    return hey_llvm_box_value(hey_bytes_from_backing(backing, 0, total, 0));
  }
  return hey_llvm_owned_binary_value(left, right, hey_add);
}

HeyValue *hey_llvm_add_value(HeyValue *left, HeyValue *right) {
  /* Two Ints: the answer hey_add gives, without cloning two operands into it and releasing them again. The
   * operands are borrowed; an Int owns nothing. An overflowing pair is redone exactly, as hey_add does. */
  if (__builtin_expect(left && right && left->kind == HEY_INT && right->kind == HEY_INT, 1)) {
    long r;
    if (__builtin_expect(!__builtin_add_overflow(left->as.int_value, right->as.int_value, &r), 1)) {
      return hey_llvm_box_int(r);
    }
  }
  return hey_llvm_add_value_slow(left, right);
}

/* `+` taking its left operand, as MIR's ownership plan decided: the caller's credit for LEFT passes to this call;
 * RIGHT is borrowed. A sole-owned Int left reuses its cell in place; a String left held by this credit alone
 * (box_refs == 0) grows in place; hey_str_append then checks its byte buffer's own uniqueness.
 * Every other pair is the ordinary `+`, computed before LEFT is released, so a failing `+` leaves LEFT to the
 * failure cleanup that still holds it. */
__attribute__((noinline)) static HeyValue *hey_llvm_add_value_take_left_slow(HeyValue *left, HeyValue *right) {
  if (left && right && left != right && left->box_refs == 0 && left->kind == HEY_STRING && right->kind == HEY_STRING) {
    hey_box_assert_sole(left, "hey_llvm_add_value_take_left");
    size_t left_length = hey_string_value_length(left), right_length = hey_string_value_length(right);
    if (right_length > HEY_STR_MAX_LENGTH - left_length) {
      hey_runtime_fail(HEY_FAILURE_BUDGET, "a String is limited to 4 GiB (use Bytes for larger data)");
      return NULL;
    }
#ifdef HEY_VALUE_LAYOUT_COMPACT16
    HeyStr ls = hey_value_to_heystr_owned(left);
    hey_value_str_release(left);
    hey_str_append(&ls, hey_string_value_data(right), right_length);
    hey_value_set_str_consume(left, ls);
#else
    hey_str_append(&left->as.str, hey_str_data(&right->as.str), right_length);
#endif
    return left;
  }
  HeyValue *result = hey_llvm_add_value(left, right);
  hey_llvm_release_value_ptr(left);
  return result;
}

HEY_ALWAYS_INLINE HeyValue *hey_llvm_add_value_take_left(HeyValue *left, HeyValue *right) {
  if (__builtin_expect(left && right && left->kind == HEY_INT && right->kind == HEY_INT, 1)) {
    long r;
    if (__builtin_expect(!__builtin_add_overflow(left->as.int_value, right->as.int_value, &r), 1)) {
      if (left->box_refs == 0u) {
        left->as.int_value = r;
        return left;
      }
      if (__builtin_expect(left->box_refs >= HEY_IMMORTAL_REFS32, 1)) {
        return hey_llvm_box_int(r);
      }
    }
  } else if (left && right && left->kind == HEY_FLOAT && right->kind == HEY_FLOAT) {
    double r = left->as.float_value + right->as.float_value;
    if (__builtin_expect(__builtin_fabs(r) < __builtin_inf(), 1)) {
      if (left->box_refs == 0u) {
        left->as.float_value = r;
        return left;
      }
      if (__builtin_expect(left->box_refs >= HEY_IMMORTAL_REFS32, 1)) {
        return hey_llvm_box_value(hey_float(r));
      }
    }
  }
  return hey_llvm_add_value_take_left_slow(left, right);
}

__attribute__((noinline)) static HeyValue *hey_llvm_mul_value_slow(HeyValue *left, HeyValue *right) {
  if (left && right && left->kind == HEY_INT && right->kind == HEY_INT) {
    return hey_llvm_box_value(hey_int_mul_any(hey_int(left->as.int_value), hey_int(right->as.int_value)));
  }
  return hey_llvm_owned_binary_value(left, right, hey_mul);
}

/* Doctrine 6b tier-3: boxed polymorphic `*` kind-dispatches in the box (number->multiply, string->repeat), as add_value routes `+`. */
HeyValue *hey_llvm_mul_value(HeyValue *left, HeyValue *right) {
  /* Two Ints: see hey_llvm_add_value. */
  if (__builtin_expect(left && right && left->kind == HEY_INT && right->kind == HEY_INT, 1)) {
    long r;
    if (__builtin_expect(!__builtin_mul_overflow(left->as.int_value, right->as.int_value, &r), 1)) {
      return hey_llvm_box_int(r);
    }
  }
  return hey_llvm_mul_value_slow(left, right);
}

__attribute__((noinline)) static HeyValue *hey_llvm_sub_value_slow(HeyValue *left, HeyValue *right) {
  if (left && right && left->kind == HEY_INT && right->kind == HEY_INT) {
    return hey_llvm_box_value(hey_int_sub_any(hey_int(left->as.int_value), hey_int(right->as.int_value)));
  }
  return hey_llvm_owned_binary_value(left, right, hey_sub);
}

/* Boxed `-`/`/`/`%` route through hey_sub/hey_div_op/hey_mod, not the i64 path (`3.0*1.5` computed `3*1`): Int/Int stays integer division, any float promotes. */
HeyValue *hey_llvm_sub_value(HeyValue *left, HeyValue *right) {
  /* Two Ints: see hey_llvm_add_value. */
  if (__builtin_expect(left && right && left->kind == HEY_INT && right->kind == HEY_INT, 1)) {
    long r;
    if (__builtin_expect(!__builtin_sub_overflow(left->as.int_value, right->as.int_value, &r), 1)) {
      return hey_llvm_box_int(r);
    }
  }
  return hey_llvm_sub_value_slow(left, right);
}

HeyValue *hey_llvm_div_value(HeyValue *left, HeyValue *right) {
  return hey_llvm_owned_binary_value(left, right, hey_div_op);
}

__attribute__((noinline)) static HeyValue *hey_llvm_mod_value_slow(HeyValue *left, HeyValue *right) {
  return hey_llvm_owned_binary_value(left, right, hey_mod);
}

HeyValue *hey_llvm_mod_value(HeyValue *left, HeyValue *right) {
  /* Two Ints and a divisor that is not zero: the answer hey_mod gives, without cloning two operands into it and
   * releasing them again (both are borrowed; an Int owns nothing). Zero, the LONG_MIN/-1 overflow pair, and every other kind go to hey_mod. */
  if (__builtin_expect(left && right && left->kind == HEY_INT && right->kind == HEY_INT && right->as.int_value != 0 && !(left->as.int_value == LONG_MIN && right->as.int_value == -1), 1)) {
    return hey_llvm_box_int(left->as.int_value % right->as.int_value);
  }
  return hey_llvm_mod_value_slow(left, right);
}

HeyValue *hey_llvm_mod_value_take_left(HeyValue *left, HeyValue *right) {
  if (__builtin_expect(left && right && left->box_refs == 0 && left->kind == HEY_INT && right->kind == HEY_INT &&
                       right->as.int_value != 0 && !(left->as.int_value == LONG_MIN && right->as.int_value == -1), 1)) {
    left->as.int_value = left->as.int_value % right->as.int_value;
    return left;
  }
  HeyValue *result = hey_llvm_mod_value(left, right);
  hey_llvm_release_value_ptr(left);
  return result;
}

HeyValue *hey_llvm_pow_value(HeyValue *left, HeyValue *right) {
  return hey_llvm_owned_binary_value(left, right, hey_pow);
}

HeyValue *hey_llvm_neg_value(HeyValue *value) {
  return hey_llvm_box_value(hey_neg(hey_llvm_operand(value)));
}

/* Fixed64 Boolean results for MIR's generic borrowed comparison operations.
 * The central equality/order owners retain all tag, numeric and Secret policy. */
int64_t hey_llvm_value_equal_i64(HeyValue *left, HeyValue *right) {
  return hey_value_equal_borrowed(left ? *left : hey_nil(), right ? *right : hey_nil()) ? 1 : 0;
}
int64_t hey_llvm_value_not_equal_i64(HeyValue *left, HeyValue *right) {
  return !hey_llvm_value_equal_i64(left, right);
}

static int64_t hey_llvm_comparison_bool(HeyValue *left, HeyValue *right, int operation) {
  if (left && right && left->kind == HEY_INT && right->kind == HEY_INT) {
    long a = left->as.int_value, b = right->as.int_value;
    switch (operation) {
    case 10: return a < b;
    case 11: return a <= b;
    case 12: return a > b;
    case 13: return a >= b;
    }
  }
  int ok = 0;
  int comparison = hey_compare_raw(left ? *left : hey_nil(), right ? *right : hey_nil(), &ok);
  int result = 0;
  if (!ok) {
    hey_runtime_error("comparison expects two integers or two strings");
  } else {
    switch (operation) {
    case 10: result = comparison < 0; break;
    case 11: result = comparison <= 0; break;
    case 12: result = comparison > 0; break;
    case 13: result = comparison >= 0; break;
    }
  }
  return result;
}
int64_t hey_llvm_value_less_i64(HeyValue *left, HeyValue *right) { return hey_llvm_comparison_bool(left, right, 10); }
int64_t hey_llvm_value_less_equal_i64(HeyValue *left, HeyValue *right) { return hey_llvm_comparison_bool(left, right, 11); }
int64_t hey_llvm_value_greater_i64(HeyValue *left, HeyValue *right) { return hey_llvm_comparison_bool(left, right, 12); }
int64_t hey_llvm_value_greater_equal_i64(HeyValue *left, HeyValue *right) { return hey_llvm_comparison_bool(left, right, 13); }

HeyValue *hey_llvm_bitwise_and_value(HeyValue *left, HeyValue *right) {
  return hey_llvm_box_value(hey_bitwise_and(hey_llvm_operand(left), hey_llvm_operand(right)));
}

HeyValue *hey_llvm_bitwise_or_value(HeyValue *left, HeyValue *right) {
  return hey_llvm_box_value(hey_bitwise_or(hey_llvm_operand(left), hey_llvm_operand(right)));
}

HeyValue *hey_llvm_bitwise_xor_value(HeyValue *left, HeyValue *right) {
  return hey_llvm_box_value(hey_bitwise_xor(hey_llvm_operand(left), hey_llvm_operand(right)));
}

HeyValue *hey_llvm_shift_left_value(HeyValue *left, HeyValue *right) {
  return hey_llvm_box_value(hey_shift_left(hey_llvm_operand(left), hey_llvm_operand(right)));
}

HeyValue *hey_llvm_shift_right_value(HeyValue *left, HeyValue *right) {
  return hey_llvm_box_value(hey_shift_right(hey_llvm_operand(left), hey_llvm_operand(right)));
}

/* Borrowed equality against a stack Nil value: no Nil box allocation. The one
 * equality owner unwraps compiler-node borrows and preserves Secret failures.
 * A null C pointer is invalid transport, not a language Nil; retain its false
 * result for the existing C helper contract. Bool transport is fixed 64-bit. */
__attribute__((noinline)) static void hey_llvm_secret_nil_compare_error(void) {
  hey_runtime_error("a Secret compares only with another Secret (constant-time); wrap the other side with Secret.new");
}

int64_t hey_llvm_value_is_nil_i64(HeyValue *value) {
  if (!value || ((uintptr_t)value & 1u) != 0u) return 0;
  HeyKind k = value->kind;
  if (__builtin_expect(k == HEY_SECRET, 0)) {
    hey_llvm_secret_nil_compare_error();
    return 0;
  }
  return k == HEY_NIL ? 1 : 0;
}

int64_t hey_llvm_value_is_not_nil_i64(HeyValue *value) {
  if (!value || ((uintptr_t)value & 1u) != 0u) return 1;
  HeyKind k = value->kind;
  if (__builtin_expect(k == HEY_SECRET, 0)) {
    hey_llvm_secret_nil_compare_error();
    return 0;
  }
  return k != HEY_NIL ? 1 : 0;
}



__attribute__((noinline)) static HeyValue *hey_llvm_i64_to_mi_slow(int64_t value) {
  if (hey_i64_fits_mi(value)) return hey_mi_encode_inline(value);
  return hey_llvm_box_value(hey_i64_to_value(value));
}

HeyValue *hey_llvm_i64_to_mi(int64_t value) {
  if (__builtin_expect(hey_i64_fits_mi(value), 1)) return hey_mi_encode_inline(value);
  return hey_llvm_i64_to_mi_slow(value);
}

__attribute__((noinline)) static int64_t hey_llvm_mi_to_i64_slow(HeyValue *value) {
  int64_t out = 0;
  if (hey_mi_fits_i64(value, &out)) return out;
  hey_runtime_error("return type mismatch: expected Int payload at checked return boundary");
  return 0;
}

int64_t hey_llvm_mi_to_i64(HeyValue *value) {
  if (__builtin_expect(hey_mi_is_inline(value), 1)) return hey_mi_decode_inline(value);
  return hey_llvm_mi_to_i64_slow(value);
}

__attribute__((noinline)) static int64_t hey_llvm_arg_mi_to_i64_slow(HeyValue *value) {
  int64_t out = 0;
  if (hey_mi_fits_i64(value, &out)) return out;
  if (value && value->kind == HEY_BIGINT)
    hey_runtime_error("argument type mismatch: Int value out of 64-bit integer range");
  HeyValue viewed = value ? *value : hey_nil();
  hey_checked_arg_mismatch("Int", &viewed);
  return 0;
}

int64_t hey_llvm_arg_mi_to_i64(HeyValue *value) {
  if (__builtin_expect(hey_mi_is_inline(value), 1)) return hey_mi_decode_inline(value);
  return hey_llvm_arg_mi_to_i64_slow(value);
}

HeyValue *hey_llvm_mi_to_dynamic(HeyValue *value) {
  if (__builtin_expect(hey_mi_is_inline(value), 1)) {
    return hey_llvm_box_value(hey_i64_to_value(hey_mi_decode_inline(value)));
  }
  return hey_llvm_value_clone_ptr(value);
}

HeyValue *hey_llvm_mi_consume_to_dynamic(HeyValue *value) {
  if (__builtin_expect(hey_mi_is_inline(value), 1)) {
    return hey_llvm_box_value(hey_i64_to_value(hey_mi_decode_inline(value)));
  }
  return value ? value : hey_llvm_nil_value();
}

HeyValue *hey_llvm_checked_mi_value(HeyValue *value) {
  if (!value) {
    hey_runtime_error("return type mismatch: expected Int payload at checked return boundary");
    return hey_mi_encode_inline(0);
  }
  if (hey_mi_is_inline(value)) return value;
  HeyValue viewed = *value;
  if (!hey_int_is_canonical(viewed)) {
    hey_runtime_error("return type mismatch: expected Int payload at checked return boundary");
    return hey_mi_encode_inline(0);
  }
  if (viewed.kind == HEY_INT) {
    int64_t iv = (int64_t)viewed.as.int_value;
    if (hey_i64_fits_mi(iv)) return hey_mi_encode_inline(iv);
  }
  return hey_llvm_box_value(hey_value_clone(viewed));
}

HeyValue *hey_llvm_checked_arg_mi_value(HeyValue *value) {
  if (!value) {
    hey_runtime_error("argument type mismatch: expected Int, got nil");
    return hey_mi_encode_inline(0);
  }
  if (hey_mi_is_inline(value)) return value;
  HeyValue viewed = *value;
  if (!hey_int_is_canonical(viewed)) {
    hey_checked_arg_mismatch("Int", &viewed);
    return hey_mi_encode_inline(0);
  }
  if (viewed.kind == HEY_INT) {
    int64_t iv = (int64_t)viewed.as.int_value;
    if (hey_i64_fits_mi(iv)) return hey_mi_encode_inline(iv);
  }
  return hey_llvm_box_value(hey_value_clone(viewed));
}

__attribute__((noinline)) static double hey_llvm_mi_to_f64_slow(HeyValue *value) {
  if (hey_mi_is_inline(value)) return (double)hey_mi_decode_inline(value);
  return hey_llvm_checked_float_f64(value);
}

double hey_llvm_mi_to_f64(HeyValue *value) {
  if (__builtin_expect(hey_mi_is_inline(value), 1)) return (double)hey_mi_decode_inline(value);
  return hey_llvm_mi_to_f64_slow(value);
}

static const char hey_dec_pairs_tbl[201] =
  "0001020304050607080910111213141516171819"
  "2021222324252627282930313233343536373839"
  "4041424344454647484950515253545556575859"
  "6061626364656667686970717273747576777879"
  "8081828384858687888990919293949596979899";

HeyStr hey_llvm_i64_to_str(int64_t value) {
  if (__builtin_expect((uint64_t)value < UINT64_C(10000), 1)) {
    uint32_t v = (uint32_t)value;
    HeyStr out = {0};
    if (v < 10u) {
      out.length = 1u;
      out.bytes[0] = (unsigned char)('0' + v);
      return out;
    }
    if (v < 100u) {
      out.length = 2u;
      out.bytes[0] = (unsigned char)hey_dec_pairs_tbl[v * 2u];
      out.bytes[1] = (unsigned char)hey_dec_pairs_tbl[v * 2u + 1u];
      return out;
    }
    if (v < 1000u) {
      uint32_t q = v / 100u;
      uint32_t r = v - q * 100u;
      out.length = 3u;
      out.bytes[0] = (unsigned char)('0' + q);
      out.bytes[1] = (unsigned char)hey_dec_pairs_tbl[r * 2u];
      out.bytes[2] = (unsigned char)hey_dec_pairs_tbl[r * 2u + 1u];
      return out;
    }
    uint32_t hi = v / 100u;
    uint32_t lo = v - hi * 100u;
    out.length = 4u;
    out.bytes[0] = (unsigned char)hey_dec_pairs_tbl[hi * 2u];
    out.bytes[1] = (unsigned char)hey_dec_pairs_tbl[hi * 2u + 1u];
    out.bytes[2] = (unsigned char)hey_dec_pairs_tbl[lo * 2u];
    out.bytes[3] = (unsigned char)hey_dec_pairs_tbl[lo * 2u + 1u];
    return out;
  }
  char digits[24];
  char *end = digits + sizeof(digits);
  char *cursor = end;
  uint64_t magnitude = value < 0 ? UINT64_C(0) - (uint64_t)value : (uint64_t)value;
  while (magnitude >= 100u) {
    uint64_t q = magnitude / 100u;
    uint32_t r = (uint32_t)(magnitude - q * 100u);
    magnitude = q;
    *--cursor = hey_dec_pairs_tbl[r * 2u + 1u];
    *--cursor = hey_dec_pairs_tbl[r * 2u];
  }
  if (magnitude >= 10u) {
    uint32_t r = (uint32_t)magnitude;
    *--cursor = hey_dec_pairs_tbl[r * 2u + 1u];
    *--cursor = hey_dec_pairs_tbl[r * 2u];
  } else {
    *--cursor = (char)('0' + magnitude);
  }
  if (value < 0) *--cursor = '-';
  return hey_str_from_bytes(cursor, (size_t)(end - cursor));
}

HeyStr hey_llvm_f64_to_str(double value) {
  char *text = hey_value_to_owned_cstr(hey_float(value));
  HeyStr out = hey_str_from_bytes(text ? text : "", text ? strlen(text) : 0);
  free(text);
  return out;
}

HeyStr hey_llvm_bool_to_str(int64_t value) {
  return value ? hey_str_from_bytes("true", 4) : hey_str_from_bytes("false", 5);
}

HeyStr hey_llvm_mi_to_str(HeyValue *value) {
  int64_t iv = 0;
  if (__builtin_expect(hey_mi_fits_i64(value, &iv), 1)) return hey_llvm_i64_to_str(iv);
  return hey_llvm_to_s_value_string(value);
}

__attribute__((noinline)) static HeyValue *hey_llvm_i64_add_mi_slow(int64_t a, int64_t b) {
  return hey_value_to_mi_consume(hey_int_add_any(hey_i64_to_value(a), hey_i64_to_value(b)));
}
HeyValue *hey_llvm_i64_add_mi(int64_t a, int64_t b) {
  int64_t r;
  if (__builtin_expect(!__builtin_add_overflow(a, b, &r) && hey_i64_fits_mi(r), 1)) return hey_mi_encode_inline(r);
  return hey_llvm_i64_add_mi_slow(a, b);
}

__attribute__((noinline)) static HeyValue *hey_llvm_i64_sub_mi_slow(int64_t a, int64_t b) {
  return hey_value_to_mi_consume(hey_int_sub_any(hey_i64_to_value(a), hey_i64_to_value(b)));
}
HeyValue *hey_llvm_i64_sub_mi(int64_t a, int64_t b) {
  int64_t r;
  if (__builtin_expect(!__builtin_sub_overflow(a, b, &r) && hey_i64_fits_mi(r), 1)) return hey_mi_encode_inline(r);
  return hey_llvm_i64_sub_mi_slow(a, b);
}

__attribute__((noinline)) static HeyValue *hey_llvm_i64_mul_mi_slow(int64_t a, int64_t b) {
  return hey_value_to_mi_consume(hey_int_mul_any(hey_i64_to_value(a), hey_i64_to_value(b)));
}
HeyValue *hey_llvm_i64_mul_mi(int64_t a, int64_t b) {
  int64_t r;
  if (__builtin_expect(!__builtin_mul_overflow(a, b, &r) && hey_i64_fits_mi(r), 1)) return hey_mi_encode_inline(r);
  return hey_llvm_i64_mul_mi_slow(a, b);
}

__attribute__((noinline)) static HeyValue *hey_llvm_i64_div_mi_slow(int64_t a, int64_t b) {
  if (b == 0) {
    hey_rt_fail_arithmetic("/ by zero");
    return hey_mi_encode_inline(0);
  }
  return hey_value_to_mi_consume(hey_int_div_any(hey_i64_to_value(a), hey_i64_to_value(b)));
}
HeyValue *hey_llvm_i64_div_mi(int64_t a, int64_t b) {
  if (__builtin_expect(b != 0 && !(a == INT64_MIN && b == -1), 1)) {
    int64_t q = a / b;
    if (__builtin_expect(hey_i64_fits_mi(q), 1)) return hey_mi_encode_inline(q);
  }
  return hey_llvm_i64_div_mi_slow(a, b);
}

__attribute__((noinline)) static HeyValue *hey_llvm_i64_neg_mi_slow(int64_t a) {
  return hey_value_to_mi_consume(hey_int_neg_any(hey_i64_to_value(a)));
}
HeyValue *hey_llvm_i64_neg_mi(int64_t a) {
  if (__builtin_expect(a != INT64_MIN && hey_i64_fits_mi(-a), 1)) return hey_mi_encode_inline(-a);
  return hey_llvm_i64_neg_mi_slow(a);
}

HeyValue *hey_llvm_i64_shl_mi(int64_t a, int64_t n) {
#if LONG_MAX >= INT64_MAX
  return hey_value_to_mi_consume(hey_int_shl_any(hey_i64_to_value(a), (long)n));
#else
  if (n < 0 || n > (int64_t)LONG_MAX) {
    hey_runtime_fail(HEY_FAILURE_ARITHMETIC, "`<<` shift count out of range");
    return hey_mi_encode_inline(0);
  }
  return hey_value_to_mi_consume(hey_int_shl_any(hey_i64_to_value(a), (long)n));
#endif
}

__attribute__((noinline)) static HeyValue *hey_llvm_mi_add_slow(HeyValue *left, HeyValue *right) {
  HeyValue a = hey_mi_clone_value(left);
  void *slots[] = {&a};
  HeyFrameCleanup frame;
  hey_frame_cleanup_push(&frame, slots, "V", 1);
  HeyValue b = hey_mi_clone_value(right);
  HeyValue lhs = a;
  hey_slot_clear_nil(&a);
  hey_frame_cleanup_pop(&frame);
  return hey_value_to_mi_consume(hey_int_add_any(lhs, b));
}
HeyValue *hey_llvm_mi_add(HeyValue *left, HeyValue *right) {
  if (__builtin_expect((((uintptr_t)left & (uintptr_t)right) & 1u) != 0u, 1)) {
    int64_t sum;
    if (__builtin_expect(!__builtin_add_overflow((int64_t)((uintptr_t)left & ~(uintptr_t)1u), (int64_t)(uintptr_t)right, &sum), 1)) {
      return (HeyValue *)(uintptr_t)sum;
    }
  }
  return hey_llvm_mi_add_slow(left, right);
}

__attribute__((noinline)) static HeyValue *hey_llvm_mi_sub_slow(HeyValue *left, HeyValue *right) {
  HeyValue a = hey_mi_clone_value(left);
  void *slots[] = {&a};
  HeyFrameCleanup frame;
  hey_frame_cleanup_push(&frame, slots, "V", 1);
  HeyValue b = hey_mi_clone_value(right);
  HeyValue lhs = a;
  hey_slot_clear_nil(&a);
  hey_frame_cleanup_pop(&frame);
  return hey_value_to_mi_consume(hey_int_sub_any(lhs, b));
}
HeyValue *hey_llvm_mi_sub(HeyValue *left, HeyValue *right) {
  if (__builtin_expect((((uintptr_t)left & (uintptr_t)right) & 1u) != 0u, 1)) {
    int64_t diff;
    if (__builtin_expect(!__builtin_sub_overflow((int64_t)(uintptr_t)left, (int64_t)((uintptr_t)right & ~(uintptr_t)1u), &diff), 1)) {
      return (HeyValue *)(uintptr_t)diff;
    }
  }
  return hey_llvm_mi_sub_slow(left, right);
}

__attribute__((noinline)) static HeyValue *hey_llvm_mi_mul_slow(HeyValue *left, HeyValue *right) {
  HeyValue a = hey_mi_clone_value(left);
  void *slots[] = {&a};
  HeyFrameCleanup frame;
  hey_frame_cleanup_push(&frame, slots, "V", 1);
  HeyValue b = hey_mi_clone_value(right);
  HeyValue lhs = a;
  hey_slot_clear_nil(&a);
  hey_frame_cleanup_pop(&frame);
  return hey_value_to_mi_consume(hey_int_mul_any(lhs, b));
}
HeyValue *hey_llvm_mi_mul(HeyValue *left, HeyValue *right) {
  if (__builtin_expect((((uintptr_t)left & (uintptr_t)right) & 1u) != 0u, 1)) {
    int64_t prod;
    if (__builtin_expect(!__builtin_mul_overflow(hey_mi_decode_inline(left), (int64_t)((uintptr_t)right & ~(uintptr_t)1u), &prod), 1)) {
      return (HeyValue *)((uintptr_t)prod | 1u);
    }
  }
  return hey_llvm_mi_mul_slow(left, right);
}

__attribute__((noinline)) static HeyValue *hey_llvm_mi_div_slow(HeyValue *left, HeyValue *right) {
  HeyValue a = hey_mi_clone_value(left);
  void *slots[] = {&a};
  HeyFrameCleanup frame;
  hey_frame_cleanup_push(&frame, slots, "V", 1);
  HeyValue b = hey_mi_clone_value(right);
  HeyValue lhs = a;
  hey_slot_clear_nil(&a);
  hey_frame_cleanup_pop(&frame);
  return hey_value_to_mi_consume(hey_int_div_any(lhs, b));
}
HeyValue *hey_llvm_mi_div(HeyValue *left, HeyValue *right) {
  if (__builtin_expect((((uintptr_t)left & (uintptr_t)right) & 1u) != 0u && (uintptr_t)right != 1u, 1)) {
    int64_t a = hey_mi_decode_inline(left);
    int64_t b = hey_mi_decode_inline(right);
    int64_t q = a / b;
    if (__builtin_expect(hey_i64_fits_mi(q), 1)) return hey_mi_encode_inline(q);
  }
  return hey_llvm_mi_div_slow(left, right);
}

__attribute__((noinline)) static HeyValue *hey_llvm_mi_mod_slow(HeyValue *left, HeyValue *right) {
  HeyValue a = hey_mi_clone_value(left);
  void *slots[] = {&a};
  HeyFrameCleanup frame;
  hey_frame_cleanup_push(&frame, slots, "V", 1);
  HeyValue b = hey_mi_clone_value(right);
  HeyValue lhs = a;
  hey_slot_clear_nil(&a);
  hey_frame_cleanup_pop(&frame);
  return hey_value_to_mi_consume(hey_int_mod_any(lhs, b));
}
__attribute__((noinline)) static int64_t hey_mir_rt_mod_i64_slow(int64_t a, int64_t b) {
  (void)a;
  if (b == 0) {
    hey_runtime_fail(HEY_FAILURE_ARITHMETIC, "% by zero");
  }
  return 0;
}

HEY_ALWAYS_INLINE int64_t hey_mir_rt_mod_i64(int64_t a, int64_t b) {
  if (__builtin_expect(b == 0 || b == -1, 0)) {
    return hey_mir_rt_mod_i64_slow(a, b);
  }
  return a % b;
}

HeyValue *hey_llvm_mi_mod(HeyValue *left, HeyValue *right) {
  if (__builtin_expect((((uintptr_t)left & (uintptr_t)right) & 1u) != 0u && (uintptr_t)right != 1u, 1)) {
    int64_t rem = ((int64_t)((uintptr_t)left & ~(uintptr_t)1u)) % ((int64_t)((uintptr_t)right & ~(uintptr_t)1u));
    return (HeyValue *)((uintptr_t)rem | 1u);
  }
  return hey_llvm_mi_mod_slow(left, right);
}

__attribute__((noinline)) static HeyValue *hey_llvm_mi_neg_slow(HeyValue *value) {
  return hey_value_to_mi_consume(hey_int_neg_any(hey_mi_clone_value(value)));
}
HeyValue *hey_llvm_mi_neg(HeyValue *value) {
  if (__builtin_expect(hey_mi_is_inline(value), 1)) {
    int64_t neg;
    if (__builtin_expect(!__builtin_sub_overflow(INT64_C(2), (int64_t)(uintptr_t)value, &neg), 1)) {
      return (HeyValue *)(uintptr_t)neg;
    }
  }
  return hey_llvm_mi_neg_slow(value);
}

static int hey_mi_compare_slow_impl(HeyValue *left, HeyValue *right) {
  HeyValue a = hey_mi_peek_value(left);
  HeyValue b = hey_mi_peek_value(right);
  if (!hey_int_is_canonical(a) || !hey_int_is_canonical(b)) {
    hey_runtime_error("integer comparison requires canonical Int operands");
    return 0;
  }
  return hey_int_compare_any(a, b);
}

__attribute__((noinline)) static int64_t hey_llvm_mi_equal_slow(HeyValue *left, HeyValue *right) { return hey_mi_compare_slow_impl(left, right) == 0; }
__attribute__((noinline)) static int64_t hey_llvm_mi_not_equal_slow(HeyValue *left, HeyValue *right) { return hey_mi_compare_slow_impl(left, right) != 0; }
__attribute__((noinline)) static int64_t hey_llvm_mi_less_slow(HeyValue *left, HeyValue *right) { return hey_mi_compare_slow_impl(left, right) < 0; }
__attribute__((noinline)) static int64_t hey_llvm_mi_less_equal_slow(HeyValue *left, HeyValue *right) { return hey_mi_compare_slow_impl(left, right) <= 0; }
__attribute__((noinline)) static int64_t hey_llvm_mi_greater_slow(HeyValue *left, HeyValue *right) { return hey_mi_compare_slow_impl(left, right) > 0; }
__attribute__((noinline)) static int64_t hey_llvm_mi_greater_equal_slow(HeyValue *left, HeyValue *right) { return hey_mi_compare_slow_impl(left, right) >= 0; }

int64_t hey_llvm_mi_equal(HeyValue *left, HeyValue *right) {
  if (__builtin_expect((((uintptr_t)left & (uintptr_t)right) & 1u) != 0u, 1)) return left == right;
  return hey_llvm_mi_equal_slow(left, right);
}
int64_t hey_llvm_mi_not_equal(HeyValue *left, HeyValue *right) {
  if (__builtin_expect((((uintptr_t)left & (uintptr_t)right) & 1u) != 0u, 1)) return left != right;
  return hey_llvm_mi_not_equal_slow(left, right);
}
int64_t hey_llvm_mi_less(HeyValue *left, HeyValue *right) {
  if (__builtin_expect((((uintptr_t)left & (uintptr_t)right) & 1u) != 0u, 1)) return (int64_t)(uintptr_t)left < (int64_t)(uintptr_t)right;
  return hey_llvm_mi_less_slow(left, right);
}
int64_t hey_llvm_mi_less_equal(HeyValue *left, HeyValue *right) {
  if (__builtin_expect((((uintptr_t)left & (uintptr_t)right) & 1u) != 0u, 1)) return (int64_t)(uintptr_t)left <= (int64_t)(uintptr_t)right;
  return hey_llvm_mi_less_equal_slow(left, right);
}
int64_t hey_llvm_mi_greater(HeyValue *left, HeyValue *right) {
  if (__builtin_expect((((uintptr_t)left & (uintptr_t)right) & 1u) != 0u, 1)) return (int64_t)(uintptr_t)left > (int64_t)(uintptr_t)right;
  return hey_llvm_mi_greater_slow(left, right);
}
int64_t hey_llvm_mi_greater_equal(HeyValue *left, HeyValue *right) {
  if (__builtin_expect((((uintptr_t)left & (uintptr_t)right) & 1u) != 0u, 1)) return (int64_t)(uintptr_t)left >= (int64_t)(uintptr_t)right;
  return hey_llvm_mi_greater_equal_slow(left, right);
}



HeyValue *hey_llvm_div_builtin_value(HeyValue *a, HeyValue *b) {
  HeyValue v0 = a ? hey_value_clone(*a) : hey_nil();
  HeyValue v1 = b ? hey_value_clone(*b) : hey_nil();
  return hey_llvm_box_value(hey_div_builtin(v0, v1));
}
