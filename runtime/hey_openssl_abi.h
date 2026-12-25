// SPDX-License-Identifier: Apache-2.0
#ifndef HEY_OPENSSL_ABI_H
#define HEY_OPENSSL_ABI_H

/* Clean-room OpenSSL 3.x / 1.1.1 dynamic ABI declarations for zero-header dlopen resolution.
 * Never links libssl/libcrypto directly: all calls go through hey_openssl_table() via dlsym. */

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct bio_st BIO;
typedef struct evp_cipher_st EVP_CIPHER;
typedef struct evp_cipher_ctx_st EVP_CIPHER_CTX;
typedef struct evp_pkey_st EVP_PKEY;
typedef struct evp_kdf_st EVP_KDF;
typedef struct evp_kdf_ctx_st EVP_KDF_CTX;
typedef struct engine_st ENGINE;
typedef struct ossl_lib_ctx_st OSSL_LIB_CTX;
typedef struct ssl_st SSL;
typedef struct ssl_cipher_st SSL_CIPHER;
typedef struct ssl_ctx_st SSL_CTX;
typedef struct ssl_method_st SSL_METHOD;
typedef struct stack_st OPENSSL_STACK;
struct stack_st_X509;
typedef struct x509_st X509;
typedef struct X509_name_st X509_NAME;
typedef struct x509_store_st X509_STORE;
typedef struct x509_store_ctx_st X509_STORE_CTX;
typedef struct X509_VERIFY_PARAM_st X509_VERIFY_PARAM;

typedef int (*hey_ossl_pem_password_cb)(char *buf, int size, int rwflag, void *userdata);
typedef int (*hey_ossl_verify_cb)(int preverify_ok, X509_STORE_CTX *x509_ctx);

typedef struct ossl_param_st {
  const char *key;
  unsigned int data_type;
  void *data;
  size_t data_size;
  size_t return_size;
} OSSL_PARAM;

#ifndef OPENSSL_VERSION
#define OPENSSL_VERSION 0
#endif
#ifndef TLS1_2_VERSION
#define TLS1_2_VERSION 0x0303
#endif
#ifndef TLS1_3_VERSION
#define TLS1_3_VERSION 0x0304
#endif
#ifndef SSL_VERIFY_PEER
#define SSL_VERIFY_PEER 0x01
#endif
#ifndef SSL_VERIFY_FAIL_IF_NO_PEER_CERT
#define SSL_VERIFY_FAIL_IF_NO_PEER_CERT 0x02
#endif
#ifndef SSL_FILETYPE_PEM
#define SSL_FILETYPE_PEM 1
#endif
#ifndef SSL_CTRL_SET_TLSEXT_HOSTNAME
#define SSL_CTRL_SET_TLSEXT_HOSTNAME 55
#endif
#ifndef TLSEXT_NAMETYPE_host_name
#define TLSEXT_NAMETYPE_host_name 0
#endif
#ifndef SSL_CTRL_SET_MIN_PROTO_VERSION
#define SSL_CTRL_SET_MIN_PROTO_VERSION 123
#endif
#ifndef SSL_CTRL_SET_GROUPS_LIST
#define SSL_CTRL_SET_GROUPS_LIST 92
#endif
#ifndef SSL_CTRL_GET_PEER_SIGNATURE_NID
#define SSL_CTRL_GET_PEER_SIGNATURE_NID 108
#endif
#ifndef SSL_CTRL_GET_NEGOTIATED_GROUP
#define SSL_CTRL_GET_NEGOTIATED_GROUP 134
#endif
#ifndef SSL_CTRL_GET_PEER_SIGNATURE_NAME
#define SSL_CTRL_GET_PEER_SIGNATURE_NAME 141
#endif
#ifndef SSL_ERROR_WANT_READ
#define SSL_ERROR_WANT_READ 2
#endif
#ifndef SSL_ERROR_WANT_WRITE
#define SSL_ERROR_WANT_WRITE 3
#endif
#ifndef SSL_ERROR_SYSCALL
#define SSL_ERROR_SYSCALL 5
#endif
#ifndef SSL_ERROR_ZERO_RETURN
#define SSL_ERROR_ZERO_RETURN 6
#endif
#ifndef X509_V_OK
#define X509_V_OK 0
#endif
#ifndef X509_CHECK_FLAG_NO_PARTIAL_WILDCARDS
#define X509_CHECK_FLAG_NO_PARTIAL_WILDCARDS 0x4U
#endif
#ifndef X509_R_CERT_ALREADY_IN_HASH_TABLE
#define X509_R_CERT_ALREADY_IN_HASH_TABLE 101
#endif
#ifndef EVP_CTRL_GCM_SET_IVLEN
#define EVP_CTRL_GCM_SET_IVLEN 0x9
#endif
#ifndef EVP_CTRL_GCM_GET_TAG
#define EVP_CTRL_GCM_GET_TAG 0x10
#endif
#ifndef EVP_CTRL_GCM_SET_TAG
#define EVP_CTRL_GCM_SET_TAG 0x11
#endif

#ifndef OSSL_KDF_PARAM_ITER
#define OSSL_KDF_PARAM_ITER "iter"
#endif
#ifndef OSSL_KDF_PARAM_ARGON2_LANES
#define OSSL_KDF_PARAM_ARGON2_LANES "lanes"
#endif
#ifndef OSSL_KDF_PARAM_ARGON2_MEMCOST
#define OSSL_KDF_PARAM_ARGON2_MEMCOST "memcost"
#endif
#ifndef OSSL_KDF_PARAM_SALT
#define OSSL_KDF_PARAM_SALT "salt"
#endif
#ifndef OSSL_KDF_PARAM_PASSWORD
#define OSSL_KDF_PARAM_PASSWORD "pass"
#endif
#ifndef OSSL_KDF_PARAM_SECRET
#define OSSL_KDF_PARAM_SECRET "secret"
#endif
#ifndef OSSL_KDF_PARAM_ARGON2_AD
#define OSSL_KDF_PARAM_ARGON2_AD "ad"
#endif

#ifndef ERR_GET_REASON
static inline int hey_ossl_err_get_reason(unsigned long errcode) {
  if ((errcode & 0x80000000UL) != 0UL) {
    return (int)(errcode & 0x7FFFFFFFUL);
  }
  /* OpenSSL 3.x uses 23-bit reason mask (0x7FFFFF); OpenSSL 1.1.1 uses 12-bit (0xFFF).
   * For reason codes < 4096 (e.g. X509_R_CERT_ALREADY_IN_HASH_TABLE = 101), lower 12 bits match both. */
  return (int)(errcode & 0xFFFUL);
}
#define ERR_GET_REASON(e) hey_ossl_err_get_reason(e)
#endif

#ifndef SSL_CTX_set_min_proto_version
#define SSL_CTX_set_min_proto_version(ctx, version) \
  SSL_CTX_ctrl((ctx), SSL_CTRL_SET_MIN_PROTO_VERSION, (long)(version), NULL)
#endif

#ifndef SSL_set_tlsext_host_name
#define SSL_set_tlsext_host_name(s, name) \
  SSL_ctrl((s), SSL_CTRL_SET_TLSEXT_HOSTNAME, TLSEXT_NAMETYPE_host_name, (void *)(name))
#endif

#ifndef SSL_CTX_set1_groups_list
#define SSL_CTX_set1_groups_list(ctx, s) \
  SSL_CTX_ctrl((ctx), SSL_CTRL_SET_GROUPS_LIST, 0, (char *)(s))
#endif

#ifndef SSL_get_negotiated_group
#define SSL_get_negotiated_group(s) \
  SSL_ctrl((s), SSL_CTRL_GET_NEGOTIATED_GROUP, 0, NULL)
#endif

#ifndef SSL_get0_peer_signature_name
#define SSL_get0_peer_signature_name(s, str) \
  SSL_ctrl((s), SSL_CTRL_GET_PEER_SIGNATURE_NAME, 0, (void *)(str))
#endif

#ifndef SSL_get_peer_signature_nid
#define SSL_get_peer_signature_nid(s, pn) \
  SSL_ctrl((s), SSL_CTRL_GET_PEER_SIGNATURE_NID, 0, (void *)(pn))
#endif

/* Function prototypes for __typeof__(&sym) in the dlopen dispatch table only. */
int BIO_free(BIO *a);
BIO *BIO_new_mem_buf(const void *buf, int len);
int CRYPTO_memcmp(const void *in_a, const void *in_b, size_t len);
X509 *d2i_X509_fp(FILE *fp, X509 **x509);
void ERR_clear_error(void);
void ERR_error_string_n(unsigned long e, char *buf, size_t len);
unsigned long ERR_peek_last_error(void);
const EVP_CIPHER *EVP_aes_256_gcm(void);
int EVP_CIPHER_CTX_ctrl(EVP_CIPHER_CTX *ctx, int type, int arg, void *ptr);
void EVP_CIPHER_CTX_free(EVP_CIPHER_CTX *c);
EVP_CIPHER_CTX *EVP_CIPHER_CTX_new(void);
int EVP_DecryptFinal_ex(EVP_CIPHER_CTX *ctx, unsigned char *outm, int *outl);
int EVP_DecryptInit_ex(EVP_CIPHER_CTX *ctx, const EVP_CIPHER *cipher, ENGINE *impl, const unsigned char *key, const unsigned char *iv);
int EVP_DecryptUpdate(EVP_CIPHER_CTX *ctx, unsigned char *out, int *outl, const unsigned char *in, int inl);
int EVP_EncryptFinal_ex(EVP_CIPHER_CTX *ctx, unsigned char *out, int *outl);
int EVP_EncryptInit_ex(EVP_CIPHER_CTX *ctx, const EVP_CIPHER *cipher, ENGINE *impl, const unsigned char *key, const unsigned char *iv);
int EVP_EncryptUpdate(EVP_CIPHER_CTX *ctx, unsigned char *out, int *outl, const unsigned char *in, int inl);
int EVP_PBE_scrypt(const char *pass, size_t passlen, const unsigned char *salt, size_t saltlen, uint64_t N, uint64_t r, uint64_t p, uint64_t maxmem, unsigned char *key, size_t keylen);
void EVP_PKEY_free(EVP_PKEY *pkey);
const char *OpenSSL_version(int type);
EVP_PKEY *PEM_read_bio_PrivateKey(BIO *bp, EVP_PKEY **x, hey_ossl_pem_password_cb cb, void *u);
X509 *PEM_read_bio_X509(BIO *bp, X509 **x, hey_ossl_pem_password_cb cb, void *u);
int RAND_bytes(unsigned char *buf, int num);
int SSL_accept(SSL *ssl);
int SSL_connect(SSL *ssl);
int SSL_CTX_check_private_key(const SSL_CTX *ctx);
long SSL_CTX_ctrl(SSL_CTX *ctx, int cmd, long larg, void *parg);
void SSL_CTX_free(SSL_CTX *ctx);
X509_STORE *SSL_CTX_get_cert_store(const SSL_CTX *ctx);
int SSL_CTX_load_verify_locations(SSL_CTX *ctx, const char *CAfile, const char *CApath);
SSL_CTX *SSL_CTX_new(const SSL_METHOD *meth);
int SSL_CTX_set_default_verify_paths(SSL_CTX *ctx);
void SSL_CTX_set_verify(SSL_CTX *ctx, int mode, hey_ossl_verify_cb callback);
int SSL_CTX_use_certificate(SSL_CTX *ctx, X509 *x);
int SSL_CTX_use_certificate_chain_file(SSL_CTX *ctx, const char *file);
int SSL_CTX_use_PrivateKey(SSL_CTX *ctx, EVP_PKEY *pkey);
int SSL_CTX_use_PrivateKey_file(SSL_CTX *ctx, const char *file, int type);
long SSL_ctrl(SSL *ssl, int cmd, long larg, void *parg);
void SSL_free(SSL *ssl);
int SSL_get_error(const SSL *s, int ret_code);
long SSL_get_verify_result(const SSL *ssl);
X509_VERIFY_PARAM *SSL_get0_param(SSL *ssl);
SSL *SSL_new(SSL_CTX *ctx);
int SSL_pending(const SSL *s);
int SSL_read(SSL *ssl, void *buf, int num);
int SSL_set_fd(SSL *s, int fd);
int SSL_shutdown(SSL *s);
int SSL_write(SSL *ssl, const void *buf, int num);
const SSL_METHOD *TLS_client_method(void);
const SSL_METHOD *TLS_server_method(void);
void X509_free(X509 *a);
int X509_STORE_add_cert(X509_STORE *ctx, X509 *x);
int X509_VERIFY_PARAM_set_hostflags(X509_VERIFY_PARAM *param, unsigned int flags);
int X509_VERIFY_PARAM_set1_host(X509_VERIFY_PARAM *param, const char *name, size_t namelen);
int X509_VERIFY_PARAM_set1_ip_asc(X509_VERIFY_PARAM *param, const char *ipasc);

/* Optional OpenSSL 3.2+ Argon2id KDF symbols (resolved softly; NULL on OpenSSL < 3.2). */
void EVP_KDF_CTX_free(EVP_KDF_CTX *ctx);
EVP_KDF_CTX *EVP_KDF_CTX_new(EVP_KDF *kdf);
int EVP_KDF_derive(EVP_KDF_CTX *ctx, unsigned char *key, size_t keylen, const OSSL_PARAM params[]);
EVP_KDF *EVP_KDF_fetch(OSSL_LIB_CTX *libctx, const char *algorithm, const char *properties);
void EVP_KDF_free(EVP_KDF *kdf);
OSSL_PARAM OSSL_PARAM_construct_end(void);
OSSL_PARAM OSSL_PARAM_construct_octet_string(const char *key, void *buf, size_t bsize);
OSSL_PARAM OSSL_PARAM_construct_uint32(const char *key, uint32_t *buf);

/* Optional OpenSSL 3.x / 3.5+ TLS introspection symbols (resolved softly; NULL if absent). */
void CRYPTO_free(void *ptr, const char *file, int line);
const char *OBJ_nid2sn(int n);
int OPENSSL_sk_num(const OPENSSL_STACK *st);
void *OPENSSL_sk_value(const OPENSSL_STACK *st, int i);
const char *SSL_CIPHER_get_name(const SSL_CIPHER *c);
const SSL_CIPHER *SSL_get_current_cipher(const SSL *s);
struct stack_st_X509 *SSL_get_peer_cert_chain(const SSL *s);
const char *SSL_get_version(const SSL *s);
const char *SSL_get0_group_name(SSL *s);
X509 *SSL_get1_peer_certificate(const SSL *s);
const char *SSL_group_to_name(SSL *s, int id);
int SSL_is_server(const SSL *s);
int SSL_session_reused(const SSL *s);
X509_NAME *X509_get_subject_name(const X509 *a);
char *X509_NAME_oneline(const X509_NAME *a, char *buf, int size);

#ifdef __cplusplus
}
#endif

#endif /* HEY_OPENSSL_ABI_H */
