// SPDX-License-Identifier: Apache-2.0
#include "hey_rt_internal.h"


static const uint32_t hey_sha256_k[64] = {
    0x428a2f98U, 0x71374491U, 0xb5c0fbcfU, 0xe9b5dba5U, 0x3956c25bU, 0x59f111f1U, 0x923f82a4U, 0xab1c5ed5U,
    0xd807aa98U, 0x12835b01U, 0x243185beU, 0x550c7dc3U, 0x72be5d74U, 0x80deb1feU, 0x9bdc06a7U, 0xc19bf174U,
    0xe49b69c1U, 0xefbe4786U, 0x0fc19dc6U, 0x240ca1ccU, 0x2de92c6fU, 0x4a7484aaU, 0x5cb0a9dcU, 0x76f988daU,
    0x983e5152U, 0xa831c66dU, 0xb00327c8U, 0xbf597fc7U, 0xc6e00bf3U, 0xd5a79147U, 0x06ca6351U, 0x14292967U,
    0x27b70a85U, 0x2e1b2138U, 0x4d2c6dfcU, 0x53380d13U, 0x650a7354U, 0x766a0abbU, 0x81c2c92eU, 0x92722c85U,
    0xa2bfe8a1U, 0xa81a664bU, 0xc24b8b70U, 0xc76c51a3U, 0xd192e819U, 0xd6990624U, 0xf40e3585U, 0x106aa070U,
    0x19a4c116U, 0x1e376c08U, 0x2748774cU, 0x34b0bcb5U, 0x391c0cb3U, 0x4ed8aa4aU, 0x5b9cca4fU, 0x682e6ff3U,
    0x748f82eeU, 0x78a5636fU, 0x84c87814U, 0x8cc70208U, 0x90befffaU, 0xa4506cebU, 0xbef9a3f7U, 0xc67178f2U
};

/* SHA-256 over whole 64-byte blocks. Content hashing sits on hot paths -- `hey <file.hey>` verifies every stamped
 * source and compiler file by content on each warm start -- so where the CPU has the ARMv8 SHA-256
 * instructions (every Apple Silicon Mac, and any aarch64 build with +sha2) they do the rounds. Elsewhere the
 * portable rounds below run; both produce the same digest. */
#if defined(__aarch64__) && defined(__ARM_FEATURE_SHA2)
#include <arm_neon.h>
static void hey_sha256_blocks(uint32_t state[8], const unsigned char *data, size_t blocks) {
  uint32x4_t abcd = vld1q_u32(&state[0]);
  uint32x4_t efgh = vld1q_u32(&state[4]);
  while (blocks-- > 0) {
    uint32x4_t abcd_saved = abcd;
    uint32x4_t efgh_saved = efgh;
    uint32x4_t msg[4];
    for (int i = 0; i < 4; i++) {
      msg[i] = vreinterpretq_u32_u8(vrev32q_u8(vld1q_u8(data + i * 16)));
    }
    for (int i = 0; i < 16; i++) {
      uint32x4_t words = vaddq_u32(msg[i & 3], vld1q_u32(&hey_sha256_k[i * 4]));
      uint32x4_t abcd_before = abcd;
      abcd = vsha256hq_u32(abcd, efgh, words);
      efgh = vsha256h2q_u32(efgh, abcd_before, words);
      if (i < 12) {
        msg[i & 3] = vsha256su1q_u32(vsha256su0q_u32(msg[i & 3], msg[(i + 1) & 3]), msg[(i + 2) & 3], msg[(i + 3) & 3]);
      }
    }
    abcd = vaddq_u32(abcd, abcd_saved);
    efgh = vaddq_u32(efgh, efgh_saved);
    data += 64;
  }
  vst1q_u32(&state[0], abcd);
  vst1q_u32(&state[4], efgh);
}
#else
static uint32_t hey_sha256_rotr(uint32_t value, uint32_t amount) {
  return (value >> amount) | (value << (32U - amount));
}

static void hey_sha256_block_portable(uint32_t state[8], const unsigned char data[64]) {
  const uint32_t *k = hey_sha256_k;
  uint32_t m[64];
  for (int i = 0; i < 16; i++) {
    m[i] = ((uint32_t)data[i * 4] << 24) | ((uint32_t)data[i * 4 + 1] << 16) | ((uint32_t)data[i * 4 + 2] << 8) | (uint32_t)data[i * 4 + 3];
  }
  for (int i = 16; i < 64; i++) {
    uint32_t s0 = hey_sha256_rotr(m[i - 15], 7) ^ hey_sha256_rotr(m[i - 15], 18) ^ (m[i - 15] >> 3);
    uint32_t s1 = hey_sha256_rotr(m[i - 2], 17) ^ hey_sha256_rotr(m[i - 2], 19) ^ (m[i - 2] >> 10);
    m[i] = m[i - 16] + s0 + m[i - 7] + s1;
  }
  uint32_t a = state[0], b = state[1], c = state[2], d = state[3];
  uint32_t e = state[4], f = state[5], g = state[6], h = state[7];
  for (int i = 0; i < 64; i++) {
    uint32_t s1 = hey_sha256_rotr(e, 6) ^ hey_sha256_rotr(e, 11) ^ hey_sha256_rotr(e, 25);
    uint32_t ch = (e & f) ^ ((~e) & g);
    uint32_t temp1 = h + s1 + ch + k[i] + m[i];
    uint32_t s0 = hey_sha256_rotr(a, 2) ^ hey_sha256_rotr(a, 13) ^ hey_sha256_rotr(a, 22);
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
  state[0] += a; state[1] += b; state[2] += c; state[3] += d;
  state[4] += e; state[5] += f; state[6] += g; state[7] += h;
}

static void hey_sha256_blocks(uint32_t state[8], const unsigned char *data, size_t blocks) {
  for (size_t i = 0; i < blocks; i++) {
    hey_sha256_block_portable(state, data + i * 64);
  }
}
#endif

static void hey_sha256_transform(HeySha256Ctx *ctx, const unsigned char data[64]) {
  hey_sha256_blocks(ctx->state, data, 1);
}

static void hey_sha256_init(HeySha256Ctx *ctx) {
  ctx->datalen = 0;
  ctx->bitlen = 0;
  ctx->state[0] = 0x6a09e667U; ctx->state[1] = 0xbb67ae85U; ctx->state[2] = 0x3c6ef372U; ctx->state[3] = 0xa54ff53aU;
  ctx->state[4] = 0x510e527fU; ctx->state[5] = 0x9b05688cU; ctx->state[6] = 0x1f83d9abU; ctx->state[7] = 0x5be0cd19U;
}

/* Top up a partial block, hash every whole block straight from the caller's buffer, keep the tail. */
static void hey_sha256_update(HeySha256Ctx *ctx, const unsigned char *data, size_t len) {
  if (!ctx || (!data && len > 0)) return;
  if (ctx->datalen > 0) {
    size_t take = 64 - ctx->datalen;
    if (take > len) take = len;
    memcpy(ctx->data + ctx->datalen, data, take);
    ctx->datalen += take;
    data += take;
    len -= take;
    if (ctx->datalen < 64) return;
    hey_sha256_transform(ctx, ctx->data);
    ctx->bitlen += 512;
    ctx->datalen = 0;
  }
  size_t blocks = len / 64;
  if (blocks > 0) {
    hey_sha256_blocks(ctx->state, data, blocks);
    ctx->bitlen += (uint64_t)blocks * 512ULL;
    data += blocks * 64;
    len -= blocks * 64;
  }
  if (len > 0) {
    memcpy(ctx->data, data, len);
    ctx->datalen = len;
  }
}

static void hey_sha256_final(HeySha256Ctx *ctx, unsigned char hash[32]) {
  size_t i = ctx->datalen;
  ctx->data[i++] = 0x80;
  if (i > 56) {
    while (i < 64) ctx->data[i++] = 0x00;
    hey_sha256_transform(ctx, ctx->data);
    memset(ctx->data, 0, 56);
  } else {
    while (i < 56) ctx->data[i++] = 0x00;
  }
  ctx->bitlen += (uint64_t)ctx->datalen * 8ULL;
  for (int j = 0; j < 8; j++) ctx->data[63 - j] = (unsigned char)(ctx->bitlen >> (8 * j));
  hey_sha256_transform(ctx, ctx->data);
  for (int j = 0; j < 8; j++) {
    hash[j * 4] = (unsigned char)(ctx->state[j] >> 24);
    hash[j * 4 + 1] = (unsigned char)(ctx->state[j] >> 16);
    hash[j * 4 + 2] = (unsigned char)(ctx->state[j] >> 8);
    hash[j * 4 + 3] = (unsigned char)(ctx->state[j]);
  }
}

static void hey_sha256_hex_from_bytes(const unsigned char *data, size_t len, char out[65]) {
  static const char hex[] = "0123456789abcdef";
  HeySha256Ctx ctx;
  unsigned char digest[32];
  hey_sha256_init(&ctx);
  hey_sha256_update(&ctx, data, len);
  hey_sha256_final(&ctx, digest);
  for (int i = 0; i < 32; i++) {
    out[i * 2] = hex[digest[i] >> 4];
    out[i * 2 + 1] = hex[digest[i] & 0x0f];
  }
  out[64] = '\0';
}

/* --- crypto primitives that are NOT a TLS library ------------------------------------------
 * Wiping and SHA-256 are target-neutral in-tree operations. Secure random and constant-time compare
 * come from the platform seam when one is available, otherwise from OpenSSL. Keeping this boundary
 * independent from TLS/KDF/AEAD lets Android and constrained Apple targets compile the runtime
 * without importing a foreign crypto library. */

/* memset through a volatile pointer: the compiler may not treat the store as dead, which is the
 * entire contract OPENSSL_cleanse was being called for. */
HEY_RT_INTERNAL void hey_secure_cleanse(void *data, size_t length) {
  if (!data || !length) return;
  volatile unsigned char *p = (volatile unsigned char *)data;
  while (length--) *p++ = 0;
}

static void hey_hmac_sha256_two_part(const unsigned char *key, size_t key_len,
                                     const unsigned char *first, size_t first_len,
                                     const unsigned char *second, size_t second_len,
                                     unsigned char out[32]) {
  unsigned char key_block[64] = {0};
  unsigned char inner_pad[64];
  unsigned char outer_pad[64];
  unsigned char inner_digest[32];
  if (key_len > sizeof(key_block)) {
    HeySha256Ctx key_ctx;
    hey_sha256_init(&key_ctx);
    hey_sha256_update(&key_ctx, key, key_len);
    hey_sha256_final(&key_ctx, key_block);
    hey_secure_cleanse(&key_ctx, sizeof(key_ctx));
  } else if (key_len > 0) {
    memcpy(key_block, key, key_len);
  }
  for (size_t i = 0; i < sizeof(key_block); i++) {
    inner_pad[i] = (unsigned char)(key_block[i] ^ 0x36U);
    outer_pad[i] = (unsigned char)(key_block[i] ^ 0x5cU);
  }

  HeySha256Ctx inner;
  hey_sha256_init(&inner);
  hey_sha256_update(&inner, inner_pad, sizeof(inner_pad));
  hey_sha256_update(&inner, first, first_len);
  hey_sha256_update(&inner, second, second_len);
  hey_sha256_final(&inner, inner_digest);

  HeySha256Ctx outer;
  hey_sha256_init(&outer);
  hey_sha256_update(&outer, outer_pad, sizeof(outer_pad));
  hey_sha256_update(&outer, inner_digest, sizeof(inner_digest));
  hey_sha256_final(&outer, out);

  hey_secure_cleanse(&inner, sizeof(inner));
  hey_secure_cleanse(&outer, sizeof(outer));
  hey_secure_cleanse(key_block, sizeof(key_block));
  hey_secure_cleanse(inner_pad, sizeof(inner_pad));
  hey_secure_cleanse(outer_pad, sizeof(outer_pad));
  hey_secure_cleanse(inner_digest, sizeof(inner_digest));
}

int hey_crypto_pbkdf2_sha256_portable(const unsigned char *password, size_t password_len,
                                      const unsigned char *salt, size_t salt_len,
                                      unsigned int iterations, unsigned char *out, size_t out_len) {
  if ((!password && password_len) || (!salt && salt_len) || (!out && out_len) || iterations == 0) return 0;
  size_t produced = 0;
  uint32_t block_index = 1;
  unsigned char u[32];
  unsigned char next[32];
  unsigned char mixed[32];
  while (produced < out_len) {
    unsigned char counter[4] = {
      (unsigned char)(block_index >> 24), (unsigned char)(block_index >> 16),
      (unsigned char)(block_index >> 8), (unsigned char)block_index
    };
    hey_hmac_sha256_two_part(password, password_len, salt, salt_len, counter, sizeof(counter), u);
    memcpy(mixed, u, sizeof(mixed));
    for (unsigned int round = 1; round < iterations; round++) {
      hey_hmac_sha256_two_part(password, password_len, u, sizeof(u), NULL, 0, next);
      memcpy(u, next, sizeof(u));
      for (size_t i = 0; i < sizeof(mixed); i++) mixed[i] ^= u[i];
    }
    size_t remaining = out_len - produced;
    size_t take = remaining < sizeof(mixed) ? remaining : sizeof(mixed);
    memcpy(out + produced, mixed, take);
    produced += take;
    if (produced < out_len && block_index == 0xffffffffU) {
      hey_secure_cleanse(u, sizeof(u));
      hey_secure_cleanse(next, sizeof(next));
      hey_secure_cleanse(mixed, sizeof(mixed));
      return 0;
    }
    block_index++;
  }
  hey_secure_cleanse(u, sizeof(u));
  hey_secure_cleanse(next, sizeof(next));
  hey_secure_cleanse(mixed, sizeof(mixed));
  return 1;
}

static int hey_secure_random_bytes(unsigned char *out, size_t length) {
  if (!out) return 0;
  if (!length) return 1;
#if defined(HEY_RUNTIME_PLATFORM_CRYPTO)
  return hey_runtime_platform_random_bytes(out, length) != 0;
#else
  return RAND_bytes(out, (int)length) == 1;
#endif
}

static int hey_sha256_file_cstr(const char *path, char out[65], char *error, size_t error_len) {
  if (out) out[0] = '\0';
  FILE *in = fopen(path ? path : "", "rb");
  if (!in) {
    if (error && error_len > 0) snprintf(error, error_len, "could not read file: %s", path ? path : "");
    return 0;
  }

  /* File hashing uses the same target-neutral SHA-256 implementation as
   * Crypto.sha256_text. No platform crypto library is needed for hashing. */
  HeySha256Ctx ctx;
  hey_sha256_init(&ctx);
  unsigned char *buf = (unsigned char *)hey_xmalloc(1024 * 1024);
  int ok = 1;
  while (1) {
    size_t n = fread(buf, 1, 1024 * 1024, in);
    if (n > 0) hey_sha256_update(&ctx, buf, n);
    if (n < 1024 * 1024) {
      if (ferror(in)) {
        if (error && error_len > 0) snprintf(error, error_len, "could not hash file: %s", path ? path : "");
        ok = 0;
      }
      break;
    }
  }
  free(buf);
  fclose(in);

  unsigned char digest[32];
  if (ok) hey_sha256_final(&ctx, digest);
  if (!ok) return 0;

  static const char hex[] = "0123456789abcdef";
  for (unsigned int i = 0; i < sizeof(digest); i++) {
    out[i * 2] = hex[digest[i] >> 4];
    out[i * 2 + 1] = hex[digest[i] & 0x0f];
  }
  out[64] = '\0';
  return 1;
}

int hey_sha256_file_hex(const char *path, char out[65], char *error, size_t error_len) {
  return hey_sha256_file_cstr(path, out, error, error_len);
}

HeyValue hey_crypto_sha256_text_builtin(HeyValue text) {
  char out[65];
  if (text.kind == HEY_BYTES && hey_bytes_value_data(&text)) {
    hey_sha256_hex_from_bytes(hey_bytes_value_data(&text), hey_bytes_value_length(&text), out);
  } else {
    const char *src = text.kind == HEY_STRING ? hey_string_value_data(&text) : "";
    hey_sha256_hex_from_bytes((const unsigned char *)src, text.kind == HEY_STRING ? hey_string_length(&text) : 0, out);
  }
  hey_value_release(text);
  return hey_string(out);
}

HeyValue hey_crypto_sha256_file_builtin(HeyValue path) {
  /* Owned C entry arguments stay visible to ordinary recovery until moved or retired. */
  void *owned_slots[] = {&path};
  HeyFrameCleanup owned_frame;
  hey_frame_cleanup_push(&owned_frame, owned_slots, "V", 1);
  hey_browser_capability_require("filesystem access");
  if (path.kind != HEY_STRING) {
    hey_value_release(path); path = hey_nil();
    { HeyValue returned = hey_result_error_cstr("sha256_file_failed", "Crypto.sha256_file expects a path string"); hey_frame_cleanup_pop(&owned_frame); return returned; }
  }
if (!hey_cstr_value_require(path, "Crypto.sha256_file path")) {
  hey_value_release(path); path = hey_nil();
  { HeyValue returned = hey_result_error_cstr("sha256_file_failed", "Crypto.sha256_file path cannot contain NUL"); hey_frame_cleanup_pop(&owned_frame); return returned; }
}
  char out[65];
  char error[256];
  HeyCstrLease file_path_lease;
  const char *file_path = path.kind == HEY_STRING ? hey_cstr_lease_take(&file_path_lease, &path, "hey_crypto_sha256_file_builtin file_path") : NULL;
  int file_path_leased = file_path != NULL;
  int ok = hey_sha256_file_cstr(file_path, out, error, sizeof(error));
  if (file_path_leased) { hey_cstr_lease_close(&file_path_lease); } hey_value_release(path); path = hey_nil();
  if (!ok) { HeyValue returned = hey_result_error_cstr("sha256_file_failed", error); hey_frame_cleanup_pop(&owned_frame); return returned; }
  { HeyValue returned = hey_result_ok_take(hey_string(out)); hey_frame_cleanup_pop(&owned_frame); return returned; }
}

HeyValue hey_crypto_random_bytes_builtin(HeyValue count) {
  if (count.kind != HEY_INT || count.as.int_value < 1 || count.as.int_value > 1048576) {
    hey_value_release(count);
    return hey_result_error_cstr("crypto_invalid_length", "Crypto.random_bytes expects 1..1048576 bytes");
  }
  size_t length = (size_t)count.as.int_value;
  unsigned char *buffer = (unsigned char *)hey_xmalloc(length);
  int ok = hey_secure_random_bytes(buffer, length);
  hey_value_release(count);
  if (!ok) {
    hey_secure_cleanse(buffer, length);
    free(buffer);
    return hey_result_error_cstr("crypto_random_failed", "the platform secure random generator failed");
  }
  HeyValue bytes = hey_bytes_from_parts(buffer, length);
  hey_secure_cleanse(buffer, length);
  free(buffer);
  return hey_result_ok_take(bytes);
}

#if !defined(HEY_RUNTIME_NO_PASSWORD_KDF)
HeyValue hey_crypto_scrypt_builtin(HeyValue passphrase, HeyValue salt) {
  if (passphrase.kind != HEY_STRING || salt.kind != HEY_BYTES || hey_bytes_value_length(&salt) < 16) {
    hey_value_release(passphrase);
    hey_value_release(salt);
    return hey_result_error_cstr("crypto_kdf_invalid", "Crypto.derive_key expects a passphrase string and at least 16 salt bytes");
  }
  unsigned char key[32];
  const uint64_t n = 32768, r = 8, p = 1, maxmem = 64ULL * 1024ULL * 1024ULL;
  int ok = EVP_PBE_scrypt(hey_string_value_data(&passphrase), hey_string_length(&passphrase),
                          hey_bytes_value_data(&salt), hey_bytes_value_length(&salt),
                          n, r, p, maxmem, key, sizeof(key)) == 1;
  hey_value_release(passphrase);
  hey_value_release(salt);
  if (!ok) {
    hey_secure_cleanse(key, sizeof(key));
    return hey_result_error_cstr("crypto_kdf_failed", "OpenSSL scrypt key derivation failed");
  }
  HeyValue out = hey_bytes_from_parts(key, sizeof(key));
  hey_secure_cleanse(key, sizeof(key));
  return hey_result_ok_take(out);
}
#else /* HEY_RUNTIME_NO_PASSWORD_KDF -- no scrypt for this target; PBKDF2 is independently available below */
/* CommonCrypto's only KDF is PBKDF2; there is no scrypt on any Apple SDK. Substituting a different
 * KDF would silently change every derived key, so the capability is ABSENT and says so. */
HeyValue hey_crypto_scrypt_builtin(HeyValue passphrase, HeyValue salt) {
  hey_value_release(passphrase);
  hey_value_release(salt);
  return hey_result_error_cstr("crypto_kdf_unavailable", "Crypto.derive_key is unavailable for this target: the platform has no scrypt implementation");
}
#endif /* HEY_RUNTIME_NO_PASSWORD_KDF */

HeyValue hey_crypto_pbkdf2_builtin(HeyValue passphrase, HeyValue salt) {
  if (passphrase.kind != HEY_STRING || salt.kind != HEY_BYTES || hey_bytes_value_length(&salt) < 16) {
    hey_value_release(passphrase); hey_value_release(salt);
    return hey_result_error_cstr("crypto_kdf_invalid", "Crypto.derive_key_pbkdf2 expects a passphrase string and at least 16 salt bytes");
  }
  unsigned char key[32];
  const unsigned int iterations = 600000;
  int ok = hey_crypto_pbkdf2_sha256_portable(
      (const unsigned char *)hey_string_value_data(&passphrase), hey_string_length(&passphrase),
      hey_bytes_value_data(&salt), hey_bytes_value_length(&salt),
      iterations, key, sizeof(key));
  hey_value_release(passphrase); hey_value_release(salt);
  if (!ok) { hey_secure_cleanse(key, sizeof(key)); return hey_result_error_cstr("crypto_kdf_failed", "PBKDF2-HMAC-SHA256 key derivation failed"); }
  HeyValue out = hey_bytes_from_parts(key, sizeof(key)); hey_secure_cleanse(key, sizeof(key)); return hey_result_ok_take(out);
}

/* Argon2id cost for new password hashes and Crypto.derive_key_argon2id: OWASP Password Storage Cheat Sheet's first
 * choice (m = 19 MiB, t = 2, p = 1). Raising these makes needs_rehash true for older hashes. */
#define HEY_PASSWORD_ARGON2_T 2u
#define HEY_PASSWORD_ARGON2_M 19456u
#define HEY_PASSWORD_ARGON2_P 1u
int hey_crypto_argon2id_raw(const unsigned char *password, size_t password_length, const unsigned char *salt, size_t salt_length,
                            const unsigned char *secret, size_t secret_length, const unsigned char *ad, size_t ad_length,
                            uint32_t t, uint32_t m, uint32_t p, unsigned char *out, size_t out_length);

#if !defined(HEY_RUNTIME_NO_OPENSSL) && HEY_OPENSSL_HAS_KDF_TABLE
/* Argon2id (RFC 9106) with explicit cost: t passes, m KiB, p lanes; secret and ad may be empty. 1 on success. */
int hey_crypto_argon2id_raw(const unsigned char *password, size_t password_length, const unsigned char *salt, size_t salt_length,
                            const unsigned char *secret, size_t secret_length, const unsigned char *ad, size_t ad_length,
                            uint32_t t, uint32_t m, uint32_t p, unsigned char *out, size_t out_length) {
  if (!hey_openssl_kdf_available()) return 0;
  OSSL_PARAM params[9];
  OSSL_PARAM *q = params;
  *q++ = OSSL_PARAM_construct_uint32(OSSL_KDF_PARAM_ITER, &t);
  *q++ = OSSL_PARAM_construct_uint32(OSSL_KDF_PARAM_ARGON2_LANES, &p);
  *q++ = OSSL_PARAM_construct_uint32(OSSL_KDF_PARAM_ARGON2_MEMCOST, &m);
  *q++ = OSSL_PARAM_construct_octet_string(OSSL_KDF_PARAM_SALT, (void *)salt, salt_length);
  *q++ = OSSL_PARAM_construct_octet_string(OSSL_KDF_PARAM_PASSWORD, (void *)password, password_length);
  if (secret_length) *q++ = OSSL_PARAM_construct_octet_string(OSSL_KDF_PARAM_SECRET, (void *)secret, secret_length);
  if (ad_length) *q++ = OSSL_PARAM_construct_octet_string(OSSL_KDF_PARAM_ARGON2_AD, (void *)ad, ad_length);
  *q = OSSL_PARAM_construct_end();
  EVP_KDF *kdf = EVP_KDF_fetch(NULL, "ARGON2ID", NULL);
  EVP_KDF_CTX *ctx = kdf ? EVP_KDF_CTX_new(kdf) : NULL;
  int ok = ctx && EVP_KDF_derive(ctx, out, out_length, params) == 1;
  EVP_KDF_CTX_free(ctx);
  EVP_KDF_free(kdf);
  return ok;
}

HeyValue hey_crypto_argon2id_builtin(HeyValue passphrase, HeyValue salt) {
  if (passphrase.kind == HEY_STRING && salt.kind == HEY_JSON && salt.as.json_value) {
    HeyValue *sv = hey_json_find_value(salt.as.json_value, "salt");
    HeyValue *mv = hey_json_find_value(salt.as.json_value, "m");
    HeyValue *tv = hey_json_find_value(salt.as.json_value, "t");
    HeyValue *pv = hey_json_find_value(salt.as.json_value, "p");
    HeyValue *lv = hey_json_find_value(salt.as.json_value, "length");
    if (sv && sv->kind == HEY_BYTES && hey_bytes_value_length(sv) >= 8 && hey_bytes_value_length(sv) <= 64 &&
        mv && mv->kind == HEY_INT && tv && tv->kind == HEY_INT && pv && pv->kind == HEY_INT &&
        lv && lv->kind == HEY_INT && lv->as.int_value >= 16 && lv->as.int_value <= 64 &&
        pv->as.int_value >= 1 && pv->as.int_value <= 16 && tv->as.int_value >= 1 && tv->as.int_value <= 16 &&
        mv->as.int_value >= 8 * pv->as.int_value && mv->as.int_value <= (long)(1u << 20)) {
      unsigned char key[64];
      size_t out_len = (size_t)lv->as.int_value;
      int ok = hey_crypto_argon2id_raw((const unsigned char *)hey_string_value_data(&passphrase), hey_string_length(&passphrase),
                                       hey_bytes_value_data(sv), hey_bytes_value_length(sv), NULL, 0, NULL, 0,
                                       (uint32_t)tv->as.int_value, (uint32_t)mv->as.int_value, (uint32_t)pv->as.int_value,
                                       key, out_len);
      hey_value_release(passphrase); hey_value_release(salt);
      if (!ok) { hey_secure_cleanse(key, sizeof(key)); return hey_result_error_cstr("crypto_kdf_failed", "Argon2id key derivation failed"); }
      HeyValue out = hey_bytes_from_parts(key, out_len); hey_secure_cleanse(key, sizeof(key)); return hey_result_ok_take(out);
    }
  }
  if (passphrase.kind != HEY_STRING || salt.kind != HEY_BYTES || hey_bytes_value_length(&salt) < 16) {
    hey_value_release(passphrase); hey_value_release(salt);
    return hey_result_error_cstr("crypto_kdf_invalid", "Crypto.derive_key_argon2id expects a passphrase string and at least 16 salt bytes");
  }
  unsigned char key[32];
  int ok = hey_crypto_argon2id_raw((const unsigned char *)hey_string_value_data(&passphrase), hey_string_length(&passphrase),
                                   hey_bytes_value_data(&salt), hey_bytes_value_length(&salt), NULL, 0, NULL, 0,
                                   HEY_PASSWORD_ARGON2_T, HEY_PASSWORD_ARGON2_M, HEY_PASSWORD_ARGON2_P, key, sizeof(key));
  hey_value_release(passphrase); hey_value_release(salt);
  if (!ok) { hey_secure_cleanse(key, sizeof(key)); return hey_result_error_cstr("crypto_kdf_failed", "Argon2id key derivation failed"); }
  HeyValue out = hey_bytes_from_parts(key, sizeof(key)); hey_secure_cleanse(key, sizeof(key)); return hey_result_ok_take(out);
}
#else
int hey_crypto_argon2id_raw(const unsigned char *password, size_t password_length, const unsigned char *salt, size_t salt_length,
                            const unsigned char *secret, size_t secret_length, const unsigned char *ad, size_t ad_length,
                            uint32_t t, uint32_t m, uint32_t p, unsigned char *out, size_t out_length) {
  (void)password; (void)password_length; (void)salt; (void)salt_length; (void)secret; (void)secret_length;
  (void)ad; (void)ad_length; (void)t; (void)m; (void)p; (void)out; (void)out_length;
  return 0;
}

HeyValue hey_crypto_argon2id_builtin(HeyValue passphrase, HeyValue salt) {
  hey_value_release(passphrase); hey_value_release(salt);
  return hey_result_error_cstr("crypto_kdf_unavailable", "Crypto.derive_key_argon2id requires OpenSSL 3.2 or newer");
}
#endif

#if !defined(HEY_RUNTIME_NO_AEAD)
HeyValue hey_crypto_aes256_gcm_encrypt_builtin(HeyValue key, HeyValue plaintext, HeyValue aad) {
  if (key.kind != HEY_BYTES || hey_bytes_value_length(&key) != 32 || plaintext.kind != HEY_BYTES || aad.kind != HEY_BYTES) {
    hey_value_release(key); hey_value_release(plaintext); hey_value_release(aad);
    return hey_result_error_cstr("crypto_encrypt_invalid", "Crypto.encrypt expects a 32-byte key and byte plaintext/aad");
  }
  size_t plaintext_length = hey_bytes_value_length(&plaintext);
  unsigned char nonce[12];
  unsigned char tag[16];
  unsigned char *ciphertext = plaintext_length ? (unsigned char *)hey_xmalloc(plaintext_length) : NULL;
  EVP_CIPHER_CTX *ctx = EVP_CIPHER_CTX_new();
  int len = 0, total = 0, ok = ctx && hey_secure_random_bytes(nonce, sizeof(nonce));
  if (ok) ok = EVP_EncryptInit_ex(ctx, EVP_aes_256_gcm(), NULL, NULL, NULL) == 1;
  if (ok) ok = EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_IVLEN, (int)sizeof(nonce), NULL) == 1;
  if (ok) ok = EVP_EncryptInit_ex(ctx, NULL, NULL, hey_bytes_value_data(&key), nonce) == 1;
  if (ok && hey_bytes_value_length(&aad)) ok = EVP_EncryptUpdate(ctx, NULL, &len, hey_bytes_value_data(&aad), (int)hey_bytes_value_length(&aad)) == 1;
  if (ok && plaintext_length) {
    ok = EVP_EncryptUpdate(ctx, ciphertext, &len, hey_bytes_value_data(&plaintext), (int)plaintext_length) == 1;
    total = len;
  }
  if (ok) ok = EVP_EncryptFinal_ex(ctx, ciphertext ? ciphertext + total : NULL, &len) == 1;
  total += len;
  if (ok) ok = EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_GET_TAG, (int)sizeof(tag), tag) == 1;
  EVP_CIPHER_CTX_free(ctx);
  hey_value_release(key); hey_value_release(plaintext); hey_value_release(aad);
  if (!ok) {
    if (ciphertext) { hey_secure_cleanse(ciphertext, plaintext_length); free(ciphertext); }
    hey_secure_cleanse(nonce, sizeof(nonce)); hey_secure_cleanse(tag, sizeof(tag));
    return hey_result_error_cstr("crypto_encrypt_failed", "AES-256-GCM encryption failed");
  }
  HeyJsonObject *object = hey_json_object_new();
  hey_json_object_set_take(object, "algorithm", hey_string("AES-256-GCM"));
  hey_json_object_set_take(object, "nonce", hey_bytes_from_parts(nonce, sizeof(nonce)));
  hey_json_object_set_take(object, "ciphertext", hey_bytes_from_parts(ciphertext, (size_t)total));
  hey_json_object_set_take(object, "tag", hey_bytes_from_parts(tag, sizeof(tag)));
  if (ciphertext) { hey_secure_cleanse(ciphertext, (size_t)total); free(ciphertext); }
  hey_secure_cleanse(nonce, sizeof(nonce)); hey_secure_cleanse(tag, sizeof(tag));
  return hey_result_ok_take(hey_json_value_take(object));
}

HeyValue hey_crypto_aes256_gcm_decrypt_builtin(HeyValue key, HeyValue nonce, HeyValue ciphertext, HeyValue tag, HeyValue aad) {
  if (key.kind != HEY_BYTES || hey_bytes_value_length(&key) != 32 || nonce.kind != HEY_BYTES || hey_bytes_value_length(&nonce) != 12 ||
      ciphertext.kind != HEY_BYTES || tag.kind != HEY_BYTES || hey_bytes_value_length(&tag) != 16 || aad.kind != HEY_BYTES) {
    hey_value_release(key); hey_value_release(nonce); hey_value_release(ciphertext); hey_value_release(tag); hey_value_release(aad);
    return hey_result_error_cstr("crypto_decrypt_invalid", "Crypto.decrypt expects key/nonce/ciphertext/tag/aad byte values with maintained lengths");
  }
  size_t ciphertext_length = hey_bytes_value_length(&ciphertext);
  unsigned char *plaintext = ciphertext_length ? (unsigned char *)hey_xmalloc(ciphertext_length) : NULL;
  EVP_CIPHER_CTX *ctx = EVP_CIPHER_CTX_new();
  int len = 0, total = 0, ok = ctx != NULL;
  if (ok) ok = EVP_DecryptInit_ex(ctx, EVP_aes_256_gcm(), NULL, NULL, NULL) == 1;
  if (ok) ok = EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_IVLEN, (int)hey_bytes_value_length(&nonce), NULL) == 1;
  if (ok) ok = EVP_DecryptInit_ex(ctx, NULL, NULL, hey_bytes_value_data(&key), hey_bytes_value_data(&nonce)) == 1;
  if (ok && hey_bytes_value_length(&aad)) ok = EVP_DecryptUpdate(ctx, NULL, &len, hey_bytes_value_data(&aad), (int)hey_bytes_value_length(&aad)) == 1;
  if (ok && ciphertext_length) {
    ok = EVP_DecryptUpdate(ctx, plaintext, &len, hey_bytes_value_data(&ciphertext), (int)ciphertext_length) == 1;
    total = len;
  }
  if (ok) ok = EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_TAG, (int)hey_bytes_value_length(&tag), hey_bytes_value_data(&tag)) == 1;
  if (ok) ok = EVP_DecryptFinal_ex(ctx, plaintext ? plaintext + total : NULL, &len) == 1;
  total += len;
  EVP_CIPHER_CTX_free(ctx);
  hey_value_release(key); hey_value_release(nonce); hey_value_release(ciphertext); hey_value_release(tag); hey_value_release(aad);
  if (!ok) {
    if (plaintext) { hey_secure_cleanse(plaintext, ciphertext_length); free(plaintext); }
    return hey_result_error_cstr("crypto_authentication_failed", "AES-256-GCM authentication failed");
  }
  HeyValue out = hey_bytes_from_parts(plaintext, (size_t)total);
  if (plaintext) { hey_secure_cleanse(plaintext, ciphertext_length); free(plaintext); }
  return hey_result_ok_take(out);
}

#else /* HEY_RUNTIME_NO_AEAD -- no authenticated cipher for this target */
/* AES-256-GCM has no public C API on Apple platforms: CommonCrypto ships no GCM mode and CryptoKit
 * is Swift-only. Rather than link a fake EVP_aes_256_gcm -- where a stub that returned success
 * instead of aborting would report forged ciphertext as AUTHENTIC -- the capability is absent. */
HeyValue hey_crypto_aes256_gcm_encrypt_builtin(HeyValue key, HeyValue plaintext, HeyValue aad) {
  hey_value_release(key); hey_value_release(plaintext); hey_value_release(aad);
  return hey_result_error_cstr("crypto_aead_unavailable", "Crypto.encrypt is unavailable for this target: the platform has no AES-256-GCM implementation");
}

HeyValue hey_crypto_aes256_gcm_decrypt_builtin(HeyValue key, HeyValue nonce, HeyValue ciphertext, HeyValue tag, HeyValue aad) {
  hey_value_release(key); hey_value_release(nonce); hey_value_release(ciphertext); hey_value_release(tag); hey_value_release(aad);
  return hey_result_error_cstr("crypto_aead_unavailable", "Crypto.decrypt is unavailable for this target: the platform has no AES-256-GCM implementation");
}
#endif /* HEY_RUNTIME_NO_AEAD */

/* The bytes of a String or a Bytes value, borrowed; any other kind answers 0. */
static int hey_crypto_text_bytes(const HeyValue *value, const unsigned char **data, size_t *length) {
  if (value->kind == HEY_BYTES) {
    *data = hey_bytes_value_data(value);
    *length = hey_bytes_value_length(value);
    return 1;
  }
  if (value->kind == HEY_STRING) {
    *data = (const unsigned char *)hey_string_value_data(value);
    *length = hey_string_length(value);
    return 1;
  }
  return 0;
}

/* Strings and Bytes compare by their bytes, in either combination; any other kind is a runtime error,
 * never a quiet false a caller could mistake for "not equal". Length mismatches fold into the diff
 * accumulator without early return so unequal lengths do not short-circuit byte scanning. */
HeyValue hey_crypto_constant_time_equal_builtin(HeyValue left, HeyValue right) {
  const unsigned char *left_data = NULL, *right_data = NULL;
  size_t left_length = 0, right_length = 0;
  if (!hey_crypto_text_bytes(&left, &left_data, &left_length) ||
      !hey_crypto_text_bytes(&right, &right_data, &right_length)) {
    char message[160];
    snprintf(message, sizeof(message),
             "Crypto.constant_time_equal? expects two Strings or Bytes, got %s and %s",
             hey_type_name_borrowed(&left), hey_type_name_borrowed(&right));
    hey_value_release(left); hey_value_release(right);
    hey_runtime_error(message);
    return hey_bool(0);
  }
  size_t diff = left_length ^ right_length;
  size_t min_len = left_length < right_length ? left_length : right_length;
  size_t max_len = left_length > right_length ? left_length : right_length;
  unsigned char dummy = 0;
  const unsigned char *lp = (left_data && min_len) ? left_data : &dummy;
  const unsigned char *rp = (right_data && min_len) ? right_data : &dummy;
#if defined(HEY_RUNTIME_PLATFORM_CRYPTO)
  diff |= (size_t)(hey_runtime_platform_constant_time_bcmp(lp, rp, min_len) != 0);
#else
  diff |= (size_t)(CRYPTO_memcmp(lp, rp, min_len) != 0);
#endif
  volatile unsigned char tail_acc = 0;
  for (size_t i = min_len; i < max_len; i++) {
    unsigned char lb = (i < left_length && left_data) ? left_data[i] : 0;
    unsigned char rb = (i < right_length && right_data) ? right_data[i] : 0;
    tail_acc = (unsigned char)(tail_acc | (lb ^ rb));
  }
  diff |= (size_t)tail_acc;
  int equal = diff == 0;
  hey_value_release(left); hey_value_release(right);
  return hey_bool(equal);
}

HEY_RT_INTERNAL int hey_tcp_connect_host_cstr(const char *host, const char *port, char *error, size_t error_len) {
  hey_turn_flush_sends();
  struct addrinfo hints;
  memset(&hints, 0, sizeof(hints));
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;
  struct addrinfo *results = NULL;
  int gai = getaddrinfo(host, port, &hints, &results);
  if (gai != 0) {
    if (error && error_len > 0) snprintf(error, error_len, "resolve failed: %s", gai_strerror(gai));
    return -1;
  }
  int fd = -1;
  for (struct addrinfo *rp = results; rp; rp = rp->ai_next) {
    fd = hey_socket_cloexec(rp->ai_family, rp->ai_socktype, rp->ai_protocol);
    if (fd < 0) continue;
    if (connect(fd, rp->ai_addr, rp->ai_addrlen) == 0) break;
    close(fd); fd = -1;
  }
  freeaddrinfo(results);
  if (fd < 0 && error && error_len > 0) snprintf(error, error_len, "connect failed: %s", strerror(errno));
  return fd;
}

HeyValue *hey_llvm_crypto_sha256_file_value(const char *path) {
  return hey_llvm_box_value(hey_crypto_sha256_file_builtin(hey_sds_value(path)));
}

HeyValue *hey_llvm_crypto_random_bytes_value(long count) {
  return hey_llvm_box_value(hey_crypto_random_bytes_builtin(hey_int(count)));
}
/* Default Hey ABI borrows complete counted values. The consuming builtin
   receives clones so neither caller's value nor salt is retired here. */
HeyValue *hey_llvm_crypto_scrypt_boxed_value(HeyValue *passphrase, HeyValue *salt) {
  return hey_llvm_box_value(hey_crypto_scrypt_builtin(passphrase ? hey_value_clone(*passphrase) : hey_nil(), salt ? hey_value_clone(*salt) : hey_nil()));
}
HeyValue *hey_llvm_crypto_argon2id_boxed_value(HeyValue *passphrase, HeyValue *salt) {
  return hey_llvm_box_value(hey_crypto_argon2id_builtin(passphrase ? hey_value_clone(*passphrase) : hey_nil(), salt ? hey_value_clone(*salt) : hey_nil()));
}
HeyValue *hey_llvm_crypto_pbkdf2_boxed_value(HeyValue *passphrase, HeyValue *salt) {
  return hey_llvm_box_value(hey_crypto_pbkdf2_builtin(passphrase ? hey_value_clone(*passphrase) : hey_nil(), salt ? hey_value_clone(*salt) : hey_nil()));
}

HeyValue *hey_llvm_crypto_aes256_gcm_encrypt_value(HeyValue *key, HeyValue *plaintext, HeyValue *aad) {
  return hey_llvm_box_value(hey_crypto_aes256_gcm_encrypt_builtin(key ? hey_value_clone(*key) : hey_nil(), plaintext ? hey_value_clone(*plaintext) : hey_nil(), aad ? hey_value_clone(*aad) : hey_nil()));
}
HeyValue *hey_llvm_crypto_aes256_gcm_decrypt_value(HeyValue *key, HeyValue *nonce, HeyValue *ciphertext, HeyValue *tag, HeyValue *aad) {
  return hey_llvm_box_value(hey_crypto_aes256_gcm_decrypt_builtin(key ? hey_value_clone(*key) : hey_nil(), nonce ? hey_value_clone(*nonce) : hey_nil(), ciphertext ? hey_value_clone(*ciphertext) : hey_nil(), tag ? hey_value_clone(*tag) : hey_nil(), aad ? hey_value_clone(*aad) : hey_nil()));
}
HeyValue *hey_llvm_crypto_constant_time_equal_value(HeyValue *left, HeyValue *right) {
  return hey_llvm_box_value(hey_crypto_constant_time_equal_builtin(left ? hey_value_clone(*left) : hey_nil(), right ? hey_value_clone(*right) : hey_nil()));
}

char *hey_llvm_sha256_text_boxed_string(HeyValue *text) {
  return hey_sds_take_string(hey_crypto_sha256_text_builtin(text ? hey_value_clone(*text) : hey_nil()));
}

struct HeySecret {
  atomic_size_t refs;
  HeyValue inner;
};

static const HeyRtSecretOps hey_rt_secret_ops_table = {
  hey_secret_retain,
  hey_secret_release,
  hey_secret_equal
};

#if defined(__GNUC__) || defined(__clang__)
__attribute__((constructor))
#endif
static void hey_rt_secret_ensure_ops(void) {
  if (__builtin_expect(hey_rt_secret_ops == NULL, 0)) {
    hey_rt_secret_ops = &hey_rt_secret_ops_table;
  }
}

HeyValue hey_secret_new_builtin(HeyValue value) {
  hey_rt_secret_ensure_ops();
  if (value.kind == HEY_SECRET) return value;
  if (value.kind != HEY_STRING && value.kind != HEY_BYTES) {
    hey_value_release(value);
    hey_runtime_error("Secret.new expects a String or Bytes");
    return hey_nil();
  }
  if (value.kind == HEY_STRING && hey_value_str_is_owned_sds(&value)) {
    hey_string_backing_mark_shared(hey_sds_header(hey_string_value_data(&value)));
  }
  HeySecret *secret = (HeySecret *)hey_xmalloc(sizeof(HeySecret));
  atomic_init(&secret->refs, 1);
  secret->inner = hey_value_for_storage(value);
  HeyValue out;
  memset(&out, 0, sizeof(out));
  out.kind = HEY_SECRET;
  out.as.secret_value = secret;
  return out;
}

HeyValue hey_secret_reveal_builtin(HeyValue value) {
  if (value.kind != HEY_SECRET || !value.as.secret_value) {
    hey_value_release(value);
    hey_runtime_error("reveal expects a Secret");
    return hey_nil();
  }
  HeyValue inner = hey_value_clone(value.as.secret_value->inner);
  hey_value_release(value);
  return inner;
}

void hey_secret_retain(HeySecret *secret) {
  if (secret) atomic_fetch_add_explicit(&secret->refs, 1, memory_order_relaxed);
}

void hey_secret_release(HeySecret *secret) {
  if (!secret || atomic_fetch_sub_explicit(&secret->refs, 1, memory_order_acq_rel) != 1) return;
  HeyValue *inner = &secret->inner;
  if (inner->kind == HEY_STRING) {
#ifdef HEY_VALUE_LAYOUT_COMPACT16
    if (hey_value_str_is_inline(inner))
      hey_secure_cleanse(inner->as.str_inline.bytes, hey_string_value_length(inner));
    else if (hey_value_str_is_owned_sds(inner) && hey_sds_refs(hey_string_value_data(inner)) == 1)
      hey_secure_cleanse((void *)hey_string_value_data(inner), hey_string_value_length(inner));
#else
    HeyStrClass klass = hey_str_class(&inner->as.str);
    if (klass == HEY_STR_SHORT)
      hey_secure_cleanse(inner->as.str.bytes, hey_string_value_length(inner));
    else if (klass == HEY_STR_OWNED && hey_sds_refs(hey_string_value_data(inner)) == 1)
      hey_secure_cleanse((void *)hey_string_value_data(inner), hey_string_value_length(inner));
#endif
  }
  if (inner->kind == HEY_BYTES) {
    HeyBytesBacking *bb = hey_bytes_value_backing(inner);
    if (bb && !bb->mapped && atomic_load_explicit(&bb->refs, memory_order_acquire) == 1 && hey_bytes_value_length(inner))
      hey_secure_cleanse(hey_bytes_value_data(inner), hey_bytes_value_length(inner));
  }
  hey_value_release(*inner);
  free(secret);
}

static void hey_secret_bytes(const HeyValue *inner, const unsigned char **data, size_t *length) {
  if (inner->kind == HEY_STRING) { *data = (const unsigned char *)hey_string_value_data(inner); *length = hey_string_value_length(inner); }
  else { *data = hey_bytes_value_data(inner); *length = hey_bytes_value_length(inner); }
}

int hey_secret_equal(HeyValue left, HeyValue right) {
  const HeyValue *a = &left.as.secret_value->inner;
  const HeyValue *b = &right.as.secret_value->inner;
  const unsigned char *ad, *bd;
  size_t an, bn;
  hey_secret_bytes(a, &ad, &an);
  hey_secret_bytes(b, &bd, &bn);
  size_t n = an > bn ? an : bn;
  volatile unsigned char diff = (unsigned char)((an != bn) | (a->kind != b->kind));
  for (size_t i = 0; i < n; i++) {
    unsigned char x = i < an ? ad[i] : 0;
    unsigned char y = i < bn ? bd[i] : 0;
    diff |= (unsigned char)(x ^ y);
  }
  return diff == 0;
}

/* Package 16 surface shims for Secret (Env/Process shims live in pal_process_env.c; Text shims live in hey_rt_strings.c). */
HeyValue *hey_llvm_secret_new_value(HeyValue *value) { return hey_llvm_box_value(hey_secret_new_builtin(HEY_F_CLONE(value))); }
HeyValue *hey_llvm_secret_reveal_value(HeyValue *value) { return hey_llvm_box_value(hey_secret_reveal_builtin(HEY_F_CLONE(value))); }

long hey_llvm_secret_equal_i64(HeyValue *left, HeyValue *right) {
  int left_is_secret = left && (((uintptr_t)left & 1u) == 0u) && left->kind == HEY_SECRET && left->as.secret_value != NULL;
  int right_is_secret = right && (((uintptr_t)right & 1u) == 0u) && right->kind == HEY_SECRET && right->as.secret_value != NULL;
  if (!left_is_secret || !right_is_secret) {
    hey_runtime_error("Secret.equal? expects two Secrets (constant-time); wrap plain values with Secret.new");
    return 0L;
  }
  return hey_secret_equal(*left, *right) ? 1L : 0L;
}

