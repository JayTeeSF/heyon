// SPDX-License-Identifier: Apache-2.0
#ifndef JYT_OPT_SKETCH_H
#define JYT_OPT_SKETCH_H

/* Probabilistic runtime optimization profiler primitives (JYT_OPT_PROFILE=1).
 *
 * Allocation-free on hot paths, per-thread L1-resident sketches merged at
 * thread exit / runtime shutdown:
 *   1. Spatial Poisson / Geometric countdown (xorshift64* + Horvitz-Thompson
 *      inverse-probability weighting w = 1 / (1 - exp(-amount / rate))).
 *   2. 64-slot Space-Saving (Stream-Summary) heavy-hitter tables for:
 *        - cow_sites: COW container copy detours weighted by copied bytes
 *        - box_sites: jyt_llvm_box_value allocations via thread-local countdown
 *        - ic_miss_sites: shape_id IC slow-path misses + 64-bit Linear-Counting
 *          shape cardinality bitmap distinguishing monomorphic (1),
 *          polymorphic (2..4 / <=7), and megamorphic (8+) sites.
 *   3. JytDDSketch (alpha = 0.01 relative error): fixed integer-array
 *      logarithmic quantile sketch with O(1) observe and exact vector merge.
 */

#include <inttypes.h>
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if !defined(_WIN32)
#if defined(__APPLE__) || defined(_GNU_SOURCE) || defined(__FreeBSD__) || \
    defined(__OpenBSD__) || defined(__NetBSD__)
#include <dlfcn.h>
#define JYT_OPT_HAVE_DLADDR 1
#endif
#if (defined(__APPLE__) || defined(__GLIBC__)) && !defined(__EMSCRIPTEN__)
#include <execinfo.h>
#define JYT_OPT_HAVE_BACKTRACE 1
#endif
#endif

#ifndef JYT_OPT_HAVE_DLADDR
#define JYT_OPT_HAVE_DLADDR 0
#endif
#ifndef JYT_OPT_HAVE_BACKTRACE
#define JYT_OPT_HAVE_BACKTRACE 0
#endif

#define JYT_OPT_COW_SAMPLE_RATE_BYTES 65536.0
#define JYT_OPT_BOX_SAMPLE_RATE_EVENTS 4096.0
#define JYT_OPT_SKETCH_SLOTS 64u
#define JYT_OPT_IC_FIELD_MAX 24u

#define JYT_DDSKETCH_ALPHA 0.01
#define JYT_DDSKETCH_GAMMA (101.0 / 99.0)
/* 1.0 / ln(101.0 / 99.0) */
#define JYT_DDSKETCH_INV_LN_GAMMA 49.99833338888759027
#define JYT_DDSKETCH_BINS 3072
#define JYT_DDSKETCH_OFFSET 768

/* -------------------------------------------------------------------------
 * 1. xorshift64* PRNG + Poisson / Geometric Countdown + Horvitz-Thompson
 * ------------------------------------------------------------------------- */

static inline uint64_t jyt_opt_rng_u64(uint64_t *state) {
  uint64_t x = *state;
  if (__builtin_expect(x == 0, 0)) x = 0x9e3779b97f4a7c15ULL;
  x ^= x >> 12;
  x ^= x << 25;
  x ^= x >> 27;
  *state = x;
  return x * 0x2545F4914F6CDD1DULL;
}

static inline double jyt_opt_rng_uniform_open0(uint64_t *state) {
  /* Uniform in (0, 1]: 53 random bits in [1, 2^53] scaled by 2^-53. */
  uint64_t r = (jyt_opt_rng_u64(state) >> 11) + 1ULL;
  return (double)r * 0x1.0p-53;
}

/* Draws integer countdown X = 1 + floor(-rate * ln(U)) >= 1.
 * P(X > m) = exp(-m / rate) for every integer m >= 0, so decrementing by
 * integer `amount >= 1` and resetting on `countdown <= 0` samples each event
 * of size `amount` with exact stationary probability 1 - exp(-amount / rate). */
static inline int64_t next_poisson_countdown(uint64_t *rng_state, double rate) {
  if (__builtin_expect(!(rate > 0.0), 0)) return 1;
  double u = jyt_opt_rng_uniform_open0(rng_state);
  double raw = -rate * log(u);
  if (raw < 0.0) return 1;
  if (raw >= 4.0e18) return (int64_t)4000000000000000000LL;
  return (int64_t)raw + 1;
}

/* Inverse-probability Horvitz-Thompson event weight w = 1 / (1 - exp(-amount / rate)).
 * Unbiased total estimator for a sampled event of size `amount` is `amount * w`. */
static inline double jyt_opt_horvitz_thompson_weight(double amount, double rate) {
  if (!(amount > 0.0) || !(rate > 0.0)) return 1.0;
  double x = amount / rate;
  if (x >= 40.0) return 1.0;
  double p = -expm1(-x);
  return p > 0.0 ? (1.0 / p) : 1.0;
}

static inline uint64_t jyt_opt_unbiased_estimate_u64(uint64_t amount, double rate) {
  if (amount == 0) return 0;
  double w = jyt_opt_horvitz_thompson_weight((double)amount, rate);
  double est = (double)amount * w;
  if (est >= (double)UINT64_MAX) return UINT64_MAX;
  return (uint64_t)llround(est);
}

/* -------------------------------------------------------------------------
 * 2. 64-Slot L1-Resident Space-Saving (Stream-Summary) Heavy-Hitter Table
 * ------------------------------------------------------------------------- */

typedef struct {
  uintptr_t keys[JYT_OPT_SKETCH_SLOTS];
  uintptr_t aux_pcs[JYT_OPT_SKETCH_SLOTS];
  uint64_t weights[JYT_OPT_SKETCH_SLOTS];
  uint64_t errors[JYT_OPT_SKETCH_SLOTS];
  uint64_t samples[JYT_OPT_SKETCH_SLOTS];
  uint32_t used;
  uint32_t last_idx;
  uint64_t total_weight;
  uint64_t total_samples;
} JytOptSpaceSaving;

static inline void jyt_opt_ss_init(JytOptSpaceSaving *ss) {
  if (ss) memset(ss, 0, sizeof(*ss));
}

static inline uint64_t jyt_opt_sat_add_u64(uint64_t a, uint64_t b) {
  return (UINT64_MAX - a < b) ? UINT64_MAX : (a + b);
}

static inline void jyt_opt_ss_observe(JytOptSpaceSaving *ss, uintptr_t key,
                                      uintptr_t aux_pc, uint64_t weight,
                                      uint64_t sample_count) {
  if (!ss || key == 0 || weight == 0) return;
  ss->total_weight = jyt_opt_sat_add_u64(ss->total_weight, weight);
  ss->total_samples = jyt_opt_sat_add_u64(ss->total_samples, sample_count);

  uint32_t n = ss->used;
  uint32_t last = ss->last_idx;
  if (__builtin_expect(last < n && ss->keys[last] == key, 1)) {
    ss->weights[last] = jyt_opt_sat_add_u64(ss->weights[last], weight);
    ss->samples[last] = jyt_opt_sat_add_u64(ss->samples[last], sample_count);
    if (ss->aux_pcs[last] == 0 && aux_pc != 0) ss->aux_pcs[last] = aux_pc;
    return;
  }
  for (uint32_t i = 0; i < n; i++) {
    if (ss->keys[i] == key) {
      ss->weights[i] = jyt_opt_sat_add_u64(ss->weights[i], weight);
      ss->samples[i] = jyt_opt_sat_add_u64(ss->samples[i], sample_count);
      if (ss->aux_pcs[i] == 0 && aux_pc != 0) ss->aux_pcs[i] = aux_pc;
      ss->last_idx = i;
      return;
    }
  }
  if (n < JYT_OPT_SKETCH_SLOTS) {
    ss->keys[n] = key;
    ss->aux_pcs[n] = aux_pc;
    ss->weights[n] = weight;
    ss->errors[n] = 0;
    ss->samples[n] = sample_count;
    ss->used = n + 1u;
    ss->last_idx = n;
    return;
  }
  uint32_t min_idx = 0;
  uint64_t min_w = ss->weights[0];
  for (uint32_t i = 1; i < JYT_OPT_SKETCH_SLOTS; i++) {
    if (ss->weights[i] < min_w) {
      min_w = ss->weights[i];
      min_idx = i;
    }
  }
  ss->keys[min_idx] = key;
  ss->aux_pcs[min_idx] = aux_pc;
  ss->errors[min_idx] = min_w;
  ss->weights[min_idx] = jyt_opt_sat_add_u64(min_w, weight);
  ss->samples[min_idx] = sample_count;
  ss->last_idx = min_idx;
}

static inline void jyt_opt_ss_merge(JytOptSpaceSaving *dst,
                                    const JytOptSpaceSaving *src) {
  if (!dst || !src || src->used == 0) return;
  typedef struct {
    uintptr_t key;
    uintptr_t aux_pc;
    uint64_t weight;
    uint64_t error;
    uint64_t samples;
  } MergedItem;
  MergedItem comb[JYT_OPT_SKETCH_SLOTS * 2u];
  uint32_t count = 0;

  uint64_t min_dst = 0;
  if (dst->used == JYT_OPT_SKETCH_SLOTS) {
    min_dst = dst->weights[0];
    for (uint32_t i = 1; i < JYT_OPT_SKETCH_SLOTS; i++) {
      if (dst->weights[i] < min_dst) min_dst = dst->weights[i];
    }
  }
  uint64_t min_src = 0;
  if (src->used == JYT_OPT_SKETCH_SLOTS) {
    min_src = src->weights[0];
    for (uint32_t i = 1; i < JYT_OPT_SKETCH_SLOTS; i++) {
      if (src->weights[i] < min_src) min_src = src->weights[i];
    }
  }

  for (uint32_t i = 0; i < dst->used; i++) {
    comb[count].key = dst->keys[i];
    comb[count].aux_pc = dst->aux_pcs[i];
    comb[count].weight = dst->weights[i];
    comb[count].error = jyt_opt_sat_add_u64(dst->errors[i], min_src);
    comb[count].samples = dst->samples[i];
    count++;
  }
  for (uint32_t j = 0; j < src->used; j++) {
    uintptr_t k = src->keys[j];
    int found = 0;
    for (uint32_t i = 0; i < dst->used; i++) {
      if (comb[i].key == k) {
        comb[i].weight = jyt_opt_sat_add_u64(dst->weights[i], src->weights[j]);
        comb[i].error = jyt_opt_sat_add_u64(dst->errors[i], src->errors[j]);
        comb[i].samples = jyt_opt_sat_add_u64(dst->samples[i], src->samples[j]);
        if (comb[i].aux_pc == 0) comb[i].aux_pc = src->aux_pcs[j];
        found = 1;
        break;
      }
    }
    if (!found) {
      comb[count].key = k;
      comb[count].aux_pc = src->aux_pcs[j];
      comb[count].weight = src->weights[j];
      comb[count].error = jyt_opt_sat_add_u64(src->errors[j], min_dst);
      comb[count].samples = src->samples[j];
      count++;
    }
  }

  /* Insertion-sort descending by weight (ties broken by samples, then key). */
  for (uint32_t i = 1; i < count; i++) {
    MergedItem cur = comb[i];
    uint32_t p = i;
    while (p > 0 &&
           (cur.weight > comb[p - 1].weight ||
            (cur.weight == comb[p - 1].weight && cur.samples > comb[p - 1].samples))) {
      comb[p] = comb[p - 1];
      p--;
    }
    comb[p] = cur;
  }

  uint32_t keep = count < JYT_OPT_SKETCH_SLOTS ? count : JYT_OPT_SKETCH_SLOTS;
  uint64_t tot_w = jyt_opt_sat_add_u64(dst->total_weight, src->total_weight);
  uint64_t tot_s = jyt_opt_sat_add_u64(dst->total_samples, src->total_samples);
  memset(dst, 0, sizeof(*dst));
  dst->used = keep;
  dst->total_weight = tot_w;
  dst->total_samples = tot_s;
  for (uint32_t i = 0; i < keep; i++) {
    dst->keys[i] = comb[i].key;
    dst->aux_pcs[i] = comb[i].aux_pc;
    dst->weights[i] = comb[i].weight;
    dst->errors[i] = comb[i].error;
    dst->samples[i] = comb[i].samples;
  }
}

static inline size_t jyt_opt_ss_top_indices(const JytOptSpaceSaving *ss,
                                            size_t *out_indices, size_t max_k) {
  if (!ss || !out_indices || ss->used == 0 || max_k == 0) return 0;
  size_t order[JYT_OPT_SKETCH_SLOTS];
  size_t n = ss->used;
  for (size_t i = 0; i < n; i++) order[i] = i;
  for (size_t i = 1; i < n; i++) {
    size_t idx = order[i];
    size_t p = i;
    while (p > 0) {
      size_t prev = order[p - 1];
      if (ss->weights[idx] > ss->weights[prev] ||
          (ss->weights[idx] == ss->weights[prev] && ss->samples[idx] > ss->samples[prev])) {
        order[p] = prev;
        p--;
      } else {
        break;
      }
    }
    order[p] = idx;
  }
  size_t out_n = n < max_k ? n : max_k;
  memcpy(out_indices, order, out_n * sizeof(size_t));
  return out_n;
}

/* -------------------------------------------------------------------------
 * 3. IC Slow-Path Heavy-Hitter Table + 64-Bit Shape Cardinality Sketch
 * ------------------------------------------------------------------------- */

typedef enum {
  JYT_OPT_IC_UNSHAPED = 0,
  JYT_OPT_IC_MONOMORPHIC = 1,
  JYT_OPT_IC_POLYMORPHIC = 2,
  JYT_OPT_IC_MEGAMORPHIC = 3
} JytOptIcKind;

typedef struct {
  uintptr_t ic_keys[JYT_OPT_SKETCH_SLOTS];
  uintptr_t caller_pcs[JYT_OPT_SKETCH_SLOTS];
  uint64_t misses[JYT_OPT_SKETCH_SLOTS];
  uint64_t errors[JYT_OPT_SKETCH_SLOTS];
  uint64_t shape_bitmaps[JYT_OPT_SKETCH_SLOTS];
  char field_names[JYT_OPT_SKETCH_SLOTS][JYT_OPT_IC_FIELD_MAX];
  uint32_t used;
  uint32_t last_idx;
  uint32_t min_idx;
  uint8_t min_valid;
  uint64_t total_misses;
} JytOptIcSketch;

static inline uint64_t jyt_opt_ic_shape_bit(uint32_t shape_id) {
  if (shape_id == 0) return 0ULL;
  return 1ULL << (((uint64_t)shape_id * 0x9e3779b97f4a7c15ULL) >> 58);
}

static inline int jyt_opt_ic_popcount(uint64_t shape_bitmap) {
  return __builtin_popcountll((unsigned long long)shape_bitmap);
}

static inline JytOptIcKind jyt_opt_ic_classify(uint64_t shape_bitmap) {
  int pop = jyt_opt_ic_popcount(shape_bitmap);
  if (pop == 0) return JYT_OPT_IC_UNSHAPED;
  if (pop == 1) return JYT_OPT_IC_MONOMORPHIC;
  if (pop < 8) return JYT_OPT_IC_POLYMORPHIC;
  return JYT_OPT_IC_MEGAMORPHIC;
}

static inline const char *jyt_opt_ic_kind_name(JytOptIcKind kind) {
  switch (kind) {
  case JYT_OPT_IC_MONOMORPHIC: return "monomorphic";
  case JYT_OPT_IC_POLYMORPHIC: return "polymorphic";
  case JYT_OPT_IC_MEGAMORPHIC: return "megamorphic";
  default: return "unshaped";
  }
}

/* Whang, Vander-Zanden & Taylor (1990) Linear Counting over 64-bit bitmap. */
static inline double jyt_opt_ic_estimate_shapes(uint64_t shape_bitmap) {
  int pop = jyt_opt_ic_popcount(shape_bitmap);
  if (pop <= 1) return (double)pop;
  if (pop >= 64) return 64.0 * log(64.0);
  return -64.0 * log((double)(64 - pop) / 64.0);
}

static inline void jyt_opt_ic_copy_field(char dst[JYT_OPT_IC_FIELD_MAX],
                                         const char *src, size_t len) {
  if (!src || len == 0) {
    dst[0] = '\0';
    return;
  }
  size_t copy_n = len < (JYT_OPT_IC_FIELD_MAX - 1u) ? len : (JYT_OPT_IC_FIELD_MAX - 1u);
  for (size_t i = 0; i < copy_n; i++) {
    unsigned char ch = (unsigned char)src[i];
    dst[i] = (ch >= 32u && ch < 127u && ch != ' ' && ch != '\t') ? (char)ch : '_';
  }
  dst[copy_n] = '\0';
}

static inline void jyt_opt_ic_init(JytOptIcSketch *sk) {
  if (sk) memset(sk, 0, sizeof(*sk));
}

static inline void jyt_opt_ic_observe(JytOptIcSketch *sk, uintptr_t ic_addr,
                                      uintptr_t caller_pc, uint32_t shape_id,
                                      const char *field_key, size_t field_key_len) {
  if (!sk || ic_addr == 0) return;
  sk->total_misses = jyt_opt_sat_add_u64(sk->total_misses, 1);
  uint64_t bit = jyt_opt_ic_shape_bit(shape_id);

  uint32_t n = sk->used;
  uint32_t last = sk->last_idx;
  if (__builtin_expect(last < n && sk->ic_keys[last] == ic_addr, 1)) {
    sk->misses[last] = jyt_opt_sat_add_u64(sk->misses[last], 1);
    sk->shape_bitmaps[last] |= bit;
    if (sk->min_valid && sk->min_idx == last) sk->min_valid = 0;
    return;
  }
  for (uint32_t i = 0; i < n; i++) {
    if (sk->ic_keys[i] == ic_addr) {
      sk->misses[i] = jyt_opt_sat_add_u64(sk->misses[i], 1);
      sk->shape_bitmaps[i] |= bit;
      if (sk->caller_pcs[i] == 0 && caller_pc != 0) sk->caller_pcs[i] = caller_pc;
      sk->last_idx = i;
      if (sk->min_valid && sk->min_idx == i) sk->min_valid = 0;
      return;
    }
  }
  if (n < JYT_OPT_SKETCH_SLOTS) {
    sk->ic_keys[n] = ic_addr;
    sk->caller_pcs[n] = caller_pc;
    sk->misses[n] = 1;
    sk->errors[n] = 0;
    sk->shape_bitmaps[n] = bit;
    jyt_opt_ic_copy_field(sk->field_names[n], field_key, field_key_len);
    sk->used = n + 1u;
    sk->last_idx = n;
    sk->min_valid = 0;
    return;
  }
  uint32_t min_idx = sk->min_idx;
  uint64_t min_m;
  if (sk->min_valid && min_idx < JYT_OPT_SKETCH_SLOTS) {
    min_m = sk->misses[min_idx];
  } else {
    min_idx = 0;
    min_m = sk->misses[0];
    for (uint32_t i = 1; i < JYT_OPT_SKETCH_SLOTS; i++) {
      if (sk->misses[i] < min_m) {
        min_m = sk->misses[i];
        min_idx = i;
      }
    }
    sk->min_idx = min_idx;
    sk->min_valid = 1;
  }
  sk->ic_keys[min_idx] = ic_addr;
  sk->caller_pcs[min_idx] = caller_pc;
  sk->errors[min_idx] = min_m;
  sk->misses[min_idx] = jyt_opt_sat_add_u64(min_m, 1);
  sk->shape_bitmaps[min_idx] = bit;
  jyt_opt_ic_copy_field(sk->field_names[min_idx], field_key, field_key_len);
  sk->last_idx = min_idx;
  sk->min_valid = 0;
}

static inline void jyt_opt_ic_merge(JytOptIcSketch *dst, const JytOptIcSketch *src) {
  if (!dst || !src || src->used == 0) return;
  typedef struct {
    uintptr_t ic_key;
    uintptr_t caller_pc;
    uint64_t misses;
    uint64_t error;
    uint64_t shape_bitmap;
    char field_name[JYT_OPT_IC_FIELD_MAX];
  } MergedIc;
  MergedIc comb[JYT_OPT_SKETCH_SLOTS * 2u];
  uint32_t count = 0;

  uint64_t min_dst = 0;
  if (dst->used == JYT_OPT_SKETCH_SLOTS) {
    min_dst = dst->misses[0];
    for (uint32_t i = 1; i < JYT_OPT_SKETCH_SLOTS; i++) {
      if (dst->misses[i] < min_dst) min_dst = dst->misses[i];
    }
  }
  uint64_t min_src = 0;
  if (src->used == JYT_OPT_SKETCH_SLOTS) {
    min_src = src->misses[0];
    for (uint32_t i = 1; i < JYT_OPT_SKETCH_SLOTS; i++) {
      if (src->misses[i] < min_src) min_src = src->misses[i];
    }
  }

  for (uint32_t i = 0; i < dst->used; i++) {
    comb[count].ic_key = dst->ic_keys[i];
    comb[count].caller_pc = dst->caller_pcs[i];
    comb[count].misses = dst->misses[i];
    comb[count].error = jyt_opt_sat_add_u64(dst->errors[i], min_src);
    comb[count].shape_bitmap = dst->shape_bitmaps[i];
    memcpy(comb[count].field_name, dst->field_names[i], JYT_OPT_IC_FIELD_MAX);
    count++;
  }
  for (uint32_t j = 0; j < src->used; j++) {
    uintptr_t k = src->ic_keys[j];
    int found = 0;
    for (uint32_t i = 0; i < dst->used; i++) {
      if (comb[i].ic_key == k) {
        comb[i].misses = jyt_opt_sat_add_u64(dst->misses[i], src->misses[j]);
        comb[i].error = jyt_opt_sat_add_u64(dst->errors[i], src->errors[j]);
        comb[i].shape_bitmap |= src->shape_bitmaps[j];
        if (comb[i].caller_pc == 0) comb[i].caller_pc = src->caller_pcs[j];
        if (comb[i].field_name[0] == '\0') {
          memcpy(comb[i].field_name, src->field_names[j], JYT_OPT_IC_FIELD_MAX);
        }
        found = 1;
        break;
      }
    }
    if (!found) {
      comb[count].ic_key = k;
      comb[count].caller_pc = src->caller_pcs[j];
      comb[count].misses = src->misses[j];
      comb[count].error = jyt_opt_sat_add_u64(src->errors[j], min_dst);
      comb[count].shape_bitmap = src->shape_bitmaps[j];
      memcpy(comb[count].field_name, src->field_names[j], JYT_OPT_IC_FIELD_MAX);
      count++;
    }
  }

  for (uint32_t i = 1; i < count; i++) {
    MergedIc cur = comb[i];
    uint32_t p = i;
    while (p > 0 && cur.misses > comb[p - 1].misses) {
      comb[p] = comb[p - 1];
      p--;
    }
    comb[p] = cur;
  }

  uint32_t keep = count < JYT_OPT_SKETCH_SLOTS ? count : JYT_OPT_SKETCH_SLOTS;
  uint64_t tot_m = jyt_opt_sat_add_u64(dst->total_misses, src->total_misses);
  memset(dst, 0, sizeof(*dst));
  dst->used = keep;
  dst->total_misses = tot_m;
  for (uint32_t i = 0; i < keep; i++) {
    dst->ic_keys[i] = comb[i].ic_key;
    dst->caller_pcs[i] = comb[i].caller_pc;
    dst->misses[i] = comb[i].misses;
    dst->errors[i] = comb[i].error;
    dst->shape_bitmaps[i] = comb[i].shape_bitmap;
    memcpy(dst->field_names[i], comb[i].field_name, JYT_OPT_IC_FIELD_MAX);
  }
}

static inline size_t jyt_opt_ic_top_indices(const JytOptIcSketch *sk,
                                            size_t *out_indices, size_t max_k) {
  if (!sk || !out_indices || sk->used == 0 || max_k == 0) return 0;
  size_t order[JYT_OPT_SKETCH_SLOTS];
  size_t n = sk->used;
  for (size_t i = 0; i < n; i++) order[i] = i;
  for (size_t i = 1; i < n; i++) {
    size_t idx = order[i];
    size_t p = i;
    while (p > 0) {
      size_t prev = order[p - 1];
      if (sk->misses[idx] > sk->misses[prev]) {
        order[p] = prev;
        p--;
      } else {
        break;
      }
    }
    order[p] = idx;
  }
  size_t out_n = n < max_k ? n : max_k;
  memcpy(out_indices, order, out_n * sizeof(size_t));
  return out_n;
}

/* -------------------------------------------------------------------------
 * 4. JytDDSketch (alpha = 0.01 relative error, O(1) observe, exact merge)
 * ------------------------------------------------------------------------- */

typedef struct {
  uint64_t bins[JYT_DDSKETCH_BINS];
  uint64_t zero_count;
  uint64_t count;
  double sum;
  double min_value;
  double max_value;
} JytDDSketch;

static inline void jyt_ddsketch_init(JytDDSketch *sk) {
  if (!sk) return;
  memset(sk, 0, sizeof(*sk));
}

static inline int jyt_ddsketch_observe(JytDDSketch *sk, double value) {
  if (!sk || isnan(value) || isinf(value)) return 0;
  if (sk->count == UINT64_MAX) return 0;
  if (sk->count == 0) {
    sk->min_value = value;
    sk->max_value = value;
  } else {
    if (value < sk->min_value) sk->min_value = value;
    if (value > sk->max_value) sk->max_value = value;
  }
  sk->count++;
  sk->sum += value;
  if (value <= 0.0) {
    sk->zero_count++;
    return 1;
  }
  double raw_idx = ceil(log(value) * JYT_DDSKETCH_INV_LN_GAMMA) + (double)JYT_DDSKETCH_OFFSET;
  int idx;
  if (raw_idx <= 0.0) idx = 0;
  else if (raw_idx >= (double)(JYT_DDSKETCH_BINS - 1)) idx = JYT_DDSKETCH_BINS - 1;
  else idx = (int)raw_idx;
  sk->bins[idx]++;
  return 1;
}

static inline int jyt_ddsketch_merge(JytDDSketch *dst, const JytDDSketch *src) {
  if (!dst || !src) return 0;
  if (src->count == 0) return 1;
  if (UINT64_MAX - dst->count < src->count) return 0;
  if (dst->count == 0) {
    dst->min_value = src->min_value;
    dst->max_value = src->max_value;
  } else {
    if (src->min_value < dst->min_value) dst->min_value = src->min_value;
    if (src->max_value > dst->max_value) dst->max_value = src->max_value;
  }
  for (int i = 0; i < JYT_DDSKETCH_BINS; i++) {
    dst->bins[i] += src->bins[i];
  }
  dst->zero_count += src->zero_count;
  dst->count += src->count;
  dst->sum += src->sum;
  return 1;
}

static inline double jyt_ddsketch_quantile(const JytDDSketch *sk, double q) {
  if (!sk || sk->count == 0) return 0.0;
  if (q <= 0.0) return sk->min_value;
  if (q >= 1.0) return sk->max_value;
  uint64_t rank = (uint64_t)floor(q * (double)(sk->count - 1u));
  if (rank < sk->zero_count) {
    return sk->min_value < 0.0 ? sk->min_value : 0.0;
  }
  uint64_t acc = sk->zero_count;
  for (int i = 0; i < JYT_DDSKETCH_BINS; i++) {
    acc += sk->bins[i];
    if (acc > rank) {
      int k = i - JYT_DDSKETCH_OFFSET;
      double est = (2.0 * pow(JYT_DDSKETCH_GAMMA, (double)k)) / (JYT_DDSKETCH_GAMMA + 1.0);
      if (est < sk->min_value) est = sk->min_value;
      if (est > sk->max_value) est = sk->max_value;
      return est;
    }
  }
  return sk->max_value;
}

/* -------------------------------------------------------------------------
 * 5. Per-Thread Optimization Sketch Bundle + Symbolization + Report
 * ------------------------------------------------------------------------- */

#define JYT_OPT_PC_CACHE_SETS 2048u
#define JYT_OPT_PC_CACHE_WAYS 4u
#define JYT_OPT_PC_FLAG_HAS_SYM 1u
#define JYT_OPT_PC_FLAG_INTERNAL_RT 2u
#define JYT_OPT_PC_FLAG_OPT_HELPER 4u

#if defined(__APPLE__) && (defined(__aarch64__) || defined(__x86_64__))
#if defined(__has_feature)
#if !__has_feature(address_sanitizer) && !__has_feature(thread_sanitizer)
#define JYT_OPT_FAST_FP_UNWIND 1
#endif
#elif !defined(__SANITIZE_ADDRESS__) && !defined(__SANITIZE_THREAD__)
#define JYT_OPT_FAST_FP_UNWIND 1
#endif
#endif
#ifndef JYT_OPT_FAST_FP_UNWIND
#define JYT_OPT_FAST_FP_UNWIND 0
#endif

typedef struct {
  uintptr_t pcs[JYT_OPT_PC_CACHE_WAYS];
  uint8_t flags[JYT_OPT_PC_CACHE_WAYS];
  uint8_t next_way;
} JytOptPcCacheSet;

typedef struct JytOptThreadSketch {
  uint64_t rng_state;
  int64_t cow_bytes_countdown;
  int64_t initial_box_countdown;
  uintptr_t stack_low;
  uintptr_t stack_high;
  JytOptPcCacheSet pc_cache[JYT_OPT_PC_CACHE_SETS];
  JytOptSpaceSaving cow_sites;
  JytOptSpaceSaving box_sites;
  JytOptIcSketch ic_miss_sites;
  JytDDSketch cow_copy_bytes_dist;
  void *owner_pool;
  struct JytOptThreadSketch *prev;
  struct JytOptThreadSketch *next;
} JytOptThreadSketch;

static inline void jyt_opt_thread_sketch_init(JytOptThreadSketch *sk, uint64_t seed) {
  if (!sk) return;
  memset(sk, 0, sizeof(*sk));
  sk->rng_state = seed ? seed : 0x9e3779b97f4a7c15ULL;
  (void)jyt_opt_rng_u64(&sk->rng_state);
  sk->cow_bytes_countdown = next_poisson_countdown(&sk->rng_state, JYT_OPT_COW_SAMPLE_RATE_BYTES);
  sk->initial_box_countdown = next_poisson_countdown(&sk->rng_state, JYT_OPT_BOX_SAMPLE_RATE_EVENTS);
}

static inline void jyt_opt_thread_sketch_merge(JytOptThreadSketch *dst,
                                               const JytOptThreadSketch *src) {
  if (!dst || !src) return;
  jyt_opt_ss_merge(&dst->cow_sites, &src->cow_sites);
  jyt_opt_ss_merge(&dst->box_sites, &src->box_sites);
  jyt_opt_ic_merge(&dst->ic_miss_sites, &src->ic_miss_sites);
  (void)jyt_ddsketch_merge(&dst->cow_copy_bytes_dist, &src->cow_copy_bytes_dist);
}

static inline int jyt_opt_is_hey_compiled_symbol(const char *sname) {
  if (!sname) return 0;
  if (sname[0] == '_') sname++;
  if (strncmp(sname, "jyt_fn_", 7) == 0) return 1;
  if (strncmp(sname, "jyt_worker_u", 12) == 0) return 1;
  if (strncmp(sname, "jyt_actor_u", 11) == 0) return 1;
  if (strncmp(sname, "jyt_entry", 9) == 0) return 1;
  if (strncmp(sname, "_hey_callable_entry_", 20) == 0 ||
      strncmp(sname, "__jyt_callable_entry_", 21) == 0) return 1;
  return 0;
}

static inline int jyt_opt_is_internal_runtime_symbol(const char *sname) {
  if (!sname) return 0;
  if (sname[0] == '_') sname++;
  if (jyt_opt_is_hey_compiled_symbol(sname)) return 0;
  return strncmp(sname, "jyt_", 4) == 0;
}

static inline uint8_t jyt_opt_classify_pc_uncached(uintptr_t pc) {
#if JYT_OPT_HAVE_DLADDR
  Dl_info info;
  if (pc != 0 && dladdr((const void *)pc, &info) != 0 && info.dli_sname != NULL) {
    uint8_t flags = JYT_OPT_PC_FLAG_HAS_SYM;
    if (jyt_opt_is_internal_runtime_symbol(info.dli_sname)) {
      flags |= JYT_OPT_PC_FLAG_INTERNAL_RT;
      if (strncmp(info.dli_sname, "jyt_opt_", 8) == 0 ||
          strncmp(info.dli_sname, "_jyt_opt_", 9) == 0) {
        flags |= JYT_OPT_PC_FLAG_OPT_HELPER;
      }
    }
    return flags;
  }
#else
  (void)pc;
#endif
  return 0;
}

static inline uint8_t jyt_opt_classify_pc(JytOptThreadSketch *sk, uintptr_t pc) {
  if (pc == 0) return 0;
  if (sk) {
    size_t set_idx = (size_t)(((uint64_t)pc * 0x9e3779b97f4a7c15ULL) >> 53);
    JytOptPcCacheSet *set = &sk->pc_cache[set_idx];
    for (unsigned int w = 0; w < JYT_OPT_PC_CACHE_WAYS; w++) {
      if (set->pcs[w] == pc) return set->flags[w];
    }
    uint8_t flags = jyt_opt_classify_pc_uncached(pc);
    unsigned int dst = set->next_way & (JYT_OPT_PC_CACHE_WAYS - 1u);
    set->pcs[dst] = pc;
    set->flags[dst] = flags;
    set->next_way = (uint8_t)((dst + 1u) & (JYT_OPT_PC_CACHE_WAYS - 1u));
    return flags;
  }
  return jyt_opt_classify_pc_uncached(pc);
}

static inline int jyt_opt_unwind_frames(const JytOptThreadSketch *sk,
                                        uintptr_t *pcs, int max_n) {
#if JYT_OPT_FAST_FP_UNWIND
  if (sk && sk->stack_high > sk->stack_low) {
    uintptr_t fp = (uintptr_t)__builtin_frame_address(0);
    if (fp >= sk->stack_low && fp + 2u * sizeof(uintptr_t) <= sk->stack_high &&
        (fp & (sizeof(uintptr_t) - 1u)) == 0u) {
      int n = 0;
      while (n < max_n && fp >= sk->stack_low &&
             fp + 2u * sizeof(uintptr_t) <= sk->stack_high &&
             (fp & (sizeof(uintptr_t) - 1u)) == 0u) {
        const uintptr_t *frame = (const uintptr_t *)fp;
        uintptr_t lr = (uintptr_t)__builtin_extract_return_addr((void *)frame[1]);
        if (lr != 0) pcs[n++] = lr;
        uintptr_t next_fp = frame[0];
        if (next_fp <= fp) break;
        fp = next_fp;
      }
      if (n > 0) return n;
    }
  }
#else
  (void)sk;
#endif
#if JYT_OPT_HAVE_BACKTRACE
  {
    void *bt[10];
    int lim = max_n < 9 ? (max_n + 1) : 10;
    int bn = backtrace(bt, lim);
    int out = 0;
    for (int i = 1; i < bn && out < max_n; i++) {
      if (bt[i] != NULL) pcs[out++] = (uintptr_t)bt[i];
    }
    return out;
  }
#else
  (void)pcs;
  (void)max_n;
  return 0;
#endif
}

/* On cold Poisson sample triggers only, walk past internal `jyt_*` C runtime
 * shims using a per-thread 512-entry direct-mapped PC classification cache +
 * bounded frame-pointer unwind (with backtrace() fallback), deferring full
 * string formatting to process exit. */
static inline uintptr_t jyt_opt_resolve_caller_pc(JytOptThreadSketch *sk,
                                                  uintptr_t ret0,
                                                  uintptr_t *out_via_pc) {
  if (out_via_pc) *out_via_pc = ret0;
#if JYT_OPT_HAVE_DLADDR
  {
    uint8_t f0 = jyt_opt_classify_pc(sk, ret0);
    if ((f0 & JYT_OPT_PC_FLAG_HAS_SYM) != 0 &&
        (f0 & JYT_OPT_PC_FLAG_INTERNAL_RT) == 0) {
      return ret0;
    }
  }
  {
    uintptr_t pcs[9];
    int n = jyt_opt_unwind_frames(sk, pcs, 9);
    uintptr_t last_rt = ret0;
    for (int i = 0; i < n; i++) {
      uintptr_t pc = pcs[i];
      uint8_t flags = jyt_opt_classify_pc(sk, pc);
      if ((flags & JYT_OPT_PC_FLAG_HAS_SYM) == 0) continue;
      if ((flags & JYT_OPT_PC_FLAG_INTERNAL_RT) != 0) {
        if ((flags & JYT_OPT_PC_FLAG_OPT_HELPER) == 0) last_rt = pc;
        continue;
      }
      if (out_via_pc) *out_via_pc = last_rt;
      return pc;
    }
  }
#else
  (void)sk;
#endif
  return ret0;
}

static inline void jyt_opt_symbolize_pc(uintptr_t pc, char *buf, size_t buf_sz) {
  if (!buf || buf_sz == 0) return;
  if (pc == 0) {
    snprintf(buf, buf_sz, "<none>");
    return;
  }
#if JYT_OPT_HAVE_DLADDR
  Dl_info info;
  if (dladdr((const void *)pc, &info) != 0) {
    if (info.dli_sname != NULL && info.dli_saddr != NULL) {
      uintptr_t off = pc >= (uintptr_t)info.dli_saddr ? (pc - (uintptr_t)info.dli_saddr) : 0;
      snprintf(buf, buf_sz, "%s+0x%" PRIxPTR, info.dli_sname, off);
      return;
    }
    if (info.dli_fname != NULL && info.dli_fbase != NULL) {
      const char *slash = strrchr(info.dli_fname, '/');
      const char *base = slash ? (slash + 1) : info.dli_fname;
      uintptr_t off = pc >= (uintptr_t)info.dli_fbase ? (pc - (uintptr_t)info.dli_fbase) : 0;
      snprintf(buf, buf_sz, "%s+0x%" PRIxPTR, base, off);
      return;
    }
  }
#endif
  snprintf(buf, buf_sz, "0x%" PRIxPTR, pc);
}

static inline void jyt_opt_write_report(FILE *out, const JytOptThreadSketch *merged,
                                        size_t threads_merged, uint64_t elapsed_ns,
                                        size_t top_k) {
  if (!out || !merged) return;
  if (top_k == 0 || top_k > JYT_OPT_SKETCH_SLOTS) top_k = 10;

  fprintf(out,
          "=== JYT_OPT_PROFILE Probabilistic Optimization Report ===\n"
          "jyt_opt_profile schema=1 threads=%zu elapsed_ms=%.3f "
          "cow_est_bytes=%" PRIu64 " cow_samples=%" PRIu64 " "
          "box_est_events=%" PRIu64 " box_samples=%" PRIu64 " "
          "ic_slow_misses=%" PRIu64 "\n",
          threads_merged, (double)elapsed_ns / 1.0e6,
          merged->cow_sites.total_weight, merged->cow_sites.total_samples,
          merged->box_sites.total_weight, merged->box_sites.total_samples,
          merged->ic_miss_sites.total_misses);

  if (merged->cow_copy_bytes_dist.count > 0) {
    fprintf(out,
            "jyt_opt_cow_ddsketch alpha=0.01 samples=%" PRIu64 " p50=%.1f p95=%.1f p99=%.1f p999=%.1f max=%.1f\n",
            merged->cow_copy_bytes_dist.count,
            jyt_ddsketch_quantile(&merged->cow_copy_bytes_dist, 0.50),
            jyt_ddsketch_quantile(&merged->cow_copy_bytes_dist, 0.95),
            jyt_ddsketch_quantile(&merged->cow_copy_bytes_dist, 0.99),
            jyt_ddsketch_quantile(&merged->cow_copy_bytes_dist, 0.999),
            merged->cow_copy_bytes_dist.max_value);
  }

  size_t idx[JYT_OPT_SKETCH_SLOTS];
  char sym[192];
  char via[128];

  size_t n_cow = jyt_opt_ss_top_indices(&merged->cow_sites, idx, top_k);
  fprintf(out, "-- Top %zu COW Container Copy Sites (rate=%.0fB) --\n",
          n_cow, JYT_OPT_COW_SAMPLE_RATE_BYTES);
  for (size_t r = 0; r < n_cow; r++) {
    size_t i = idx[r];
    jyt_opt_symbolize_pc(merged->cow_sites.keys[i], sym, sizeof(sym));
    jyt_opt_symbolize_pc(merged->cow_sites.aux_pcs[i], via, sizeof(via));
    double share = merged->cow_sites.total_weight > 0
        ? (100.0 * (double)merged->cow_sites.weights[i] / (double)merged->cow_sites.total_weight)
        : 0.0;
    fprintf(out,
            "jyt_opt_cow rank=%zu est_bytes=%" PRIu64 " err_bytes=%" PRIu64
            " samples=%" PRIu64 " share_pct=%.2f caller=%s via=%s\n",
            r + 1, merged->cow_sites.weights[i], merged->cow_sites.errors[i],
            merged->cow_sites.samples[i], share, sym, via);
  }

  size_t n_box = jyt_opt_ss_top_indices(&merged->box_sites, idx, top_k);
  fprintf(out, "-- Top %zu Boxed Value Sites (rate=%.0f) --\n",
          n_box, JYT_OPT_BOX_SAMPLE_RATE_EVENTS);
  for (size_t r = 0; r < n_box; r++) {
    size_t i = idx[r];
    jyt_opt_symbolize_pc(merged->box_sites.keys[i], sym, sizeof(sym));
    jyt_opt_symbolize_pc(merged->box_sites.aux_pcs[i], via, sizeof(via));
    double share = merged->box_sites.total_weight > 0
        ? (100.0 * (double)merged->box_sites.weights[i] / (double)merged->box_sites.total_weight)
        : 0.0;
    fprintf(out,
            "jyt_opt_box rank=%zu est_boxes=%" PRIu64 " err_boxes=%" PRIu64
            " samples=%" PRIu64 " share_pct=%.2f caller=%s via=%s\n",
            r + 1, merged->box_sites.weights[i], merged->box_sites.errors[i],
            merged->box_sites.samples[i], share, sym, via);
  }

  size_t n_ic = jyt_opt_ic_top_indices(&merged->ic_miss_sites, idx, top_k);
  fprintf(out, "-- Top %zu Inline-Cache Slow-Path Miss Sites --\n", n_ic);
  for (size_t r = 0; r < n_ic; r++) {
    size_t i = idx[r];
    uint64_t bmap = merged->ic_miss_sites.shape_bitmaps[i];
    JytOptIcKind kind = jyt_opt_ic_classify(bmap);
    int pop = jyt_opt_ic_popcount(bmap);
    double est_shapes = jyt_opt_ic_estimate_shapes(bmap);
    jyt_opt_symbolize_pc(merged->ic_miss_sites.caller_pcs[i], sym, sizeof(sym));
    const char *fname = merged->ic_miss_sites.field_names[i][0]
        ? merged->ic_miss_sites.field_names[i]
        : "?";
    double share = merged->ic_miss_sites.total_misses > 0
        ? (100.0 * (double)merged->ic_miss_sites.misses[i] / (double)merged->ic_miss_sites.total_misses)
        : 0.0;
    fprintf(out,
            "jyt_opt_ic rank=%zu misses=%" PRIu64 " err_misses=%" PRIu64
            " share_pct=%.2f state=%s shape_bits=%d est_shapes=%.1f field=%s ic=0x%" PRIxPTR " caller=%s\n",
            r + 1, merged->ic_miss_sites.misses[i], merged->ic_miss_sites.errors[i],
            share, jyt_opt_ic_kind_name(kind), pop, est_shapes, fname,
            merged->ic_miss_sites.ic_keys[i], sym);
  }
  fflush(out);
}

#endif /* JYT_OPT_SKETCH_H */
