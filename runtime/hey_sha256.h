// SPDX-License-Identifier: Apache-2.0
#ifndef HEY_SHA256_H
#define HEY_SHA256_H

/* Self-contained C11 FIPS 180-4 SHA-256 implementation for zero-OpenSSL startup. */

#include <stddef.h>
#include <stdint.h>
#if !defined(HEY_DRIVER_WIN32_NOSDK) || !HEY_DRIVER_WIN32_NOSDK
#include <string.h>
#endif

typedef struct {
  uint32_t h[8];
  uint64_t total_bytes;
  size_t buf_len;
  unsigned char buf[64];
} HeySha256State;

static inline uint32_t hey_sha256_rotr32(uint32_t value, unsigned int shift) {
  return (value >> shift) | (value << (32U - shift));
}

static inline void hey_sha256_transform_block(HeySha256State *state, const unsigned char block[64]) {
  static const uint32_t k[64] = {
    0x428a2f98U, 0x71374491U, 0xb5c0fbcfU, 0xe9b5dba5U, 0x3956c25bU, 0x59f111f1U, 0x923f82a4U, 0xab1c5ed5U,
    0xd807aa98U, 0x12835b01U, 0x243185beU, 0x550c7dc3U, 0x72be5d74U, 0x80deb1feU, 0x9bdc06a7U, 0xc19bf174U,
    0xe49b69c1U, 0xefbe4786U, 0x0fc19dc6U, 0x240ca1ccU, 0x2de92c6fU, 0x4a7484aaU, 0x5cb0a9dcU, 0x76f988daU,
    0x983e5152U, 0xa831c66dU, 0xb00327c8U, 0xbf597fc7U, 0xc6e00bf3U, 0xd5a79147U, 0x06ca6351U, 0x14292967U,
    0x27b70a85U, 0x2e1b2138U, 0x4d2c6dfcU, 0x53380d13U, 0x650a7354U, 0x766a0abbU, 0x81c2c92eU, 0x92722c85U,
    0xa2bfe8a1U, 0xa81a664bU, 0xc24b8b70U, 0xc76c51a3U, 0xd192e819U, 0xd6990624U, 0xf40e3585U, 0x106aa070U,
    0x19a4c116U, 0x1e376c08U, 0x2748774cU, 0x34b0bcb5U, 0x391c0cb3U, 0x4ed8aa4aU, 0x5b9cca4fU, 0x682e6ff3U,
    0x748f82eeU, 0x78a5636fU, 0x84c87814U, 0x8cc70208U, 0x90befffaU, 0xa4506cebU, 0xbef9a3f7U, 0xc67178f2U
  };
  uint32_t w[64];
  for (unsigned int i = 0; i < 16U; i++) {
    w[i] = ((uint32_t)block[i * 4U] << 24U) |
           ((uint32_t)block[i * 4U + 1U] << 16U) |
           ((uint32_t)block[i * 4U + 2U] << 8U) |
           ((uint32_t)block[i * 4U + 3U]);
  }
  for (unsigned int i = 16U; i < 64U; i++) {
    uint32_t s0 = hey_sha256_rotr32(w[i - 15U], 7U) ^ hey_sha256_rotr32(w[i - 15U], 18U) ^ (w[i - 15U] >> 3U);
    uint32_t s1 = hey_sha256_rotr32(w[i - 2U], 17U) ^ hey_sha256_rotr32(w[i - 2U], 19U) ^ (w[i - 2U] >> 10U);
    w[i] = w[i - 16U] + s0 + w[i - 7U] + s1;
  }
  uint32_t a = state->h[0];
  uint32_t b = state->h[1];
  uint32_t c = state->h[2];
  uint32_t d = state->h[3];
  uint32_t e = state->h[4];
  uint32_t f = state->h[5];
  uint32_t g = state->h[6];
  uint32_t h = state->h[7];
  for (unsigned int i = 0; i < 64U; i++) {
    uint32_t s1 = hey_sha256_rotr32(e, 6U) ^ hey_sha256_rotr32(e, 11U) ^ hey_sha256_rotr32(e, 25U);
    uint32_t ch = (e & f) ^ ((~e) & g);
    uint32_t temp1 = h + s1 + ch + k[i] + w[i];
    uint32_t s0 = hey_sha256_rotr32(a, 2U) ^ hey_sha256_rotr32(a, 13U) ^ hey_sha256_rotr32(a, 22U);
    uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
    uint32_t temp2 = s0 + maj;
    h = g;
    g = f;
    f = e;
    e = d + temp1;
    d = c;
    c = b;
    b = a;
    a = temp1 + temp2;
  }
  state->h[0] += a;
  state->h[1] += b;
  state->h[2] += c;
  state->h[3] += d;
  state->h[4] += e;
  state->h[5] += f;
  state->h[6] += g;
  state->h[7] += h;
}

static inline void hey_sha256_state_init(HeySha256State *state) {
  state->h[0] = 0x6a09e667U;
  state->h[1] = 0xbb67ae85U;
  state->h[2] = 0x3c6ef372U;
  state->h[3] = 0xa54ff53aU;
  state->h[4] = 0x510e527fU;
  state->h[5] = 0x9b05688cU;
  state->h[6] = 0x1f83d9abU;
  state->h[7] = 0x5be0cd19U;
  state->total_bytes = 0;
  state->buf_len = 0;
}

static inline void hey_sha256_state_update(HeySha256State *state, const void *data, size_t len) {
  if (len == 0) {
    return;
  }
  const unsigned char *bytes = (const unsigned char *)data;
  state->total_bytes += (uint64_t)len;
  if (state->buf_len > 0) {
    size_t want = 64U - state->buf_len;
    if (len < want) {
      memcpy(state->buf + state->buf_len, bytes, len);
      state->buf_len += len;
      return;
    }
    memcpy(state->buf + state->buf_len, bytes, want);
    hey_sha256_transform_block(state, state->buf);
    bytes += want;
    len -= want;
    state->buf_len = 0;
  }
  while (len >= 64U) {
    hey_sha256_transform_block(state, bytes);
    bytes += 64U;
    len -= 64U;
  }
  if (len > 0) {
    memcpy(state->buf, bytes, len);
    state->buf_len = len;
  }
}

static inline void hey_sha256_state_final(HeySha256State *state, unsigned char digest[32]) {
  uint64_t total_bits = state->total_bytes * 8ULL;
  state->buf[state->buf_len++] = 0x80U;
  if (state->buf_len > 56U) {
    memset(state->buf + state->buf_len, 0, 64U - state->buf_len);
    hey_sha256_transform_block(state, state->buf);
    state->buf_len = 0;
  }
  memset(state->buf + state->buf_len, 0, 56U - state->buf_len);
  for (unsigned int i = 0; i < 8U; i++) {
    state->buf[56U + i] = (unsigned char)(total_bits >> (56U - i * 8U));
  }
  hey_sha256_transform_block(state, state->buf);
  for (unsigned int i = 0; i < 8U; i++) {
    digest[i * 4U] = (unsigned char)(state->h[i] >> 24U);
    digest[i * 4U + 1U] = (unsigned char)(state->h[i] >> 16U);
    digest[i * 4U + 2U] = (unsigned char)(state->h[i] >> 8U);
    digest[i * 4U + 3U] = (unsigned char)(state->h[i]);
  }
}

static inline void hey_sha256_digest_to_hex(const unsigned char digest[32], char output[65]) {
  static const char hex[] = "0123456789abcdef";
  for (unsigned int i = 0; i < 32U; i++) {
    output[i * 2U] = hex[digest[i] >> 4U];
    output[i * 2U + 1U] = hex[digest[i] & 0x0fU];
  }
  output[64] = '\0';
}

static inline void hey_sha256_data_hex(const void *data, size_t len, char output[65]) {
  HeySha256State state;
  unsigned char digest[32];
  hey_sha256_state_init(&state);
  hey_sha256_state_update(&state, data, len);
  hey_sha256_state_final(&state, digest);
  hey_sha256_digest_to_hex(digest, output);
}

#endif
