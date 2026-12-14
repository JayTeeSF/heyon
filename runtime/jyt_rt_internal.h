// SPDX-License-Identifier: Apache-2.0
#ifndef JYT_RT_INTERNAL_H
#define JYT_RT_INTERNAL_H

#ifdef JYT_RT_BUNDLE_TU
#if defined(__GNUC__) || defined(__clang__)
#define JYT_RT_INTERNAL static __attribute__((unused))
#else
#define JYT_RT_INTERNAL static
#endif
#define JYT_RT_GLOBAL static
#define JYT_RT_GLOBAL_DECL static
#define JYT_RT_IN_CORE 1
#define JYT_RT_IN_CONTAINERS 1
#define JYT_RT_IN_BIGINT 1
#define JYT_RT_IN_IO_FS_PROC 1
#define JYT_RT_IN_ACTORS_JOBS 1
#define JYT_RT_IN_NET_WEB 1
#define JYT_RT_IN_TLS_CRYPTO 1
#define JYT_RT_IN_TENSOR 1
#else
#define JYT_RT_INTERNAL
#define JYT_RT_GLOBAL
#define JYT_RT_GLOBAL_DECL extern
#ifdef JYT_RT_MEMBER_CORE
#define JYT_RT_IN_CORE 1
#else
#define JYT_RT_IN_CORE 0
#endif
#ifdef JYT_RT_MEMBER_CONTAINERS
#define JYT_RT_IN_CONTAINERS 1
#else
#define JYT_RT_IN_CONTAINERS 0
#endif
#ifdef JYT_RT_MEMBER_BIGINT
#define JYT_RT_IN_BIGINT 1
#else
#define JYT_RT_IN_BIGINT 0
#endif
#ifdef JYT_RT_MEMBER_IO_FS_PROC
#define JYT_RT_IN_IO_FS_PROC 1
#else
#define JYT_RT_IN_IO_FS_PROC 0
#endif
#ifdef JYT_RT_MEMBER_ACTORS_JOBS
#define JYT_RT_IN_ACTORS_JOBS 1
#else
#define JYT_RT_IN_ACTORS_JOBS 0
#endif
#ifdef JYT_RT_MEMBER_NET_WEB
#define JYT_RT_IN_NET_WEB 1
#else
#define JYT_RT_IN_NET_WEB 0
#endif
#ifdef JYT_RT_MEMBER_TLS_CRYPTO
#define JYT_RT_IN_TLS_CRYPTO 1
#else
#define JYT_RT_IN_TLS_CRYPTO 0
#endif
#ifdef JYT_RT_MEMBER_TENSOR
#define JYT_RT_IN_TENSOR 1
#else
#define JYT_RT_IN_TENSOR 0
#endif
#endif

#if defined(__GNUC__) || defined(__clang__)
#define JYT_RT_INTERNAL_HELPER static __attribute__((unused))
#define JYT_RT_COLD_NOINLINE __attribute__((cold, noinline))
#else
#define JYT_RT_INTERNAL_HELPER static
#define JYT_RT_COLD_NOINLINE
#endif

#if defined(__clang__)
#define JYT_ALWAYS_INLINE __attribute__((always_inline))
#else
#define JYT_ALWAYS_INLINE
#endif

typedef struct JytValue (*JytWorkerContextFn)(struct JytValue message, void *context);
typedef void (*JytWorkerContextFreeFn)(void *context);

#define JYT_STOP_CHILD_DOWN 1
#define JYT_STOP_ACTOR_INIT 2
#define JYT_F_CLONE(v) ((v) ? jyt_value_clone(*(v)) : jyt_nil())

#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE 1
#endif
/* glibc counterpart to _DARWIN_C_SOURCE: without it sigaltstack/SA_ONSTACK vanish under -std=c11 and jyt_web_install_fatal_handlers fails to compile. */
#if defined(__linux__) && !defined(_DEFAULT_SOURCE)
#define _DEFAULT_SOURCE 1
#endif
#define _POSIX_C_SOURCE 200809L

#include "jyt_runtime.h"
#include "jyt_str.h"
#include "jyt_runtime_internal.h"
#include "jyt_native_abi.h"
#include "jyt_abi_assert.h"


#include <ctype.h>
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static inline const char *jyt_getenv_canon(const char *jayotee_name, const char *jyt_name, const char *alt_name) {
  const char *v = jayotee_name ? getenv(jayotee_name) : NULL;
  if (v && v[0] != '\0') return v;
  v = jyt_name ? getenv(jyt_name) : NULL;
  if (v && v[0] != '\0') return v;
  return alt_name ? getenv(alt_name) : NULL;
}
#include <strings.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/time.h>
#include <sys/socket.h>
#include <sys/uio.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <stdint.h>
#include <limits.h>
#include <math.h>
#include <sys/resource.h>
#include <fcntl.h>
#include <sys/file.h>
#include <dirent.h>
#include <poll.h>
#include <sched.h>
#include <time.h>
#include <unistd.h>
#include <sys/wait.h>
#include <spawn.h>
#if defined(_WIN32)
#include <direct.h>
#include <io.h>
#include <process.h>
#include <wchar.h>
#include "jyt_windows_platform.h"
#include "jyt_windows_iocp.h"
#if !defined(JYT_RUNTIME_NO_TLS_CLIENT) && !defined(JYT_RUNTIME_PLATFORM_TLS)
#define JYT_RUNTIME_PLATFORM_TLS 1
#endif
#if !defined(JYT_RUNTIME_NO_OPENSSL)
#define JYT_RUNTIME_NO_OPENSSL 1
#endif
#if !defined(JYT_RUNTIME_NO_TLS_SERVER)
#define JYT_RUNTIME_NO_TLS_SERVER 1
#endif
#if !defined(JYT_RUNTIME_NO_AEAD)
#define JYT_RUNTIME_NO_AEAD 1
#endif
#if !defined(JYT_RUNTIME_NO_PASSWORD_KDF)
#define JYT_RUNTIME_NO_PASSWORD_KDF 1
#endif
#include "jyt_windows_schannel.h"
#endif
#include <signal.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <sys/mman.h>
#if !defined(_WIN32)
#include <dlfcn.h>
#if !defined(__EMSCRIPTEN__)
#include <termios.h>
#endif
#if defined(__APPLE__)
#include <malloc/malloc.h>
#elif defined(__linux__) || defined(__ANDROID__)
#include <malloc.h>
#endif
#endif
#if defined(__linux__)
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <sys/syscall.h>
#include <sys/sysinfo.h>
#elif defined(__APPLE__) || defined(__FreeBSD__) || defined(__OpenBSD__) || defined(__NetBSD__)
#include <sys/event.h>
#endif
#if defined(__aarch64__)
#include <arm_neon.h>
#elif defined(__x86_64__)
#include <emmintrin.h>
#endif
#if defined(__APPLE__)
#include <TargetConditionals.h>
#include <mach-o/dyld.h>
#include <mach/mach.h>
#include <sys/sysctl.h>
#endif
#include <sys/utsname.h>
#if JYT_RT_IN_CONTAINERS
#include "jyt_opt_sketch.h"
#else
typedef struct JytOptThreadSketch JytOptThreadSketch;
#endif

/* tvOS/watchOS make spawn/exec/fork/system and sigaltstack calls COMPILE errors; both guards derive from TargetConditionals so a missing -D fails closed. */
#if defined(__APPLE__) && \
    ((defined(TARGET_OS_TV) && TARGET_OS_TV) || \
     (defined(TARGET_OS_WATCH) && TARGET_OS_WATCH))
#if !defined(JYT_RUNTIME_NO_PROCESS_SPAWN)
#define JYT_RUNTIME_NO_PROCESS_SPAWN 1
#endif
#if !defined(JYT_RUNTIME_NO_SIGALTSTACK)
#define JYT_RUNTIME_NO_SIGALTSTACK 1
#endif
/* TLS SERVER IS A PLATFORM CAPABILITY, NOT AN UNCONDITIONAL RUNTIME FEATURE.
 *
 * jyt_runtime_bundle.c compiles to ONE object, and a linker takes an object whole: every external symbol it
 * references must resolve even when the code referencing them is unreachable. So a TLS-server
 * implementation sitting unused in this file made OpenSSL's server API a MANDATORY native dependency
 * of every Hey program on every target -- including an Apple TV quiz app that never opens a socket.
 * That is how 1bef2febf (TLS server-side accept) stopped a downstream app from linking: it added
 * twelve undefined symbols (BIO_*, EVP_PKEY_free, PEM_read_bio_*, the SSL_CTX_use_* server setters,
 * SSL_CTX_check_private_key, SSL_accept, TLS_server_method) that no tvOS program can satisfy.
 *
 * WHY NOT STUB THEM. The tvOS lane already carries a hand-written bank of abort()ing fake OpenSSL
 * symbols (jyt_ios_tv/tools/jyt_tvos_link_stubs.c) whose own header calls regenerating it a
 * "standing maintenance tax". Growing that bank is the wrong direction and it is a SECURITY
 * direction: it makes "a binary containing TLS code that cannot do TLS" a linkable, shippable state,
 * maintained by hand, one careless edit from a silent no-op. X509_V_OK is 0, so a stub that returned
 * a value instead of aborting would report certificate verification as PASSED. Do not stub crypto.
 * Exclude the capability, so there is no TLS-server code in the binary to reach or to degrade.
 *
 * Derived from TargetConditionals like the two guards above, so a missing -D fails closed. */
#if !defined(JYT_RUNTIME_NO_TLS_SERVER)
#define JYT_RUNTIME_NO_TLS_SERVER 1
#endif
#if !defined(JYT_RUNTIME_NO_AEAD)
#define JYT_RUNTIME_NO_AEAD 1
#endif
#if !defined(JYT_RUNTIME_NO_PASSWORD_KDF)
#define JYT_RUNTIME_NO_PASSWORD_KDF 1
#endif
#endif /* tvOS/watchOS */

/* Apple mobile/embedded targets (iOS, iPadOS, tvOS, watchOS, visionOS) have no OpenSSL in the SDK;
 * wire TLS client directly to Apple's native Network.framework + Security.framework unless the caller
 * explicitly disables TLS client via -DJYT_RUNTIME_NO_TLS_CLIENT=1. */
#if defined(__APPLE__) && defined(TARGET_OS_IPHONE) && TARGET_OS_IPHONE
#if !defined(JYT_RUNTIME_NO_TLS_SERVER)
#define JYT_RUNTIME_NO_TLS_SERVER 1
#endif
#if !defined(JYT_RUNTIME_NO_AEAD)
#define JYT_RUNTIME_NO_AEAD 1
#endif
#if !defined(JYT_RUNTIME_NO_PASSWORD_KDF)
#define JYT_RUNTIME_NO_PASSWORD_KDF 1
#endif
#if !defined(JYT_RUNTIME_NO_TLS_CLIENT) && !defined(JYT_RUNTIME_APPLE_NW_TLS)
#define JYT_RUNTIME_APPLE_NW_TLS 1
#endif
#if !defined(JYT_RUNTIME_NO_OPENSSL)
#define JYT_RUNTIME_NO_OPENSSL 1
#endif
#endif

/* Desktop macOS: enable native Apple Network.framework TLS 1.2/1.3 client alongside Apple
 * CommonCrypto so macOS never requires Homebrew OpenSSL for client TLS or core crypto.
 * If OpenSSL 3 headers are absent at compile time (or JYT_RUNTIME_NO_OPENSSL is set), exclude
 * OpenSSL-only server/AEAD/scrypt features cleanly; if OpenSSL headers ARE present, both backends
 * are compiled and OpenSSL remains dlopen-on-first-use with automatic Network.framework fallback. */
#if defined(__APPLE__) && (!defined(TARGET_OS_IPHONE) || !TARGET_OS_IPHONE)
#if !defined(JYT_RUNTIME_NO_TLS_CLIENT) && !defined(JYT_RUNTIME_APPLE_NW_TLS)
#define JYT_RUNTIME_APPLE_NW_TLS 1
#endif
#if !defined(JYT_RUNTIME_NO_OPENSSL) && defined(__has_include)
#if !__has_include(<openssl/ssl.h>)
#define JYT_RUNTIME_NO_OPENSSL 1
#endif
#endif
#if defined(JYT_RUNTIME_NO_OPENSSL)
#if !defined(JYT_RUNTIME_NO_TLS_SERVER)
#define JYT_RUNTIME_NO_TLS_SERVER 1
#endif
#if !defined(JYT_RUNTIME_NO_AEAD)
#define JYT_RUNTIME_NO_AEAD 1
#endif
#if !defined(JYT_RUNTIME_NO_PASSWORD_KDF)
#define JYT_RUNTIME_NO_PASSWORD_KDF 1
#endif
#endif
#endif

/* PLATFORM CRYPTO IS A SMALL, TARGET-NEUTRAL SEAM. SHA-256 is implemented in-tree for every
 * target. A platform only supplies secure random bytes and constant-time compare. Apple wires those
 * to CommonCrypto/libSystem; other targets may provide JYT_RUNTIME_PLATFORM_CRYPTO_HEADER without
 * claiming to be Apple. PBKDF2 is target-neutral and uses the same in-tree SHA-256. */
#if defined(__APPLE__)
#if !defined(JYT_RUNTIME_PLATFORM_CRYPTO)
#define JYT_RUNTIME_PLATFORM_CRYPTO 1
#endif
#if !defined(JYT_RUNTIME_APPLE_CRYPTO)
#define JYT_RUNTIME_APPLE_CRYPTO 1
#endif
#endif

/* Target-neutral platform TLS client seam (for Android Conscrypt/SSLSocket, Windows Schannel, or
 * custom embedded TLS without OpenSSL). */
#if defined(JYT_RUNTIME_PLATFORM_TLS) && defined(JYT_RUNTIME_PLATFORM_TLS_HEADER)
#include JYT_RUNTIME_PLATFORM_TLS_HEADER
#endif

/* DERIVED, never set by hand. A target that can neither connect nor accept TLS cannot own a
 * JYT_IO_TLS handle, so the TLS arms inside ordinary I/O (jyt_io_read_once / jyt_io_write_once /
 * the reactor's readiness probe / handle teardown) are unreachable BY CONSTRUCTION. */
#if defined(JYT_RUNTIME_NO_TLS_CLIENT) && defined(JYT_RUNTIME_NO_TLS_SERVER)
#define JYT_RUNTIME_NO_TLS_HANDLE 1
#endif

/* DERIVED. OpenSSL is included only if some capability still needs it. When every consumer is either
 * excluded or served by a real platform implementation, the headers are not reached at all -- which
 * is how host-header contamination is removed at the root instead of being redirected with a -I. */
#if (defined(JYT_RUNTIME_NO_TLS_HANDLE) || \
     (defined(JYT_RUNTIME_NO_TLS_SERVER) && (defined(JYT_RUNTIME_APPLE_NW_TLS) || defined(JYT_RUNTIME_PLATFORM_TLS)))) && \
    defined(JYT_RUNTIME_NO_AEAD) && defined(JYT_RUNTIME_NO_PASSWORD_KDF) && defined(JYT_RUNTIME_PLATFORM_CRYPTO)
#if !defined(JYT_RUNTIME_NO_OPENSSL)
#define JYT_RUNTIME_NO_OPENSSL 1
#endif
#endif

#if JYT_RT_IN_TLS_CRYPTO
#if defined(JYT_RUNTIME_APPLE_NW_TLS) && !defined(JYT_RUNTIME_NO_TLS_CLIENT)
#include <Network/Network.h>
#include <Security/Security.h>
#include <CoreFoundation/CoreFoundation.h>
#include <dispatch/dispatch.h>
#endif

#if !defined(JYT_RUNTIME_NO_OPENSSL)
#if defined(__linux__) || defined(JYT_RUNTIME_FORCE_CLEAN_ROOM_OPENSSL_ABI)
#define JYT_OPENSSL_CLEAN_ROOM_ABI 1
#include "jyt_openssl_abi.h"
#elif defined(__has_include)
#if __has_include(<openssl/ssl.h>)
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/rand.h>
#include <openssl/crypto.h>
#include <openssl/ssl.h>
#if OPENSSL_VERSION_NUMBER >= 0x30200000L
#include <openssl/core_names.h>
#include <openssl/kdf.h>
#include <openssl/params.h>
#endif
#include <openssl/x509v3.h>
#include <openssl/pem.h>
#else
#define JYT_OPENSSL_CLEAN_ROOM_ABI 1
#include "jyt_openssl_abi.h"
#endif
#else
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/rand.h>
#include <openssl/crypto.h>
#include <openssl/ssl.h>
#if OPENSSL_VERSION_NUMBER >= 0x30200000L
#include <openssl/core_names.h>
#include <openssl/kdf.h>
#include <openssl/params.h>
#endif
#include <openssl/x509v3.h>
#include <openssl/pem.h>
#endif
#endif
#endif /* JYT_RT_IN_TLS_CRYPTO */

#if JYT_RT_IN_TLS_CRYPTO && !defined(JYT_RUNTIME_NO_OPENSSL)
/* OPENSSL IS LOADED ON FIRST USE, NOT AT PROGRAM START.
 *
 * Every program that uses the runtime used to load libssl and libcrypto and run libcrypto's initialiser before
 * main, though most never open TLS. Dead-stripping the TLS code
 * does not help on Mach-O, where both linkers keep a library that any input object references, even from code
 * they removed. So the runtime references no OpenSSL symbol at all: each call below goes through
 * jyt_openssl_table, which dlopens the two libraries the first time TLS or crypto runs. They are found through
 * the app's run path (the OpenSSL prefix, or the distribution's lib/hey/native), then the system search. On Linux
 * no libssl-dev headers or -lssl/-lcrypto link flags are needed: jyt_openssl_abi.h supplies the clean-room ABI
 * and dlopen probes libssl.so.3/libcrypto.so.3 (falling back to libssl.so.1.1/libcrypto.so.1.1). If they
 * cannot be loaded, Tls.available? answers false and
 * a TLS or crypto operation fails with a message naming the library -- it never degrades to plaintext. */
#if defined(JYT_OPENSSL_CLEAN_ROOM_ABI) || OPENSSL_VERSION_NUMBER >= 0x30200000L
#define JYT_OPENSSL_HAS_KDF_TABLE 1
#define JYT_OPENSSL_KDF_SYMBOLS(X) \
  X(EVP_KDF_CTX_free) X(EVP_KDF_CTX_new) X(EVP_KDF_derive) X(EVP_KDF_fetch) X(EVP_KDF_free) \
  X(OSSL_PARAM_construct_end) X(OSSL_PARAM_construct_octet_string) X(OSSL_PARAM_construct_uint32)
#else
#define JYT_OPENSSL_HAS_KDF_TABLE 0
#define JYT_OPENSSL_KDF_SYMBOLS(X)
#endif
#define JYT_OPENSSL_SYMBOLS(X) \
  X(BIO_free) X(BIO_new_mem_buf) X(CRYPTO_memcmp) X(d2i_X509_fp) X(ERR_clear_error) X(ERR_error_string_n) \
  X(ERR_peek_last_error) X(EVP_aes_256_gcm) X(EVP_CIPHER_CTX_ctrl) X(EVP_CIPHER_CTX_free) X(EVP_CIPHER_CTX_new) \
  X(EVP_DecryptFinal_ex) X(EVP_DecryptInit_ex) X(EVP_DecryptUpdate) X(EVP_EncryptFinal_ex) X(EVP_EncryptInit_ex) \
  X(EVP_EncryptUpdate) X(EVP_PBE_scrypt) X(EVP_PKEY_free) X(OpenSSL_version) X(PEM_read_bio_PrivateKey) \
  X(PEM_read_bio_X509) X(RAND_bytes) X(SSL_accept) X(SSL_connect) X(SSL_CTX_check_private_key) X(SSL_CTX_ctrl) \
  X(SSL_CTX_free) X(SSL_CTX_get_cert_store) X(SSL_CTX_load_verify_locations) X(SSL_CTX_new) \
  X(SSL_CTX_set_default_verify_paths) X(SSL_CTX_set_verify) X(SSL_CTX_use_certificate) \
  X(SSL_CTX_use_certificate_chain_file) X(SSL_CTX_use_PrivateKey) X(SSL_CTX_use_PrivateKey_file) X(SSL_ctrl) \
  X(SSL_free) X(SSL_get_error) X(SSL_get_verify_result) X(SSL_get0_param) X(SSL_new) X(SSL_pending) X(SSL_read) \
  X(SSL_set_fd) X(SSL_shutdown) X(SSL_write) X(TLS_client_method) X(TLS_server_method) X(X509_free) \
  X(X509_STORE_add_cert) X(X509_VERIFY_PARAM_set_hostflags) X(X509_VERIFY_PARAM_set1_host) \
  X(X509_VERIFY_PARAM_set1_ip_asc)

typedef struct JytOpenSslTable {
#define JYT_OPENSSL_FIELD(name) __typeof__(&name) name;
  JYT_OPENSSL_SYMBOLS(JYT_OPENSSL_FIELD)
  JYT_OPENSSL_KDF_SYMBOLS(JYT_OPENSSL_FIELD)
#undef JYT_OPENSSL_FIELD
} JytOpenSslTable;

static JytOpenSslTable jyt_openssl_loaded;
static int jyt_openssl_ready;
static int jyt_openssl_kdf_ready;
static char jyt_openssl_load_error[512];
static pthread_once_t jyt_openssl_once = PTHREAD_ONCE_INIT;

#if defined(JYT_OPENSSL_CLEAN_ROOM_ABI)
#define JYT_OPENSSL_SONAME_VERSION "3"
#elif defined(OPENSSL_VERSION_MAJOR) && OPENSSL_VERSION_MAJOR >= 3
#define JYT_OPENSSL_SONAME_VERSION JYT_OPENSSL_STRINGIFY(OPENSSL_VERSION_MAJOR)
#else
#define JYT_OPENSSL_SONAME_VERSION "1.1"
#endif
#define JYT_OPENSSL_STRINGIFY_INNER(x) #x
#define JYT_OPENSSL_STRINGIFY(x) JYT_OPENSSL_STRINGIFY_INNER(x)

#if defined(__APPLE__)
JYT_RT_INTERNAL_HELPER void *jyt_openssl_open(const char *library) {
  char name[256];
  char path[1024];
  snprintf(name, sizeof(name), "lib%s." JYT_OPENSSL_SONAME_VERSION ".dylib", library);
  const char *env_dir = jyt_getenv_canon("JAYOTEE_OPENSSL_LIB_DIR", "JYT_OPENSSL_LIB_DIR", "JYT_OPENSSL_LIB_DIR");
  if (env_dir && env_dir[0] != '\0') {
    snprintf(path, sizeof(path), "%s/%s", env_dir, name);
    void *env_handle = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    if (env_handle) return env_handle;
  }
  const char *env_prefix = jyt_getenv_canon("JAYOTEE_OPENSSL_PREFIX", "JYT_OPENSSL_PREFIX", "JYT_OPENSSL_PREFIX");
  if (env_prefix && env_prefix[0] != '\0' && strcmp(env_prefix, "none") != 0) {
    snprintf(path, sizeof(path), "%s/lib/%s", env_prefix, name);
    void *pfx_handle = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    if (pfx_handle) return pfx_handle;
  }
  snprintf(path, sizeof(path), "@rpath/%s", name);
  void *handle = dlopen(path, RTLD_NOW | RTLD_LOCAL);
  if (handle) return handle;
  void *found = dlopen(name, RTLD_NOW | RTLD_LOCAL);
  if (found) return found;
  static const char *const fallback_dirs[] = {
    "/opt/homebrew/opt/openssl@3/lib",
    "/usr/local/opt/openssl@3/lib",
    "/opt/homebrew/opt/openssl/lib",
    "/usr/local/opt/openssl/lib",
    "/opt/local/lib"
  };
  for (size_t i = 0; i < sizeof(fallback_dirs) / sizeof(fallback_dirs[0]); i++) {
    snprintf(path, sizeof(path), "%s/%s", fallback_dirs[i], name);
    void *fb = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    if (fb) return fb;
  }
  const char *reason = dlerror();
  snprintf(jyt_openssl_load_error, sizeof(jyt_openssl_load_error), "could not load OpenSSL %s: %s", name, reason ? reason : "not found");
  return NULL;
}
#else
static int jyt_openssl_open_pair(void **crypto_out, void **ssl_out) {
  static const char *const sonames[] = { "3", "1.1", "" };
  for (size_t i = 0; i < 3U; i++) {
    char cname[64], sname[64];
    if (sonames[i][0] != '\0') {
      snprintf(cname, sizeof(cname), "libcrypto.so.%s", sonames[i]);
      snprintf(sname, sizeof(sname), "libssl.so.%s", sonames[i]);
    } else {
      snprintf(cname, sizeof(cname), "libcrypto.so");
      snprintf(sname, sizeof(sname), "libssl.so");
    }
    void *c = dlopen(cname, RTLD_NOW | RTLD_LOCAL);
    if (!c) continue;
    void *s = dlopen(sname, RTLD_NOW | RTLD_LOCAL);
    if (s) {
      *crypto_out = c;
      *ssl_out = s;
      return 1;
    }
    dlclose(c);
  }
  const char *reason = dlerror();
  snprintf(jyt_openssl_load_error, sizeof(jyt_openssl_load_error),
           "could not load matching OpenSSL pair libssl.so.3/libcrypto.so.3 (or 1.1): %s",
           reason ? reason : "not found");
  return 0;
}
#endif

JYT_RT_INTERNAL_HELPER void jyt_openssl_load(void) {
  void *crypto = NULL;
  void *ssl = NULL;
#ifdef __APPLE__
  crypto = jyt_openssl_open("crypto");
  ssl = crypto ? jyt_openssl_open("ssl") : NULL;
  if (!ssl) {
    if (crypto) dlclose(crypto);
    return;
  }
#else
  if (!jyt_openssl_open_pair(&crypto, &ssl)) return;
#endif
#define JYT_OPENSSL_RESOLVE(symbol) \
  jyt_openssl_loaded.symbol = (__typeof__(&symbol))dlsym(ssl, #symbol); \
  if (!jyt_openssl_loaded.symbol) jyt_openssl_loaded.symbol = (__typeof__(&symbol))dlsym(crypto, #symbol); \
  if (!jyt_openssl_loaded.symbol) { \
    snprintf(jyt_openssl_load_error, sizeof(jyt_openssl_load_error), "OpenSSL has no %s", #symbol); \
    dlclose(ssl); \
    dlclose(crypto); \
    return; \
  }
  JYT_OPENSSL_SYMBOLS(JYT_OPENSSL_RESOLVE)
#undef JYT_OPENSSL_RESOLVE
#if JYT_OPENSSL_HAS_KDF_TABLE
  int all_kdf = 1;
#define JYT_OPENSSL_RESOLVE_OPT(symbol) \
  jyt_openssl_loaded.symbol = (__typeof__(&symbol))dlsym(crypto, #symbol); \
  if (!jyt_openssl_loaded.symbol) jyt_openssl_loaded.symbol = (__typeof__(&symbol))dlsym(ssl, #symbol); \
  if (!jyt_openssl_loaded.symbol) all_kdf = 0;
  JYT_OPENSSL_KDF_SYMBOLS(JYT_OPENSSL_RESOLVE_OPT)
#undef JYT_OPENSSL_RESOLVE_OPT
  jyt_openssl_kdf_ready = all_kdf;
#else
  jyt_openssl_kdf_ready = 0;
#endif
  jyt_openssl_ready = 1;
}

static int jyt_openssl_available(void) {
  pthread_once(&jyt_openssl_once, jyt_openssl_load);
  return jyt_openssl_ready;
}

JYT_RT_INTERNAL_HELPER int jyt_openssl_kdf_available(void) {
  return jyt_openssl_available() && jyt_openssl_kdf_ready;
}

static const JytOpenSslTable *jyt_openssl_table(void) {
  if (!jyt_openssl_available()) jyt_fail(jyt_string(jyt_openssl_load_error));
  return &jyt_openssl_loaded;
}

/* From here on every OpenSSL name is a call through the loaded table. */
#define BIO_free (jyt_openssl_table()->BIO_free)
#define BIO_new_mem_buf (jyt_openssl_table()->BIO_new_mem_buf)
#define CRYPTO_memcmp (jyt_openssl_table()->CRYPTO_memcmp)
#define d2i_X509_fp (jyt_openssl_table()->d2i_X509_fp)
#define ERR_clear_error (jyt_openssl_table()->ERR_clear_error)
#define ERR_error_string_n (jyt_openssl_table()->ERR_error_string_n)
#define ERR_peek_last_error (jyt_openssl_table()->ERR_peek_last_error)
#define EVP_aes_256_gcm (jyt_openssl_table()->EVP_aes_256_gcm)
#define EVP_CIPHER_CTX_ctrl (jyt_openssl_table()->EVP_CIPHER_CTX_ctrl)
#define EVP_CIPHER_CTX_free (jyt_openssl_table()->EVP_CIPHER_CTX_free)
#define EVP_CIPHER_CTX_new (jyt_openssl_table()->EVP_CIPHER_CTX_new)
#define EVP_DecryptFinal_ex (jyt_openssl_table()->EVP_DecryptFinal_ex)
#define EVP_DecryptInit_ex (jyt_openssl_table()->EVP_DecryptInit_ex)
#define EVP_DecryptUpdate (jyt_openssl_table()->EVP_DecryptUpdate)
#define EVP_EncryptFinal_ex (jyt_openssl_table()->EVP_EncryptFinal_ex)
#define EVP_EncryptInit_ex (jyt_openssl_table()->EVP_EncryptInit_ex)
#define EVP_EncryptUpdate (jyt_openssl_table()->EVP_EncryptUpdate)
#define EVP_PBE_scrypt (jyt_openssl_table()->EVP_PBE_scrypt)
#define EVP_PKEY_free (jyt_openssl_table()->EVP_PKEY_free)
#define OpenSSL_version (jyt_openssl_table()->OpenSSL_version)
#define PEM_read_bio_PrivateKey (jyt_openssl_table()->PEM_read_bio_PrivateKey)
#define PEM_read_bio_X509 (jyt_openssl_table()->PEM_read_bio_X509)
#define RAND_bytes (jyt_openssl_table()->RAND_bytes)
#define SSL_accept (jyt_openssl_table()->SSL_accept)
#define SSL_connect (jyt_openssl_table()->SSL_connect)
#define SSL_CTX_check_private_key (jyt_openssl_table()->SSL_CTX_check_private_key)
#define SSL_CTX_ctrl (jyt_openssl_table()->SSL_CTX_ctrl)
#define SSL_CTX_free (jyt_openssl_table()->SSL_CTX_free)
#define SSL_CTX_get_cert_store (jyt_openssl_table()->SSL_CTX_get_cert_store)
#define SSL_CTX_load_verify_locations (jyt_openssl_table()->SSL_CTX_load_verify_locations)
#define SSL_CTX_new (jyt_openssl_table()->SSL_CTX_new)
#define SSL_CTX_set_default_verify_paths (jyt_openssl_table()->SSL_CTX_set_default_verify_paths)
#define SSL_CTX_set_verify (jyt_openssl_table()->SSL_CTX_set_verify)
#define SSL_CTX_use_certificate (jyt_openssl_table()->SSL_CTX_use_certificate)
#define SSL_CTX_use_certificate_chain_file (jyt_openssl_table()->SSL_CTX_use_certificate_chain_file)
#define SSL_CTX_use_PrivateKey (jyt_openssl_table()->SSL_CTX_use_PrivateKey)
#define SSL_CTX_use_PrivateKey_file (jyt_openssl_table()->SSL_CTX_use_PrivateKey_file)
#define SSL_ctrl (jyt_openssl_table()->SSL_ctrl)
#define SSL_free (jyt_openssl_table()->SSL_free)
#define SSL_get_error (jyt_openssl_table()->SSL_get_error)
#define SSL_get_verify_result (jyt_openssl_table()->SSL_get_verify_result)
#define SSL_get0_param (jyt_openssl_table()->SSL_get0_param)
#define SSL_new (jyt_openssl_table()->SSL_new)
#define SSL_pending (jyt_openssl_table()->SSL_pending)
#define SSL_read (jyt_openssl_table()->SSL_read)
#define SSL_set_fd (jyt_openssl_table()->SSL_set_fd)
#define SSL_shutdown (jyt_openssl_table()->SSL_shutdown)
#define SSL_write (jyt_openssl_table()->SSL_write)
#define TLS_client_method (jyt_openssl_table()->TLS_client_method)
#define TLS_server_method (jyt_openssl_table()->TLS_server_method)
#define X509_free (jyt_openssl_table()->X509_free)
#define X509_STORE_add_cert (jyt_openssl_table()->X509_STORE_add_cert)
#define X509_VERIFY_PARAM_set_hostflags (jyt_openssl_table()->X509_VERIFY_PARAM_set_hostflags)
#define X509_VERIFY_PARAM_set1_host (jyt_openssl_table()->X509_VERIFY_PARAM_set1_host)
#define X509_VERIFY_PARAM_set1_ip_asc (jyt_openssl_table()->X509_VERIFY_PARAM_set1_ip_asc)
#if JYT_OPENSSL_HAS_KDF_TABLE
#define EVP_KDF_CTX_free (jyt_openssl_table()->EVP_KDF_CTX_free)
#define EVP_KDF_CTX_new (jyt_openssl_table()->EVP_KDF_CTX_new)
#define EVP_KDF_derive (jyt_openssl_table()->EVP_KDF_derive)
#define EVP_KDF_fetch (jyt_openssl_table()->EVP_KDF_fetch)
#define EVP_KDF_free (jyt_openssl_table()->EVP_KDF_free)
#define OSSL_PARAM_construct_end (jyt_openssl_table()->OSSL_PARAM_construct_end)
#define OSSL_PARAM_construct_octet_string (jyt_openssl_table()->OSSL_PARAM_construct_octet_string)
#define OSSL_PARAM_construct_uint32 (jyt_openssl_table()->OSSL_PARAM_construct_uint32)
#endif
#endif

#if defined(JYT_RUNTIME_APPLE_CRYPTO)
#include <CommonCrypto/CommonRandom.h>
#endif

#if defined(JYT_RUNTIME_PLATFORM_CRYPTO) && !defined(JYT_RUNTIME_APPLE_CRYPTO)
#if !defined(JYT_RUNTIME_PLATFORM_CRYPTO_HEADER)
#error "JYT_RUNTIME_PLATFORM_CRYPTO requires JYT_RUNTIME_PLATFORM_CRYPTO_HEADER off Apple"
#endif
#include JYT_RUNTIME_PLATFORM_CRYPTO_HEADER
#endif

#if defined(JYT_RUNTIME_APPLE_CRYPTO)
JYT_RT_INTERNAL_HELPER int jyt_runtime_platform_random_bytes(unsigned char *out, size_t length) {
  return CCRandomGenerateBytes(out, length) == kCCSuccess;
}

JYT_RT_INTERNAL_HELPER int jyt_runtime_platform_constant_time_bcmp(const void *left, const void *right, size_t length) {
  return timingsafe_bcmp(left, right, length);
}
#endif

extern char **environ;

/* The capability profile is read from the environment once per process, at first use, and kept:
 * Native.call and file I/O ask on every operation, and getenv takes a libc lock that every thread
 * shares. pthread_once makes the one read safe against threads asking at the same time. The read
 * count is reported by JYT_STATS so a gate can see it stays at one. */
#if JYT_RT_IN_CORE
JYT_RT_GLOBAL pthread_once_t jyt_browser_capability_profile_once = PTHREAD_ONCE_INIT;
JYT_RT_GLOBAL int jyt_browser_capability_profile_browser = 0;
JYT_RT_GLOBAL _Atomic unsigned long jyt_browser_capability_profile_reads = 0;
#else
JYT_RT_GLOBAL_DECL pthread_once_t jyt_browser_capability_profile_once;
JYT_RT_GLOBAL_DECL int jyt_browser_capability_profile_browser;
JYT_RT_GLOBAL_DECL _Atomic unsigned long jyt_browser_capability_profile_reads;
#endif

JYT_RT_INTERNAL_HELPER void jyt_browser_capability_profile_read(void) {
  const char *profile = jyt_test_hook_getenv("JYT_CAPABILITY_PROFILE");
  atomic_fetch_add_explicit(&jyt_browser_capability_profile_reads, 1, memory_order_relaxed);
  jyt_browser_capability_profile_browser = profile && strcmp(profile, "browser") == 0;
}

static int jyt_browser_capability_profile_enabled(void) {
  pthread_once(&jyt_browser_capability_profile_once, jyt_browser_capability_profile_read);
  return jyt_browser_capability_profile_browser;
}

JYT_RT_INTERNAL_HELPER void jyt_browser_capability_require(const char *capability) {
  if (!jyt_browser_capability_profile_enabled()) return;
  char message[256];
  snprintf(message, sizeof(message),
           "browser capability profile denies %s",
           capability ? capability : "this operation");
  jyt_runtime_error(message);
}

/* Some macOS SDKs hide mkdtemp under strict C11 despite POSIX.1-2008. */
extern char *mkdtemp(char *);

/* Compact 16-byte inline mailbox slot for small messages (scalars, actor/container handles, SSO strings <= 13 B). */
typedef union JytInlineMsg {
  struct {
    uint8_t kind;
    uint8_t flags; /* 0 = 8-byte payload in word; 1 = inline short string of length `len` in s.inline_str */
    uint8_t len;
    uint8_t pad;
    uint32_t extra;
    uint64_t word;
  } w;
  struct {
    uint8_t kind;
    uint8_t flags;
    uint8_t len;
    char inline_str[13];
  } s;
} JytInlineMsg;
_Static_assert(sizeof(JytInlineMsg) == 16, "JytInlineMsg must be exactly 16 bytes");

#define JYT_MSG_BATCH_CAP 64u

typedef struct JytMessage {
  JytValue value;
  struct JytMessage *next;
  /* Meaningful only on a pooled actor's mailbox head between turns: how many messages head..tail holds. It sits in what was malloc padding, so it costs nothing per message. */
  unsigned int backlog;
  /* 0 = single JytMessage using `value`; >0 = JytMsgBatch header with `batch_count` packed JytInlineMsg slots. */
  unsigned short batch_count;
  unsigned short batch_head;
} JytMessage;

typedef struct JytMsgBatch {
  JytMessage hdr;
  JytInlineMsg slots[JYT_MSG_BATCH_CAP];
} JytMsgBatch;

typedef struct {
  size_t count;
  JytValue *values;
} JytActorArgs;

/* Insertion-ordered: key order is OBSERVABLE on JSON round-trip and an overwrite keeps its position. That ordering is a semantic contract, not an implementation detail. For lookup cost, read `JytJsonObject.index` in jyt_runtime_internal.h rather than a number restated here. */
/* JytJsonPair and JytJsonObject live in jyt_runtime_internal.h so the private generated compiler-node layer shares their exact ABI. */

/* General records only: a shaped record has no JytJsonPair, so everything else iterates with JYT_JSON_FOREACH_KV. */
/* `obj` is evaluated twice so it must be side-effect free; a JytJsonPair* is invalidated by any set_take appending to the same object -- read the value first. */
#define JYT_JSON_FOREACH(pair, obj)                                            \
  for (JytJsonPair *pair = jyt_json_entries_begin(obj),                        \
                   *pair##__end = jyt_json_entries_end(obj);                   \
       pair != pair##__end; ++pair)                                            \
    if ((pair)->key != NULL)

/* NULL/NULL for an empty or absent object, so the loop runs zero times without forming NULL + 0 (undefined behaviour). */
static inline JytJsonPair *jyt_json_entries_begin(const JytJsonObject *object) {
  return (object && object->count) ? object->entries : NULL;
}
static inline JytJsonPair *jyt_json_entries_end(const JytJsonObject *object) {
  return (object && object->count) ? object->entries + object->count : NULL;
}
static inline size_t jyt_json_object_count(const JytJsonObject *object) {
  return object ? object->count : 0;
}

/* Record read accessors. Code outside the storage internals (allocation, growth, release, clone,
 * set, delete, the hash index, shape names) reads keys and values ONLY through these, so a second
 * record representation needs to teach just these and the write paths. `i` must be below count. */
/* OPTION C2: a shaped record's values start where a general record's index pointer is. Its block,
 * 24 + 32 * count bytes with count >= 1, is never smaller than the general header, which is what lets
 * jyt_json_object_unshape rewrite it as a general record in place. */
#define JYT_JSON_SHAPED_VALUES_OFFSET offsetof(JytJsonObject, index)
_Static_assert(offsetof(JytJsonObject, index) == 24, "a shaped record's values follow a 24-byte header");
_Static_assert(sizeof(JytJsonObject) <= offsetof(JytJsonObject, index) + sizeof(JytValue), "a one-key shaped record must fit the general header");
static inline int jyt_json_object_is_shaped(const JytJsonObject *object) {
  return (object->capacity & JYT_JSON_SHAPED_FLAG) != 0;
}
static inline int jyt_json_object_is_flat(const JytJsonObject *object) {
  return (object->capacity & JYT_JSON_FLAT_FLAG) != 0;
}
static inline const JytFlatRecordDesc *jyt_json_flat_desc(const JytJsonObject *object) {
  return (const JytFlatRecordDesc *)(const void *)object->entries;
}
static inline const char *const *jyt_json_shaped_keys(const JytJsonObject *object) {
  return (const char *const *)(const void *)object->entries;
}
static inline JytValue *jyt_json_shaped_values(JytJsonObject *object) {
  return (JytValue *)(void *)((unsigned char *)object + JYT_JSON_SHAPED_VALUES_OFFSET);
}
static inline const char *jyt_json_key_at(const JytJsonObject *object, uint32_t i) {
  if (jyt_json_object_is_shaped(object)) return jyt_json_shaped_keys(object)[i];
  if (jyt_json_object_is_flat(object)) return jyt_json_flat_desc(object)->keys[i];
  return object->entries[i].key;
}
static inline JytValue *jyt_json_flat_slot_value_into(JytJsonObject *object, uint32_t i, JytValue *tmp) {
  const JytFlatRecordDesc *desc = jyt_json_flat_desc(object);
  unsigned char *base = (unsigned char *)object + desc->offsets[i];
  uint8_t sk = desc->slot_kinds[i];
  if (sk == JYT_FLAT_SLOT_VALUE) return (JytValue *)(void *)base;
  memset(tmp, 0, sizeof(*tmp));
  tmp->box_refs = ((uint32_t)1u << 30); /* immortal stack sentinel */
  if (sk == JYT_FLAT_SLOT_I64) {
    int64_t iv;
    memcpy(&iv, base, sizeof(iv));
    tmp->kind = JYT_INT;
    tmp->as.int_value = (long)iv;
  } else if (sk == JYT_FLAT_SLOT_F64) {
    double fv;
    memcpy(&fv, base, sizeof(fv));
    tmp->kind = JYT_FLOAT;
    tmp->as.float_value = fv;
  } else if (sk == JYT_FLAT_SLOT_BOOL) {
    tmp->kind = JYT_BOOL;
    tmp->as.bool_value = (*base != 0) ? 1 : 0;
  } else {
    tmp->kind = JYT_NIL;
  }
  return tmp;
}
static inline int jyt_json_flat_slot_try_write(JytJsonObject *object, uint32_t i, JytValue value) {
  const JytFlatRecordDesc *desc = jyt_json_flat_desc(object);
  unsigned char *base = (unsigned char *)object + desc->offsets[i];
  uint8_t sk = desc->slot_kinds[i];
  if (sk == JYT_FLAT_SLOT_VALUE) {
    JytValue *slot = (JytValue *)(void *)base;
    JytValue old = *slot;
    *slot = jyt_value_for_storage(value);
    if (old.kind != JYT_NIL) jyt_value_release(old);
    return 1;
  }
  if (sk == JYT_FLAT_SLOT_I64 && value.kind == JYT_INT) {
    int64_t iv = (int64_t)value.as.int_value;
    memcpy(base, &iv, sizeof(iv));
    return 1;
  }
  if (sk == JYT_FLAT_SLOT_F64 && value.kind == JYT_FLOAT) {
    double fv = value.as.float_value;
    memcpy(base, &fv, sizeof(fv));
    return 1;
  }
  if (sk == JYT_FLAT_SLOT_BOOL && value.kind == JYT_BOOL) {
    *base = value.as.bool_value ? 1u : 0u;
    return 1;
  }
  if (sk == JYT_FLAT_SLOT_NIL && value.kind == JYT_NIL) {
    return 1;
  }
  return 0;
}
/* One borrowed display view: existing Strings retain their authoritative
 * length; other values retain the existing owned formatting conversion. */
typedef struct JytTextView {
  const char *data;
  size_t length;
  char *owned;
} JytTextView;


JYT_RT_INTERNAL_HELPER JytTextView jyt_text_view(const JytValue *value) {
  JytTextView view;
  view.owned = NULL;
  if (value->kind == JYT_STRING) {
    view.data = jyt_string_value_data(value);
    view.length = jyt_string_value_length(value);
  } else {
    view.owned = jyt_value_to_owned_cstr(*value);
    view.data = view.owned;
    view.length = strlen(view.data);
  }
  return view;
}

/* All counted data crossing an actual C-string ABI is checked while its
 * immutable owner is held. Callers must propagate false before any effect. */
JYT_RT_INTERNAL_HELPER int jyt_cstr_range_valid(const char *data, size_t length) {
  return !((!data && length) || (length && memchr(data, 0, length)));
}

JYT_RT_INTERNAL_HELPER void jyt_cstr_range_error(const char *context) {
  char message[224];
  snprintf(message, sizeof(message), "%s: embedded NUL cannot cross a C-string boundary", context);
  jyt_runtime_error(message);
}

JYT_RT_INTERNAL_HELPER int jyt_cstr_range_require(const char *data, size_t length, const char *context) {
  if (!jyt_cstr_range_valid(data, length)) {
    jyt_cstr_range_error(context);
    return 0;
  }
  return 1;
}

JYT_RT_INTERNAL_HELPER int jyt_cstr_value_require(JytValue value, const char *context) {
  return value.kind != JYT_STRING || jyt_cstr_range_require(jyt_string_value_data(&value), jyt_string_value_length(&value), context);
}

/* A C-string loan owns its String and its terminator scratch at the caller's
 * stable address. Opened loans close in LIFO order; ordinary unwind releases
 * abandoned loans through the same registered String cleanup owner. */
typedef struct JytCstrLease {
  JytStr value;
  char scratch[13];
  void *slots[1];
  JytFrameCleanup frame;
} JytCstrLease;

JYT_RT_INTERNAL_HELPER void jyt_cstr_lease_init(JytCstrLease *lease) {
  lease->value = jyt_str_empty();
  lease->slots[0] = &lease->value;
  jyt_frame_cleanup_push(&lease->frame, lease->slots, "S", 1);
}

JYT_RT_INTERNAL_HELPER void jyt_cstr_lease_close(JytCstrLease *lease) {
  jyt_str_release(&lease->value);
  lease->value = jyt_str_empty();
  jyt_frame_cleanup_pop(&lease->frame);
}

JYT_RT_INTERNAL_HELPER const char *jyt_cstr_lease_finish(JytCstrLease *lease) {
  char *heap = NULL;
  const char *text = jyt_str_cstr(&lease->value, lease->scratch, sizeof(lease->scratch), &heap);
  /* Unbox supplies owned/static/short storage, so scratch13 always suffices. */
  if (heap) { free(heap); abort(); }
  return text;
}

/* NULL means a returning refusal and the new frame is already closed. A
 * non-NULL result (including empty String) requires one matching close. */
JYT_RT_INTERNAL_HELPER const char *jyt_cstr_lease_open(JytCstrLease *lease, const JytValue *value,
                                      const char *context) {
  jyt_cstr_lease_init(lease);
  if (!value || value->kind != JYT_STRING) {
    jyt_runtime_fail(JYT_FAILURE_CONVERSION, "C-string lease requires a String");
    jyt_cstr_lease_close(lease);
    return NULL;
  }
  if (!jyt_cstr_range_require(jyt_string_value_data(value), jyt_string_value_length(value), context)) {
    jyt_cstr_lease_close(lease);
    return NULL;
  }
  lease->value = jyt_llvm_string_unbox(value);
  return jyt_cstr_lease_finish(lease);
}

/* Consumes the original credit before a NUL diagnostic or C effect can
 * abandon it. Other owned C arguments need their own registered V slots. */
JYT_RT_INTERNAL_HELPER const char *jyt_cstr_lease_take(JytCstrLease *lease, JytValue *source,
                                      const char *context) {
  jyt_cstr_lease_init(lease);
  if (!source || source->kind != JYT_STRING) {
    if (source) { jyt_value_release(*source); *source = jyt_nil(); }
    jyt_runtime_fail(JYT_FAILURE_CONVERSION, "C-string lease requires a String");
    jyt_cstr_lease_close(lease);
    return NULL;
  }
  lease->value = jyt_llvm_string_unbox(source);
  jyt_value_release(*source);
  *source = jyt_nil();
  if (!jyt_cstr_range_require(jyt_str_data(&lease->value), jyt_str_length(&lease->value), context)) {
    jyt_cstr_lease_close(lease);
    return NULL;
  }
  return jyt_cstr_lease_finish(lease);
}

/* Normal-return counterpart of the V unwind rule. Only private frames whose
 * slots are owned stack values use this helper; moved slots must already be Nil. */
JYT_RT_INTERNAL_HELPER void jyt_owned_values_close(JytFrameCleanup *frame) {
  for (long i = 0; i < frame->count; i++) {
    if (frame->kinds[i] != 'V') abort();
    JytValue *value = (JytValue *)frame->slots[i];
    jyt_value_release(*value);
    *value = jyt_nil();
  }
  jyt_frame_cleanup_pop(frame);
}



static inline void jyt_alloc_note_strdup(size_t size);

/* An owned map key is an SDS String (docs/agents/sds-strings.md): its length is the header's. */
JYT_RT_INTERNAL_HELPER char *jyt_json_key_copy_range(const char *bytes, size_t length) {
  return jyt_sds_new(bytes, length);
}

static inline int jyt_json_key_equal_range(const char *left, size_t left_length,
                                           const char *right, size_t right_length) {
  if (left_length != right_length) return 0;
  if (left == right || left_length == 0u) return 1;
  if (left_length <= 16u) {
    if (left_length >= 8u) {
      uint64_t a0, b0, a1, b1;
      memcpy(&a0, left, 8u);
      memcpy(&b0, right, 8u);
      memcpy(&a1, left + left_length - 8u, 8u);
      memcpy(&b1, right + left_length - 8u, 8u);
      return ((a0 ^ b0) | (a1 ^ b1)) == 0u;
    }
    if (left_length >= 4u) {
      uint32_t a0, b0, a1, b1;
      memcpy(&a0, left, 4u);
      memcpy(&b0, right, 4u);
      memcpy(&a1, left + left_length - 4u, 4u);
      memcpy(&b1, right + left_length - 4u, 4u);
      return ((a0 ^ b0) | (a1 ^ b1)) == 0u;
    }
    if (left_length >= 2u) {
      uint16_t a0, b0;
      memcpy(&a0, left, 2u);
      memcpy(&b0, right, 2u);
      return a0 == b0 && left[left_length - 1u] == right[left_length - 1u];
    }
    return left[0] == right[0];
  }
  return memcmp(left, right, left_length) == 0;
}

JYT_RT_INTERNAL JytValue *jyt_flat_tls_scratch_next(void);

static inline JytValue *jyt_json_value_at_into(JytJsonObject *object, uint32_t i, JytValue *tmp) {
  if (jyt_json_object_is_shaped(object)) return &jyt_json_shaped_values(object)[i];
  if (jyt_json_object_is_flat(object)) return jyt_json_flat_slot_value_into(object, i, tmp);
  return &object->entries[i].value;
}

static inline JytValue *jyt_json_value_at(JytJsonObject *object, uint32_t i) {
  if (jyt_json_object_is_shaped(object)) return &jyt_json_shaped_values(object)[i];
  if (jyt_json_object_is_flat(object)) return jyt_json_flat_slot_value_into(object, i, jyt_flat_tls_scratch_next());
  return &object->entries[i].value;
}
/* First index at or after `i` (and below `end`) whose key is non-NULL; `end` when there is none. */
static inline uint32_t jyt_json_live_index_from(const JytJsonObject *object, uint32_t i, uint32_t end) {
  while (i < end && jyt_json_key_at(object, i) == NULL) ++i;
  return i;
}
JYT_RT_INTERNAL JytJsonPair *jyt_json_find_pair_range(JytJsonObject *object, const char *key, size_t length);
/* NULL when the key is absent; the pointer is invalidated by any set_take on the same object. */
/* A shaped record's keys are NUL-terminated and NUL-free. Compare a counted key against one in a single pass:
 * the same pointer is the same key; otherwise every counted byte must match and the stored key must end there.
 * (Measuring each stored key with strlen on every probe cost W11 26%.) */
static inline int jyt_json_shaped_key_equal(const char *stored, const char *key, size_t length) {
  if (stored == key) return stored[length] == '\0';
  for (size_t j = 0; j < length; j++) {
    if (stored[j] != key[j] || stored[j] == '\0') return 0;
  }
  return stored[length] == '\0';
}

static inline int jyt_json_flat_find_slot_range(const JytJsonObject *object, const char *key, size_t length) {
  const JytFlatRecordDesc *desc = jyt_json_flat_desc(object);
  const char *const *keys = desc->keys;
  for (uint32_t i = 0; i < object->count; i++) {
    if (jyt_json_shaped_key_equal(keys[i], key, length)) return (int)i;
  }
  return -1;
}

static inline int jyt_json_flat_find_slot(const JytJsonObject *object, const char *key) {
  const JytFlatRecordDesc *desc = jyt_json_flat_desc(object);
  const char *const *keys = desc->keys;
  for (uint32_t i = 0; i < object->count; i++) {
    if (keys[i] == key || strcmp(keys[i], key) == 0) return (int)i;
  }
  return -1;
}

static inline JytValue *jyt_json_find_value_range_into(JytJsonObject *object, const char *key, size_t length, JytValue *tmp) {
  if (object && key) {
    if (jyt_json_object_is_shaped(object)) {
      const char *const *keys = jyt_json_shaped_keys(object);
      for (uint32_t i = 0; i < object->count; i++) {
        if (jyt_json_shaped_key_equal(keys[i], key, length)) return &jyt_json_shaped_values(object)[i];
      }
      return NULL;
    }
    if (jyt_json_object_is_flat(object)) {
      int slot = jyt_json_flat_find_slot_range(object, key, length);
      if (slot < 0) return NULL;
      return jyt_json_flat_slot_value_into(object, (uint32_t)slot, tmp);
    }
  }
  JytJsonPair *pair = jyt_json_find_pair_range(object, key, length);
  return pair ? &pair->value : NULL;
}

static inline JytValue *jyt_json_find_value_range(JytJsonObject *object, const char *key, size_t length) {
  if (object && key && jyt_json_object_is_flat(object)) {
    int slot = jyt_json_flat_find_slot_range(object, key, length);
    if (slot < 0) return NULL;
    return jyt_json_flat_slot_value_into(object, (uint32_t)slot, jyt_flat_tls_scratch_next());
  }
  return jyt_json_find_value_range_into(object, key, length, NULL);
}

static inline JytValue *jyt_json_find_value_into(JytJsonObject *object, const char *key, JytValue *tmp) {
  if (object && key) {
    if (jyt_json_object_is_shaped(object)) {
      const char *const *keys = jyt_json_shaped_keys(object);
      for (uint32_t i = 0; i < object->count; i++) {
        if (keys[i] == key || strcmp(keys[i], key) == 0) return &jyt_json_shaped_values(object)[i];
      }
      return NULL;
    }
    if (jyt_json_object_is_flat(object)) {
      int slot = jyt_json_flat_find_slot(object, key);
      if (slot < 0) return NULL;
      return jyt_json_flat_slot_value_into(object, (uint32_t)slot, tmp);
    }
    if (!object->index && object->keys_borrowed) {
      for (uint32_t i = 0; i < object->count; i++) {
        const char *stored = object->entries[i].key;
        if (stored && (stored == key || strcmp(stored, key) == 0)) return &object->entries[i].value;
      }
      return NULL;
    }
  }
  return jyt_json_find_value_range_into(object, key, key ? strlen(key) : 0, tmp);
}

static inline JytValue *jyt_json_find_value(JytJsonObject *object, const char *key) {
  if (object && key && jyt_json_object_is_flat(object)) {
    int slot = jyt_json_flat_find_slot(object, key);
    if (slot < 0) return NULL;
    return jyt_json_flat_slot_value_into(object, (uint32_t)slot, jyt_flat_tls_scratch_next());
  }
  return jyt_json_find_value_into(object, key, NULL);
}

/* Visits every entry whose key is non-NULL, in insertion order, binding `const char *key_var` and
 * `JytValue *value_var`. The entry count is read once at loop start, as JYT_JSON_FOREACH does.
 * `obj` is evaluated several times so it must be side-effect free. `break` and `continue` in the
 * body behave as in a plain loop: the two inner one-pass loops exist only to declare the two
 * differently typed variables, and `key_var##__stop` carries a body `break` out to the outer loop
 * (it is 1 while the body runs and the inner loop's step clears it, which a `break` skips; the
 * outer step then reads nothing, so a body may release `obj` and break). */
#define JYT_JSON_FOREACH_KV(key_var, value_var, obj)                                         \
  for (uint32_t key_var##__end = (uint32_t)jyt_json_object_count(obj),                        \
                key_var##__i = jyt_json_live_index_from((obj), 0, key_var##__end),            \
                key_var##__stop = 0;                                                           \
       !key_var##__stop && key_var##__i < key_var##__end;                                      \
       key_var##__i = key_var##__stop ? key_var##__i                                           \
                                      : jyt_json_live_index_from((obj), key_var##__i + 1, key_var##__end)) \
    for (const char *key_var = jyt_json_key_at((obj), key_var##__i); key_var != NULL;          \
         key_var = NULL)                                                                       \
      for (JytValue key_var##__tmp,                                                            \
           *value_var = (key_var##__stop = 1, jyt_json_value_at_into((obj), key_var##__i, &key_var##__tmp)); \
           key_var##__stop && ((void)value_var, 1); key_var##__stop = 0)

typedef enum {
  JYT_ARRAY_REPR_EMPTY  = 0,
  JYT_ARRAY_REPR_I64    = 1,
  JYT_ARRAY_REPR_F64    = 2,
  JYT_ARRAY_REPR_BOXED  = 3,
  JYT_ARRAY_REPR_BOOL   = 4,
  JYT_ARRAY_REPR_RECORD = 5
} JytArrayRepr;

#define JYT_RECORD_ARRAY_MAX_FIELDS 15u

typedef struct JytRecordArrayBuf {
  const JytFlatRecordDesc *desc; /* non-NULL for flat-packed AoS; NULL for shaped JytValue AoS */
  const char *const *keys;       /* static key table (borrowed, immortal for program lifetime) */
  uint32_t shape_id;             /* canonical interned shape_id (non-zero) */
  uint32_t layout_id;            /* desc->layout_id when flat; 0 when shaped */
  uint32_t field_count;          /* 1..JYT_RECORD_ARRAY_MAX_FIELDS */
  uint32_t elem_bytes;           /* byte stride per element (multiple of 8) */
  uint32_t has_managed;          /* 1 if any slot may hold refcounted JytValue; 0 if pure primitive */
  uint32_t reserved;
  uint64_t pad_align;
} JytRecordArrayBuf;

_Static_assert(sizeof(JytRecordArrayBuf) == 48,
               "JytRecordArrayBuf header must be 48 bytes (16-byte aligned payload)");
_Static_assert(offsetof(JytRecordArrayBuf, layout_id) == 20 &&
               offsetof(JytRecordArrayBuf, elem_bytes) == 28,
               "JytMirLlvm record-array fast paths rely on JytRecordArrayBuf {layout_id@20, elem_bytes@28, data@48}");

struct JytJsonArray {
  size_t refs; /* I5 stage (a) -- see the note on JytJsonObject::refs */
  size_t count;
  size_t capacity;
  union {
    void *raw_data;
    JytValue *items;
    int64_t *i64_items;
    double *f64_items;
    uint8_t *bool_items;
    JytRecordArrayBuf *rec_buf;
  } storage;
};

/* If these asserts break you crossed a malloc size class (48 B object, 32 B array) -- measure the allocation impact, do not just update the number. */
/* Perf-B: grew to 56 B (64-byte malloc class) for the lazy `index` pointer that
 * turns O(n)-per-op association-list maps into O(1)-amortized hashed maps. The
 * maintainer explicitly accepts the larger per-object footprint for correct
 * complexity; the pointer is NULL (no extra allocation) for small/exact maps.
 * `keys_borrowed` then took the padding to 64 B, which is the SAME malloc class,
 * so the rule above is unbroken: the class did not move, only the slack in it.
 * Option A (2026-10-04) then made the counts 32-bit and dropped the per-record shape-name pointer: 40 B,
 * the 48-byte malloc class. */
_Static_assert(sizeof(JytJsonObject) == 40,
               "JytJsonObject is 40 bytes (option A: 32-bit counts, no per-record shape name)");
_Static_assert(sizeof(JytJsonArray) == 32,
               "JytJsonArray must stay in the 32-byte malloc class (I5 refs field budget)");
_Static_assert(offsetof(JytValue, kind) == 0 && sizeof(((JytValue *)0)->kind) == 4,
               "JytMirLlvm fast paths rely on JytValue.kind i32 at offset 0");
_Static_assert(offsetof(JytValue, box_refs) == 4 && sizeof(((JytValue *)0)->box_refs) == 4,
               "JytMirLlvm fast paths rely on JytValue.box_refs i32 at offset 4");
#ifdef JYT_VALUE_LAYOUT_COMPACT16
_Static_assert(offsetof(JytValue, as) == 8 && sizeof(JytValue) == 16,
               "JytMirLlvm compact16 relies on JytValue.as at offset 8 and 16-byte JytValue");
JYT_RT_INTERNAL JytCompactBytes *jyt_compact_bytes_new(unsigned char *data, size_t length, JytBytesBacking *backing);
JYT_RT_INTERNAL void jyt_compact_bytes_retain(JytCompactBytes *cb);
JYT_RT_INTERNAL void jyt_compact_bytes_release(JytCompactBytes *cb);
#else
_Static_assert(offsetof(JytValue, as) == 8 && sizeof(JytValue) == 32,
               "JytMirLlvm fast paths rely on JytValue.as at offset 8 and 32-byte JytValue");
_Static_assert(offsetof(JytValue, as.bytes_value.data) == 8 && offsetof(JytValue, as.bytes_value.length) == 16,
               "JytMirLlvm Bytes.at fast path relies on JytValue.as.bytes_value {data @ 8, length @ 16}");
#endif
_Static_assert(JYT_ARRAY == 7 && JYT_BYTES == 9,
               "JytMirLlvm fast paths rely on JYT_ARRAY == 7 and JYT_BYTES == 9");
_Static_assert(offsetof(JytJsonArray, refs) == 0 &&
               offsetof(JytJsonArray, count) == 8 &&
               offsetof(JytJsonArray, capacity) == 16 &&
               offsetof(JytJsonArray, storage) == 24,
               "JytMirLlvm array fast paths rely on JytJsonArray {refs@0, count@8, capacity@16, storage@24}");

#if JYT_RT_IN_CORE
#ifdef JYT_RUNTIME_TEST_HOOKS
const uint8_t jyt_llvm_rt_hooks_flag = 1;
#else
const uint8_t jyt_llvm_rt_hooks_flag = 0;
#endif
#else
extern const uint8_t jyt_llvm_rt_hooks_flag;
#endif

static inline JytValue jyt_json_array_get_elem(const JytJsonArray *array, size_t index);
JYT_RT_INTERNAL JytValue jyt_json_array_materialize_record_elem(const JytJsonArray *array, size_t index);

struct JytBytesBacking {
  atomic_size_t refs;
  unsigned char *base;
  size_t length;
  int mapped;
};

/* Legacy SDS views share only a terminated suffix. Canonical JytStr slices use counted bytes and promote borrowed storage before escape. */
typedef enum {
  JYT_STRING_ORIGIN_INLINE = 0,  /* text lives in the tail of this allocation */
  JYT_STRING_ORIGIN_ADOPTED = 1  /* base is a separate malloc we now own */
} JytStringOrigin;

struct JytStringBacking {
  atomic_size_t refs;
  char *base;
  size_t length;
  /* Track C: `cap_origin` packs usable payload capacity (low bits) with the 1-bit origin
     (MSB). Folding origin here keeps the header at 4 fields / 32 B -- every string pays
     the SAME as before, no per-string cost for the amortized-append capacity. `base` holds
     capacity+1 bytes (room for NUL); length <= capacity. Access via the helpers below,
     never the raw field. */
  size_t cap_origin;
};

#define JYT_STRING_ORIGIN_MASK ((size_t)1 << (sizeof(size_t) * 8 - 1))
/* The backing's header block was carved from a region (runtime REGIONS section). */
#define JYT_STRING_REGION_MASK ((size_t)1 << (sizeof(size_t) * 8 - 2))
/* Bit 61: cached 30-bit wyhash lives in bits 31..60 when capacity fits in bits 0..30 (< 2 GiB). */
#define JYT_STRING_HASH_CACHED_MASK ((size_t)1 << (sizeof(size_t) * 8 - 3))
#define JYT_STRING_HASH_SHIFT 31u
#define JYT_STRING_HASH_BITS ((size_t)0x3fffffffULL)
#define JYT_STRING_CAP_MASK ((size_t)0x7fffffffULL)
static inline size_t jyt_string_backing_capacity(const JytStringBacking *b) {
  size_t co = __atomic_load_n(&b->cap_origin, __ATOMIC_RELAXED);
  if (co & JYT_STRING_HASH_CACHED_MASK) return co & JYT_STRING_CAP_MASK;
  return co & ~(JYT_STRING_ORIGIN_MASK | JYT_STRING_REGION_MASK);
}
static inline int jyt_string_backing_in_region(const JytStringBacking *b) { return (__atomic_load_n(&b->cap_origin, __ATOMIC_RELAXED) & JYT_STRING_REGION_MASK) != 0; }
static inline int jyt_string_backing_origin(const JytStringBacking *b) { return (__atomic_load_n(&b->cap_origin, __ATOMIC_RELAXED) & JYT_STRING_ORIGIN_MASK) ? JYT_STRING_ORIGIN_ADOPTED : JYT_STRING_ORIGIN_INLINE; }
static inline void jyt_string_backing_set(JytStringBacking *b, size_t capacity, int origin) {
  /* The region bit is a fact about the header block, so it survives every capacity or origin change.
   * Any capacity/origin change clears any cached hash. */
  size_t cur = __atomic_load_n(&b->cap_origin, __ATOMIC_RELAXED);
  size_t next = (capacity & ~(JYT_STRING_ORIGIN_MASK | JYT_STRING_REGION_MASK | JYT_STRING_HASH_CACHED_MASK)) |
                (origin == JYT_STRING_ORIGIN_ADOPTED ? JYT_STRING_ORIGIN_MASK : (size_t)0) |
                (cur & JYT_STRING_REGION_MASK);
  __atomic_store_n(&b->cap_origin, next, __ATOMIC_RELAXED);
}
static inline void jyt_string_backing_clear_hash(JytStringBacking *b) {
  size_t co = __atomic_load_n(&b->cap_origin, __ATOMIC_RELAXED);
  if (co & JYT_STRING_HASH_CACHED_MASK) {
    size_t clean = (co & (JYT_STRING_ORIGIN_MASK | JYT_STRING_REGION_MASK | JYT_STRING_CAP_MASK));
    __atomic_store_n(&b->cap_origin, clean, __ATOMIC_RELAXED);
  }
}
static inline int jyt_string_backing_cached_hash(const JytStringBacking *b, uint32_t *out_h30) {
  size_t co = __atomic_load_n(&b->cap_origin, __ATOMIC_RELAXED);
  if (__builtin_expect((co & JYT_STRING_HASH_CACHED_MASK) != 0u, 1)) {
    *out_h30 = (uint32_t)((co >> JYT_STRING_HASH_SHIFT) & JYT_STRING_HASH_BITS);
    return 1;
  }
  return 0;
}
static inline void jyt_string_backing_store_hash(JytStringBacking *b, uint32_t h30) {
  /* Never write to immortal/static .rodata headers (refs >= JYT_STR_IMMORTAL_REFS). */
  if (atomic_load_explicit(&b->refs, memory_order_relaxed) >= JYT_STR_IMMORTAL_REFS) return;
  size_t co = __atomic_load_n(&b->cap_origin, __ATOMIC_RELAXED);
  size_t cap = (co & JYT_STRING_HASH_CACHED_MASK) ? (co & JYT_STRING_CAP_MASK)
                                                  : (co & ~(JYT_STRING_ORIGIN_MASK | JYT_STRING_REGION_MASK));
  if (__builtin_expect(cap <= JYT_STRING_CAP_MASK, 1)) {
    size_t next = (co & (JYT_STRING_ORIGIN_MASK | JYT_STRING_REGION_MASK)) |
                  JYT_STRING_HASH_CACHED_MASK |
                  (((size_t)(h30 & 0x3fffffffu)) << JYT_STRING_HASH_SHIFT) | cap;
    __atomic_store_n(&b->cap_origin, next, __ATOMIC_RELAXED);
  }
}

/* SHARED SHORT STRINGS. The empty String and every one-byte String share permanent backings from this table
 * instead of each taking a fresh allocation: a character-at-a-time scan makes one such String per byte. A
 * shared backing is never written and never freed -- retain and release skip it, and its count is far from
 * 1, so no sole-owner fast path (in-place append, growth) can ever take it. Byte 0 is absent: a String
 * never contains NUL. */
#define JYT_SHORT_TEXT1(n) {(char)(n), 0}
#define JYT_SHORT_TEXT4(n) JYT_SHORT_TEXT1(n), JYT_SHORT_TEXT1((n) + 1), JYT_SHORT_TEXT1((n) + 2), JYT_SHORT_TEXT1((n) + 3)
#define JYT_SHORT_TEXT16(n) JYT_SHORT_TEXT4(n), JYT_SHORT_TEXT4((n) + 4), JYT_SHORT_TEXT4((n) + 8), JYT_SHORT_TEXT4((n) + 12)
#define JYT_SHORT_TEXT64(n) JYT_SHORT_TEXT16(n), JYT_SHORT_TEXT16((n) + 16), JYT_SHORT_TEXT16((n) + 32), JYT_SHORT_TEXT16((n) + 48)
#define JYT_SHORT_COUNT ((size_t)1 << (sizeof(size_t) * 8 - 2))
/* Entry 0 is the empty String (its text is the NUL of byte 0); entry n is the one-byte String n. */
#define JYT_SHORT_BACKING1(n) {JYT_SHORT_COUNT, jyt_short_string_text[n], (n) == 0 ? 0 : 1, (n) == 0 ? 0 : 1}
#define JYT_SHORT_BACKING4(n) JYT_SHORT_BACKING1(n), JYT_SHORT_BACKING1((n) + 1), JYT_SHORT_BACKING1((n) + 2), JYT_SHORT_BACKING1((n) + 3)
#define JYT_SHORT_BACKING16(n) JYT_SHORT_BACKING4(n), JYT_SHORT_BACKING4((n) + 4), JYT_SHORT_BACKING4((n) + 8), JYT_SHORT_BACKING4((n) + 12)
#define JYT_SHORT_BACKING64(n) JYT_SHORT_BACKING16(n), JYT_SHORT_BACKING16((n) + 16), JYT_SHORT_BACKING16((n) + 32), JYT_SHORT_BACKING16((n) + 48)
#if JYT_RT_IN_CORE
JYT_RT_GLOBAL char jyt_short_string_text[256][2] = {JYT_SHORT_TEXT64(0), JYT_SHORT_TEXT64(64), JYT_SHORT_TEXT64(128), JYT_SHORT_TEXT64(192)};
JYT_RT_GLOBAL JytStringBacking jyt_short_string_backings[256] = {JYT_SHORT_BACKING64(0), JYT_SHORT_BACKING64(64), JYT_SHORT_BACKING64(128), JYT_SHORT_BACKING64(192)};
JYT_RT_GLOBAL char jyt_permanent_text_result[] = "result";
JYT_RT_GLOBAL char jyt_permanent_text_ok[] = "ok";
JYT_RT_GLOBAL JytStringBacking jyt_permanent_string_backings[2] = {
  {JYT_SHORT_COUNT, jyt_permanent_text_result, sizeof(jyt_permanent_text_result) - 1, sizeof(jyt_permanent_text_result) - 1},
  {JYT_SHORT_COUNT, jyt_permanent_text_ok, sizeof(jyt_permanent_text_ok) - 1, sizeof(jyt_permanent_text_ok) - 1},
};
#else
JYT_RT_GLOBAL_DECL char jyt_short_string_text[256][2];
JYT_RT_GLOBAL_DECL JytStringBacking jyt_short_string_backings[256];
JYT_RT_GLOBAL_DECL JytStringBacking jyt_permanent_string_backings[2];
#endif
JYT_RT_INTERNAL char *jyt_sds_take_string(JytValue value);
JYT_RT_INTERNAL JytValue jyt_sds_value(const char *data);
#define JYT_PERMANENT_RESULT (&jyt_permanent_string_backings[0])
#define JYT_PERMANENT_OK (&jyt_permanent_string_backings[1])

static inline int jyt_string_backing_is_permanent(const JytStringBacking *b) {
  return (b >= jyt_short_string_backings && b < jyt_short_string_backings + 256) ||
         (b >= jyt_permanent_string_backings && b < jyt_permanent_string_backings + 2) ||
         atomic_load_explicit(&b->refs, memory_order_relaxed) >= JYT_STR_IMMORTAL_REFS;
}

static inline void jyt_string_backing_mark_shared(JytStringBacking *b) {
  if (!b || jyt_string_backing_is_permanent(b)) return;
  size_t refs = atomic_load_explicit(&b->refs, memory_order_acquire);
  if ((refs & JYT_STR_SHARED_ATOMIC_BIT) != 0u) return;
  atomic_fetch_or_explicit(&b->refs, JYT_STR_SHARED_ATOMIC_BIT, memory_order_acq_rel);
}

/* The raw-string ABI shares the same texts: a raw String the compiled code releases with
 * jyt_llvm_release_string_ptr may be one of these, which that release recognises and skips. Only that
 * release may see one, so only the shims whose results it releases hand them out. */
static inline int jyt_raw_string_is_shared_short(const char *text) {
  return text >= &jyt_short_string_text[0][0] && text < &jyt_short_string_text[0][0] + sizeof(jyt_short_string_text);
}

static inline size_t jyt_json_pair_key_length(const JytJsonObject *object, const JytJsonPair *pair) {
  const char *key = pair->key;
  if (__builtin_expect(!key, 0)) return 0;
  if (__builtin_expect(!object->keys_borrowed, 1)) {
    if (__builtin_expect(((uintptr_t)key & 15u) == 0u && !jyt_raw_string_is_shared_short(key), 1)) {
      const JytStringBacking *hdr = (const JytStringBacking *)(const void *)key - 1;
      if (__builtin_expect(hdr->base == key, 1)) return hdr->length;
    }
    return jyt_sds_length(key);
  }
  return strlen(key);
}

static inline size_t jyt_json_key_length_at(const JytJsonObject *object, uint32_t i) {
  if (jyt_json_object_is_shaped(object)) return strlen(jyt_json_shaped_keys(object)[i]);
  if (jyt_json_object_is_flat(object)) return strlen(jyt_json_flat_desc(object)->keys[i]);
  return jyt_json_pair_key_length(object, &object->entries[i]);
}

static inline char *jyt_raw_short_string(const char *text, size_t length) {
  if (length == 0) return jyt_short_string_text[0];
  if (length == 1 && text && text[0] != 0) return jyt_short_string_text[(unsigned char)text[0]];
  return NULL;
}

struct JytCallable {
  atomic_size_t refs;
  JytCallableEntry entry;
  JytRecordActorStepFn actor_step;
  int64_t actor_state_count;
  char *name;
  long arity;
  long min_positional;
  long max_positional;
  JytValue environment;
  char *source;
  char *source_path;
  long source_line;
  /* A compiled worker named as a value: reflection reports kind `worker`. */
  int worker;
  /* How a call binds its arguments: JYT_CALLABLE_BINDS_BY_POSITION, or JYT_CALLABLE_BINDS_BY_DECLARATION when the
   * entry is the definition's spread-pair instance and each call packs its arguments into one List and one Map. */
  int binding;
  /* JYT_RC_ASSERT only: the thread that first read this callable's captured environment (0 = none yet). */
  _Atomic(uintptr_t) captures_thread;

};

typedef enum {
  JYT_IO_FILE = 1,
  JYT_IO_PIPE_READ = 2,
  JYT_IO_PIPE_WRITE = 3,
  JYT_IO_PROCESS = 4,
  JYT_IO_SOCKET = 5,
  JYT_IO_LISTENER = 6,
  JYT_IO_UDP = 7,
  JYT_IO_CANCEL = 8,
  JYT_IO_MAPPING = 9,
  JYT_IO_TLS = 10
} JytIoKind;

/* The session state carries OpenSSL handles only where a TLS handle can exist. On a target with no
 * TLS capability the two OpenSSL session members are not merely unused -- they are not declared, so the
 * teardown path cannot reference SSL_shutdown/SSL_free/SSL_CTX_free and those three symbols leave
 * the object with the capability that needed them.
 *
 * The session operations -- release, read, write, buffered-byte check -- are installed by the constructor that
 * creates the OpenSSL handles. Generic handle code (value release, stream read and write, the reactor's
 * readiness check) reaches OpenSSL only through them, so a program that never opens TLS references no OpenSSL
 * symbol: the linker dead-strips the TLS code and drops the OpenSSL libraries from the app. */
struct JytTlsState;
typedef struct JytTlsSessionOps {
  void (*release)(struct JytTlsState *state);
  ssize_t (*read)(struct JytTlsState *state, unsigned char *buffer, size_t length);
  ssize_t (*write)(struct JytTlsState *state, const unsigned char *buffer, size_t length);
  int (*pending)(struct JytTlsState *state);
} JytTlsSessionOps;

typedef struct JytTlsState {
  const JytTlsSessionOps *ops;
  char *peer_name;
#if JYT_RT_IN_TLS_CRYPTO && !defined(JYT_RUNTIME_NO_TLS_HANDLE) && !defined(JYT_RUNTIME_NO_OPENSSL)
  SSL_CTX *ctx;
  SSL *ssl;
#else
  void *ctx;
  void *ssl;
#endif
  void *platform_ctx;
} JytTlsState;

JYT_RT_INTERNAL_HELPER void jyt_tls_state_release(JytTlsState *state) {
  if (!state) return;
  if (state->ops) state->ops->release(state);
  free(state->peer_name);
  free(state);
}

#if JYT_RT_IN_TLS_CRYPTO && !defined(JYT_RUNTIME_NO_TLS_HANDLE) && !defined(JYT_RUNTIME_NO_OPENSSL)
JYT_RT_INTERNAL_HELPER void jyt_tls_openssl_release(JytTlsState *state) {
  if (state->ssl) {
    SSL_shutdown(state->ssl);
    SSL_free(state->ssl);
  }
  if (state->ctx) SSL_CTX_free(state->ctx);
}

JYT_RT_INTERNAL_HELPER ssize_t jyt_tls_openssl_read(JytTlsState *state, unsigned char *buffer, size_t length) {
  int got = SSL_read(state->ssl, buffer, (int)(length > INT_MAX ? INT_MAX : length));
  if (got > 0) return got;
  int error = SSL_get_error(state->ssl, got);
  if (error == SSL_ERROR_ZERO_RETURN) return 0;
  if (error == SSL_ERROR_WANT_READ || error == SSL_ERROR_WANT_WRITE) errno = EAGAIN;
  else errno = EIO;
  return -1;
}

JYT_RT_INTERNAL_HELPER ssize_t jyt_tls_openssl_write(JytTlsState *state, const unsigned char *buffer, size_t length) {
  int wrote = SSL_write(state->ssl, buffer, (int)(length > INT_MAX ? INT_MAX : length));
  if (wrote > 0) return wrote;
  int error = SSL_get_error(state->ssl, wrote);
  if (error == SSL_ERROR_WANT_READ || error == SSL_ERROR_WANT_WRITE) errno = EAGAIN;
  else errno = EIO;
  return -1;
}

static int jyt_tls_openssl_pending(JytTlsState *state) {
  return state->ssl ? SSL_pending(state->ssl) : 0;
}

static const JytTlsSessionOps jyt_tls_openssl_session_ops = {
  jyt_tls_openssl_release, jyt_tls_openssl_read, jyt_tls_openssl_write, jyt_tls_openssl_pending
};
#endif

struct JytIoHandle {
  atomic_size_t refs;
  JytIoKind io_kind;
  pthread_mutex_t mutex;
  FILE *file;
  int fd;
  int closed;
  int eof;
  /* A FILE handle on a regular file; pipes, terminals and sockets read with one short read(2) instead. */
  int file_regular;
  /* File handles only: bytes read ahead of the reader (rbuf[rbuf_start..rbuf_end) are unread). */
  unsigned char *rbuf;
  size_t rbuf_start;
  size_t rbuf_end;
  long timeout_ms;
  char *path;
  pid_t pid;
  int exited;
  int exit_status;
  JytBytesBacking *mapping_backing;
  size_t mapping_length;
  JytTlsState *tls_state;
  /* Actor-owned-IO (v1, move-only): transfer_armed is set by Io.into_actor to authorize ONE actor-boundary
     crossing (the crossing MOVEs the OS resource into a fresh struct and poisons this one). poisoned marks a
     source whose fd/SSL* were moved out: any subsequent Io.* on it is a clean runtime error, never UB. */
  int transfer_armed;
  int poisoned;
  atomic_int shared_cross_thread;
};

/* Exact IEEE-754 decimal-to-f64 fast path (Clinger + Eisel-Lemire 128-bit for q in [-30, 30]).
 * Guaranteed 100% bit-identical to strtod; returns 0 on rare tie/extreme cases so caller falls back to strtod. */
static inline int jyt_fast_decimal_to_f64(uint64_t mantissa, int exp10, int neg, double *out) {
  static const double pow10_exact[23] = {
    1e0, 1e1, 1e2, 1e3, 1e4, 1e5, 1e6, 1e7, 1e8, 1e9, 1e10, 1e11,
    1e12, 1e13, 1e14, 1e15, 1e16, 1e17, 1e18, 1e19, 1e20, 1e21, 1e22
  };
  if (mantissa == 0u) {
    *out = neg ? -0.0 : 0.0;
    return 1;
  }
  if (mantissa <= 9007199254740991ULL && exp10 >= -22 && exp10 <= 22) {
    double v = (double)mantissa;
    if (exp10 > 0) v *= pow10_exact[exp10];
    else if (exp10 < 0) v /= pow10_exact[-exp10];
    if (neg) v = -v;
    *out = v;
    return 1;
  }
#if defined(__SIZEOF_INT128__)
  if (exp10 >= -30 && exp10 <= 30) {
    static const struct { uint64_t hi; uint64_t lo; int16_t exp2; } pow5_tbl[61] = {
      {0xa2425ff75e14fc31ULL, 0xa1258379a94d028dULL, -70}, /* 5^-30 */
      {0xcad2f7f5359a3b3eULL, 0x096ee45813a04330ULL, -68}, /* 5^-29 */
      {0xfd87b5f28300ca0dULL, 0x8bca9d6e188853fcULL, -66}, /* 5^-28 */
      {0x9e74d1b791e07e48ULL, 0x775ea264cf55347dULL, -63}, /* 5^-27 */
      {0xc612062576589ddaULL, 0x95364afe032a819dULL, -61}, /* 5^-26 */
      {0xf79687aed3eec551ULL, 0x3a83ddbd83f52204ULL, -59}, /* 5^-25 */
      {0x9abe14cd44753b52ULL, 0xc4926a9672793542ULL, -56}, /* 5^-24 */
      {0xc16d9a0095928a27ULL, 0x75b7053c0f178293ULL, -54}, /* 5^-23 */
      {0xf1c90080baf72cb1ULL, 0x5324c68b12dd6338ULL, -52}, /* 5^-22 */
      {0x971da05074da7beeULL, 0xd3f6fc16ebca5e03ULL, -49}, /* 5^-21 */
      {0xbce5086492111aeaULL, 0x88f4bb1ca6bcf584ULL, -47}, /* 5^-20 */
      {0xec1e4a7db69561a5ULL, 0x2b31e9e3d06c32e5ULL, -45}, /* 5^-19 */
      {0x9392ee8e921d5d07ULL, 0x3aff322e62439fcfULL, -42}, /* 5^-18 */
      {0xb877aa3236a4b449ULL, 0x09befeb9fad487c2ULL, -40}, /* 5^-17 */
      {0xe69594bec44de15bULL, 0x4c2ebe687989a9b3ULL, -38}, /* 5^-16 */
      {0x901d7cf73ab0acd9ULL, 0x0f9d37014bf60a10ULL, -35}, /* 5^-15 */
      {0xb424dc35095cd80fULL, 0x538484c19ef38c94ULL, -33}, /* 5^-14 */
      {0xe12e13424bb40e13ULL, 0x2865a5f206b06fb9ULL, -31}, /* 5^-13 */
      {0x8cbccc096f5088cbULL, 0xf93f87b7442e45d3ULL, -28}, /* 5^-12 */
      {0xafebff0bcb24aafeULL, 0xf78f69a51539d748ULL, -26}, /* 5^-11 */
      {0xdbe6fecebdedd5beULL, 0xb573440e5a884d1bULL, -24}, /* 5^-10 */
      {0x89705f4136b4a597ULL, 0x31680a88f8953030ULL, -21}, /* 5^-9 */
      {0xabcc77118461cefcULL, 0xfdc20d2b36ba7c3dULL, -19}, /* 5^-8 */
      {0xd6bf94d5e57a42bcULL, 0x3d32907604691b4cULL, -17}, /* 5^-7 */
      {0x8637bd05af6c69b5ULL, 0xa63f9a49c2c1b10fULL, -14}, /* 5^-6 */
      {0xa7c5ac471b478423ULL, 0x0fcf80dc33721d53ULL, -12}, /* 5^-5 */
      {0xd1b71758e219652bULL, 0xd3c36113404ea4a8ULL, -10}, /* 5^-4 */
      {0x83126e978d4fdf3bULL, 0x645a1cac083126e9ULL, -7},  /* 5^-3 */
      {0xa3d70a3d70a3d70aULL, 0x3d70a3d70a3d70a3ULL, -5},  /* 5^-2 */
      {0xccccccccccccccccULL, 0xccccccccccccccccULL, -3},  /* 5^-1 */
      {0x8000000000000000ULL, 0x0000000000000000ULL, 0},   /* 5^0 */
      {0xa000000000000000ULL, 0x0000000000000000ULL, 2},   /* 5^1 */
      {0xc800000000000000ULL, 0x0000000000000000ULL, 4},   /* 5^2 */
      {0xfa00000000000000ULL, 0x0000000000000000ULL, 6},   /* 5^3 */
      {0x9c40000000000000ULL, 0x0000000000000000ULL, 9},   /* 5^4 */
      {0xc350000000000000ULL, 0x0000000000000000ULL, 11},  /* 5^5 */
      {0xf424000000000000ULL, 0x0000000000000000ULL, 13},  /* 5^6 */
      {0x9896800000000000ULL, 0x0000000000000000ULL, 16},  /* 5^7 */
      {0xbebc200000000000ULL, 0x0000000000000000ULL, 18},  /* 5^8 */
      {0xee6b280000000000ULL, 0x0000000000000000ULL, 20},  /* 5^9 */
      {0x9502f90000000000ULL, 0x0000000000000000ULL, 23},  /* 5^10 */
      {0xba43b74000000000ULL, 0x0000000000000000ULL, 25},  /* 5^11 */
      {0xe8d4a51000000000ULL, 0x0000000000000000ULL, 27},  /* 5^12 */
      {0x9184e72a00000000ULL, 0x0000000000000000ULL, 30},  /* 5^13 */
      {0xb5e620f480000000ULL, 0x0000000000000000ULL, 32},  /* 5^14 */
      {0xe35fa931a0000000ULL, 0x0000000000000000ULL, 34},  /* 5^15 */
      {0x8e1bc9bf04000000ULL, 0x0000000000000000ULL, 37},  /* 5^16 */
      {0xb1a2bc2ec5000000ULL, 0x0000000000000000ULL, 39},  /* 5^17 */
      {0xde0b6b3a76400000ULL, 0x0000000000000000ULL, 41},  /* 5^18 */
      {0x8ac7230489e80000ULL, 0x0000000000000000ULL, 44},  /* 5^19 */
      {0xad78ebc5ac620000ULL, 0x0000000000000000ULL, 46},  /* 5^20 */
      {0xd8d726b7177a8000ULL, 0x0000000000000000ULL, 48},  /* 5^21 */
      {0x878678326eac9000ULL, 0x0000000000000000ULL, 51},  /* 5^22 */
      {0xa968163f0a57b400ULL, 0x0000000000000000ULL, 53},  /* 5^23 */
      {0xd3c21bcecceda100ULL, 0x0000000000000000ULL, 55},  /* 5^24 */
      {0x84595161401484a0ULL, 0x0000000000000000ULL, 58},  /* 5^25 */
      {0xa56fa5b99019a5c8ULL, 0x0000000000000000ULL, 60},  /* 5^26 */
      {0xcecb8f27f4200f3aULL, 0x0000000000000000ULL, 62},  /* 5^27 */
      {0x813f3978f8940984ULL, 0x4000000000000000ULL, 65},  /* 5^28 */
      {0xa18f07d736b90be5ULL, 0x5000000000000000ULL, 67},  /* 5^29 */
      {0xc9f2c9cd04674edeULL, 0xa400000000000000ULL, 69},  /* 5^30 */
    };
    int lz = __builtin_clzll(mantissa);
    uint64_t w_norm = mantissa << lz;
    uint64_t p_hi = pow5_tbl[exp10 + 30].hi;
    uint64_t p_lo = pow5_tbl[exp10 + 30].lo;
    int e2 = (int)pow5_tbl[exp10 + 30].exp2;
    __uint128_t p1 = (__uint128_t)w_norm * (__uint128_t)p_hi;
    __uint128_t p0 = (__uint128_t)w_norm * (__uint128_t)p_lo;
    uint64_t lo = (uint64_t)p1;
    uint64_t hi = (uint64_t)(p1 >> 64);
    uint64_t mid = (uint64_t)(p0 >> 64);
    uint64_t sum = lo + mid;
    if (sum < lo) hi++;
    if (__builtin_expect(sum >= UINT64_MAX - 1u, 0)) return 0;
    int top = (int)(hi >> 63);
    int biased_exp = e2 + exp10 - lz + top + 63 + 1023;
    if (__builtin_expect(biased_exp <= 0 || biased_exp >= 2047, 0)) return 0;
    unsigned rshift = (unsigned)(10 + top);
    uint64_t mask = (1ULL << rshift) - 1u;
    uint64_t half = 1ULL << (rshift - 1u);
    uint64_t rem = hi & mask;
    if (__builtin_expect(rem == half && sum <= 2u, 0)) return 0;
    uint64_t mant = hi >> rshift;
    if (rem >= half) {
      mant++;
      if (__builtin_expect(mant == (1ULL << 53), 0)) {
        mant >>= 1;
        biased_exp++;
        if (biased_exp >= 2047) return 0;
      }
    }
    uint64_t bits = ((uint64_t)(neg ? 1u : 0u) << 63) | ((uint64_t)biased_exp << 52) | (mant & 0xFFFFFFFFFFFFFULL);
    double res = 0.0;
    memcpy(&res, &bits, sizeof(res));
    *out = res;
    return 1;
  }
#endif
  return 0;
}

/* Actor-owned-IO: inline predicate so core and io members share zero cross-TU edge. */
static inline int jyt_io_kind_is_actor_governed(JytIoKind kind) {
  return kind == JYT_IO_SOCKET || kind == JYT_IO_LISTENER || kind == JYT_IO_TLS;
}

typedef struct JytIoAsyncRequest JytIoAsyncRequest;

typedef struct {
  JytIoAsyncRequest *request;
  int fd;
  size_t entry_index;
  int cancel;
  int active;
} JytIoReactorRegistration;

typedef struct {
  int fd;
  long source_index;
  short events;
  short revents;
  JytValue handle;
  JytIoReactorRegistration registration;
} JytIoAsyncEntry;

struct JytIoAsyncRequest {
  unsigned long id;
  JytIoAsyncEntry *entries;
  size_t entry_count;
  int cancel_fd;
  short cancel_revents;
  JytIoReactorRegistration cancel_registration;
  long timeout_ms;
  unsigned long long deadline_ns;
  JytValue watcher;
  JytValue tag;
  int registered;
  struct JytIoAsyncRequest *next;
};

#if JYT_RT_IN_TLS_CRYPTO
static pthread_once_t jyt_io_reactor_once = PTHREAD_ONCE_INIT;
static pthread_mutex_t jyt_io_reactor_mutex = PTHREAD_MUTEX_INITIALIZER;
static JytIoAsyncRequest *jyt_io_reactor_pending_head = NULL;
static JytIoAsyncRequest *jyt_io_reactor_pending_tail = NULL;
static int jyt_io_reactor_wake[2] = {-1, -1};
static int jyt_io_reactor_queue = -1;
static pthread_t jyt_io_reactor_thread;
static int jyt_io_reactor_thread_started = 0;
static int jyt_io_reactor_shutting_down = 0;
static size_t jyt_io_reactor_registration_count = 0;
static size_t jyt_io_reactor_peak_registrations = 0;
static unsigned long long jyt_io_reactor_register_calls = 0;
static unsigned long long jyt_io_reactor_unregister_calls = 0;
static unsigned long long jyt_io_reactor_wait_calls = 0;
static unsigned long long jyt_io_reactor_completions = 0;
static unsigned long jyt_io_reactor_next_id = 1;
#endif

typedef void (*JytWorkerTaskCompletionFn)(JytValue result, void *context);
typedef void (*JytWorkerTaskCancelFn)(void *context);

typedef struct JytWorkerTask {
  JytValue message;
  unsigned long long enqueued_ns;
  JytWorkerTaskCompletionFn completion;
  JytWorkerTaskCancelFn cancel;
  void *completion_context;
  struct JytWorkerTask *next;
} JytWorkerTask;

#define JYT_SCALE_DEMAND_RING_CAP 32

typedef struct JytScaleDemandSample {
  unsigned long long ts_ns;
  long demand;
} JytScaleDemandSample;

typedef struct JytStatelessWorkerPool {
  unsigned long id;
  char *name;
  pthread_mutex_t mutex;
  JytWorkerContextFn context_fn;
  void *context;
  JytWorkerContextFreeFn context_free;
  JytLlvmWorkerFn llvm_fn;
  long worker_count;
  long min_workers;
  long max_workers;
  long desired_workers;
  long capacity;
  JytValue *actors;
  unsigned char *live;
  unsigned char *idle;
  long idle_count;
  int adaptive;
  unsigned long long latency_target_ns;
  int latency_target_automatic;
  /* A Job attempt's deadline (attempt_timeout_ns); 0: none. */
  unsigned long long attempt_timeout_ns;
  unsigned long long scale_interval_ns;
  /* Measured, for Little's law: per-item work (real time, smoothed) and the last window's arrival and completion rates. */
  unsigned long long service_ns;
  unsigned long long window_start_ns;
  int window_start_set;
  unsigned long long window_enqueued;
  unsigned long long window_completed;
  double arrival_per_s;
  double throughput_per_s;
  /* Hill climbing: the size and throughput before the last scale-up, and a ceiling while adding workers stopped helping. */
  long climb_from_workers;
  double climb_from_throughput;
  long climb_ceiling;
  unsigned long long climb_hold_until_ns;
  unsigned long long scale_down_idle_ns;
  unsigned long long last_scale_ns;
  unsigned long long idle_since_ns;
  int idle_since_set;
  unsigned long long scale_up_events;
  unsigned long long scale_down_events;
  unsigned long long workers_started;
  unsigned long long workers_retired;
  long peak_workers;
  int last_scale_direction;
  long queued;
  long active;
  unsigned long long enqueued;
  unsigned long long started;
  unsigned long long completed;
  unsigned long long rejected;
  unsigned long long queue_wait_total_ns;
  unsigned long long queue_wait_max_ns;
  int closed; struct JytScaleDecisionLog *decision_log; /* the scaler's decision ring; NULL: not kept (one line: citations below keep their numbers) */
  JytWorkerTask *head;
  JytWorkerTask *tail;
  struct JytStatelessWorkerPool *next;
  unsigned char system_hidden;
  /* CoDel sustained-interval + hog/CPU progress gating + rolling-max stabilization (L-ACT-25). */
  unsigned long long codel_interval_ns;
  unsigned long long codel_breach_since_ns;
  int codel_breach_set;
  unsigned long long last_window_span_ns;
  unsigned long long last_window_completed;
  int throughput_improved;
  long host_cpus;
  unsigned long long created_ns;
  int created_ns_set;
  unsigned long long last_scale_up_ns;
  JytScaleDemandSample demand_ring[JYT_SCALE_DEMAND_RING_CAP];
  long demand_head;
  long demand_count;
} JytStatelessWorkerPool;

JYT_RT_INTERNAL void jyt_actor_mark_system_hidden(JytValue actor_val);
JYT_RT_INTERNAL void jyt_jobs_mark_system_hidden(JytValue job_desc);

JYT_RT_INTERNAL JytValue jyt_json_array_value_take(JytJsonArray *array);
JYT_RT_INTERNAL JytJsonArray *jyt_json_array_new(void);
JYT_RT_INTERNAL void jyt_array_append_cstr_range(JytJsonArray *array, const char *start, size_t len);
JYT_RT_INTERNAL JytValue jyt_string_take(char *owned, size_t length);

/* Independent relaxed atomic statistics (no counter gates correctness). Every counter bumped once per value
 * or per map operation lives in the per-thread JytAllocShard instead; see JYT_SHARD_STRING_VALUES. */
typedef struct {
  _Atomic unsigned long long json_objects;
  _Atomic unsigned long long json_pairs;
  _Atomic unsigned long long json_arrays;
  _Atomic unsigned long long message_allocs;
  _Atomic unsigned long long message_reuses;
  _Atomic unsigned long long message_returns;
  _Atomic unsigned long long message_outstanding;
  _Atomic unsigned long long message_peak_outstanding;
  _Atomic unsigned long long send_clones;
  _Atomic unsigned long long send_moves;
  /* Actor-owned-IO transfer instrumentation (governed socket/listener/tls handles only). */
  _Atomic unsigned long long io_transfer_arms;    /* Io.into_actor arm events */
  _Atomic unsigned long long io_transfer_takes;   /* committed structural atom moves */
  _Atomic unsigned long long io_transfer_poisons; /* source poisons (must equal takes) */
  _Atomic unsigned long long io_handle_closes;    /* governed handle fd actually closed on release */
  _Atomic unsigned long long io_governed_clones;  /* refcount clones of a governed handle */
  _Atomic unsigned long long shape_interns;
  _Atomic unsigned long long shape_reuses;
  _Atomic unsigned long long shape_queries;
  /* Keep separate, never summed: begins == ends (ends counts INVALIDATIONS), promotions; ungated on purpose. */
  _Atomic unsigned long long node_borrow_begins;
  _Atomic unsigned long long node_borrow_ends;
  _Atomic unsigned long long node_borrow_promotions;
} JytAllocStats;

extern JytAllocStats jyt_alloc_stats;
#if JYT_RT_IN_CORE
JYT_RT_GLOBAL uint64_t jyt_fast_json_puts = 0;
JYT_RT_GLOBAL uint64_t jyt_fast_array_appends = 0;
#else
JYT_RT_GLOBAL_DECL uint64_t jyt_fast_json_puts;
JYT_RT_GLOBAL_DECL uint64_t jyt_fast_array_appends;
#endif

#define JYT_ALLOC_STATS_FIELD_COUNT (sizeof(JytAllocStats) / sizeof(_Atomic unsigned long long))

/* Cacheline-aligned per-thread shards: shared fetch-adds cost 18.7 ns/bump at 4 threads, 37.3 at 8, vs 0.02 with stats off; summed totals are eventually exact. */
#define JYT_ALLOC_SHARD_LINE 128  /* >= the 128B line on Apple silicon and the 64B line on x86-64 */
#define JYT_ALLOC_SHARD_COUNT 128 /* index 0 = shared fallback; 1..127 single-writer */

enum {
  JYT_SHARD_XMALLOC_CALLS = 0,
  JYT_SHARD_XMALLOC_BYTES,
  JYT_SHARD_STRDUP_CALLS,
  JYT_SHARD_STRDUP_BYTES,
  JYT_SHARD_CLONES,
  JYT_SHARD_RELEASES,
  JYT_SHARD_STRING_GROWS,  /* Track C: sole-owned string-append backing reallocs; a runaway count = the amortized fast path regressed to per-append growth. */
  /* Per-message counters live here, not in JytAllocStats: a shared atomic bumped on every send was a cache line every worker fought over. */
  JYT_SHARD_MESSAGE_ALLOCS,
  JYT_SHARD_MESSAGE_REUSES,
  JYT_SHARD_MESSAGE_RETURNS,
  JYT_SHARD_SEND_CLONES,
  JYT_SHARD_SEND_MOVES,
  /* An actor's `scheduled` flag set and cleared: their difference is how many actors are queued or running. */
  JYT_SHARD_ACTOR_SCHEDULES,
  JYT_SHARD_ACTOR_UNSCHEDULES,
  /* Always counted, stats switch or not, because allocations() reports them to the program (specs 250, 365,
   * 645 and 1219 read them). They used to be shared atomics bumped on every String, Bytes value, append and
   * map read or write, so every worker thread doing ordinary map work fought over one cache line. */
  JYT_SHARD_STRING_VALUES,
  JYT_SHARD_BYTES_VALUES,
  JYT_SHARD_ARRAY_APPENDS,
  JYT_SHARD_JSON_GETS,
  JYT_SHARD_JSON_PUTS,
  JYT_SHARD_JSON_GET_KEY_FAST,
  JYT_SHARD_JSON_PUT_KEY_FAST,
  JYT_SHARD_JSON_HAS_KEY_FAST,
  JYT_SHARD_JSON_DELETE_KEY_FAST,
  /* The reuse-vs-copy OUTCOME of a mutating store, bumped ONLY by jyt_rc_write_decision -- never at a
     call boundary, so "reached an _owned shim" can never be reported as "updated in place". Keep them
     separate and never sum them into json_puts, which counts both branches on purpose. */
#ifdef JYT_RUNTIME_TEST_HOOKS
  JYT_SHARD_JSON_WRITE_INPLACE,
  JYT_SHARD_JSON_WRITE_COW_COPY,
  /* THE COPY CENSUS, split by what a clone costs (607a review, concern 4). `clones` counts every
     jyt_value_clone call; these say which of them copied nothing (scalar_copies), only bumped a reference
     count (retains), or duplicated payload (deep_copies, deep_copy_bytes: the storage a container or
     string copy duplicated, not counting what its elements retain). Gates' build only, and only under the
     same jyt_alloc_stats_enabled test as `clones`, so the shipped runtime has no new code on these paths. */
  JYT_SHARD_SCALAR_COPIES,
  JYT_SHARD_RETAINS,
  JYT_SHARD_DEEP_COPIES,
  JYT_SHARD_DEEP_COPY_BYTES,
#endif
  /* Boxed value cells handed out and retired by the LLVM shims; made minus retired is the number still live, so a compiled loop that leaks a box per iteration shows up as a count that grows with the iteration count. */
  JYT_SHARD_BOXES_MADE,
  JYT_SHARD_BOXES_RETIRED,
  /* Heap String backings (SDS blocks) allocated and finally freed; made minus retired is the number still live, so a
     dropped String release in compiled code shows up as a live backing at exit. Permanent and short backings are
     static and never counted. */
  JYT_SHARD_STRING_BACKINGS_MADE,
  JYT_SHARD_STRING_BACKINGS_RETIRED,
  /* Compiled-code String releases (jyt_llvm_string_release) by class: of an owner of a heap backing, or of a short or
     static String, which frees nothing. A deleted release of the second kind is invisible to every live count. */
  JYT_SHARD_STRING_RELEASES_OWNED,
  JYT_SHARD_STRING_RELEASES_UNOWNED,
  /* Map hash indexes built by hashing every key, and indexes a copied map took over from its source. */
  JYT_SHARD_JSON_INDEX_BUILDS,
  JYT_SHARD_JSON_INDEX_COPIES,
  JYT_SHARD_FIELD_COUNT
};

/* A whole number of lines, so no two threads' shards share one. */
#define JYT_ALLOC_SHARD_BYTES (JYT_ALLOC_SHARD_LINE * ((JYT_SHARD_FIELD_COUNT * sizeof(unsigned long long) + JYT_ALLOC_SHARD_LINE - 1) / JYT_ALLOC_SHARD_LINE))
typedef struct {
  _Alignas(JYT_ALLOC_SHARD_LINE) _Atomic unsigned long long fields[JYT_SHARD_FIELD_COUNT];
  char pad[JYT_ALLOC_SHARD_BYTES - JYT_SHARD_FIELD_COUNT * sizeof(unsigned long long)];
} JytAllocShard;

_Static_assert(sizeof(JytAllocShard) == JYT_ALLOC_SHARD_BYTES,
               "JytAllocShard must occupy whole cachelines");
_Static_assert(_Alignof(JytAllocShard) == JYT_ALLOC_SHARD_LINE,
               "JytAllocShard must be cacheline-aligned");

#if defined(__ELF__) && (defined(__GNUC__) || defined(__clang__)) && \
    (!defined(__PIC__) || defined(__PIE__))
#define JYT_FAST_TLS 1
#define JYT_TLS_INITIAL_EXEC __attribute__((tls_model("initial-exec")))
#else
#define JYT_FAST_TLS 0
#define JYT_TLS_INITIAL_EXEC
#endif

#if JYT_RT_IN_CORE
JYT_RT_GLOBAL JytAllocShard jyt_alloc_shard0;
JYT_RT_GLOBAL _Atomic(JytAllocShard *) jyt_alloc_shards_extra = NULL;
JYT_RT_GLOBAL _Thread_local JytAllocShard *jyt_alloc_shard_tls JYT_TLS_INITIAL_EXEC = NULL;
JYT_RT_GLOBAL pthread_mutex_t jyt_alloc_shard_mutex = PTHREAD_MUTEX_INITIALIZER;
JYT_RT_GLOBAL pthread_key_t jyt_alloc_shard_key;
JYT_RT_GLOBAL pthread_once_t jyt_alloc_shard_once = PTHREAD_ONCE_INIT;
JYT_RT_GLOBAL size_t jyt_alloc_shard_next = 1;                       /* 0 is the shared fallback shard */
JYT_RT_GLOBAL size_t jyt_alloc_shard_free[JYT_ALLOC_SHARD_COUNT];
JYT_RT_GLOBAL size_t jyt_alloc_shard_free_count = 0;
JYT_RT_GLOBAL int jyt_alloc_shard_key_ready = 0;
#else
JYT_RT_GLOBAL_DECL JytAllocShard jyt_alloc_shard0;
JYT_RT_GLOBAL_DECL _Atomic(JytAllocShard *) jyt_alloc_shards_extra;
JYT_RT_GLOBAL_DECL _Thread_local JytAllocShard *jyt_alloc_shard_tls JYT_TLS_INITIAL_EXEC;
JYT_RT_GLOBAL_DECL pthread_key_t jyt_alloc_shard_key;
JYT_RT_GLOBAL_DECL int jyt_alloc_shard_key_ready;
#endif

JYT_RT_INTERNAL JytAllocShard *jyt_alloc_shard_acquire(void);

/* Hot accessor: one thread-local read plus a never-taken branch; the cold path runs once per thread. On Darwin a
 * _Thread_local read is a call into dyld (_tlv_get_addr), measured at 3% of a map-heavy loop now that the
 * always-on counters live here, so Darwin reads the thread-specific slot instead, as the box free list does. */
static inline JytAllocShard *jyt_alloc_shard_local(void) {
#if defined(__APPLE__)
  JytAllocShard *shard = __atomic_load_n(&jyt_alloc_shard_key_ready, __ATOMIC_ACQUIRE) ? (JytAllocShard *)pthread_getspecific(jyt_alloc_shard_key) : NULL;
#else
  JytAllocShard *shard = jyt_alloc_shard_tls;
#endif
  if (__builtin_expect(shard == NULL, 0)) shard = jyt_alloc_shard_acquire();
  return shard;
}

static inline void jyt_alloc_shard_bump(JytAllocShard *shard, int field, unsigned long long amount) {
  _Atomic unsigned long long *slot = &shard->fields[field];
  if (__builtin_expect(shard == &jyt_alloc_shard0, 0)) {
    /* Shared fallback: exact but contended (see JYT_ALLOC_SHARD_COUNT above) */
    atomic_fetch_add_explicit(slot, amount, memory_order_relaxed);
    return;
  }
  atomic_store_explicit(slot, atomic_load_explicit(slot, memory_order_relaxed) + amount,
                        memory_order_relaxed);
}

/* Count one event on this thread's shard: a load and a store to a line no other thread writes. */
static inline void jyt_alloc_count(int field) {
  if (__builtin_expect(atomic_load_explicit(&jyt_concurrent_user_threads, memory_order_relaxed) == 0, 1)) {
    _Atomic unsigned long long *slot = &jyt_alloc_shard0.fields[field];
    atomic_store_explicit(slot, atomic_load_explicit(slot, memory_order_relaxed) + 1, memory_order_relaxed);
    return;
  }
  jyt_alloc_shard_bump(jyt_alloc_shard_local(), field, 1);
}

/* The actor work counters (JYT_SHARD_ACTOR_SCHEDULES and _UNSCHEDULES) are published with release stores, so the
 * exit drain's acquire reads see a schedule whenever they see the unschedule that followed it. */
static inline void jyt_alloc_count_published(int field) {
  JytAllocShard *shard = jyt_alloc_shard_local();
  _Atomic unsigned long long *slot = &shard->fields[field];
  if (__builtin_expect(shard == &jyt_alloc_shard0, 0)) { atomic_fetch_add_explicit(slot, 1, memory_order_release); return; }
  atomic_store_explicit(slot, atomic_load_explicit(slot, memory_order_relaxed) + 1, memory_order_release);
}

JYT_RT_INTERNAL_HELPER unsigned long long jyt_alloc_shard_total_acquire(int field) {
  unsigned long long total = atomic_load_explicit(&jyt_alloc_shard0.fields[field], memory_order_acquire);
  JytAllocShard *extra = atomic_load_explicit(&jyt_alloc_shards_extra, memory_order_acquire);
  if (extra) {
    for (size_t i = 0; i < JYT_ALLOC_SHARD_COUNT - 1u; i++) total += atomic_load_explicit(&extra[i].fields[field], memory_order_acquire);
  }
  if (field == JYT_SHARD_JSON_PUTS) total += jyt_fast_json_puts;
  else if (field == JYT_SHARD_ARRAY_APPENDS) total += jyt_fast_array_appends;
  return total;
}

/* Sum one logical counter across every shard. See the READ STALENESS note */
JYT_RT_INTERNAL_HELPER unsigned long long jyt_alloc_shard_total(int field) {
  unsigned long long total = atomic_load_explicit(&jyt_alloc_shard0.fields[field], memory_order_relaxed);
  JytAllocShard *extra = atomic_load_explicit(&jyt_alloc_shards_extra, memory_order_acquire);
  if (extra) {
    for (size_t i = 0; i < JYT_ALLOC_SHARD_COUNT - 1u; i++) {
      total += atomic_load_explicit(&extra[i].fields[field], memory_order_relaxed);
    }
  }
  if (field == JYT_SHARD_JSON_PUTS) total += jyt_fast_json_puts;
  else if (field == JYT_SHARD_ARRAY_APPENDS) total += jyt_fast_array_appends;
  return total;
}

JYT_RT_INTERNAL void jyt_alloc_stats_add(_Atomic unsigned long long *field, unsigned long long amount);
JYT_RT_INTERNAL JytJsonObject *jyt_json_object_new(void);
JYT_RT_INTERNAL void jyt_json_object_set_take(JytJsonObject *object, const char *key, JytValue value);
JYT_RT_INTERNAL JytValue jyt_json_value_take(JytJsonObject *object);


/* The global injection queue: ready actors handed in by threads that are not pool workers (the main program, thread-model actors, IO threads) and the overflow of a full worker run queue. A mutex is fine here because a worker drains it in batches and only touches it when its own queue is empty. */
typedef struct {
  pthread_mutex_t mutex;
  JytActor **items;  /* ring buffer; grows under the mutex */
  size_t capacity;
  size_t first;
  atomic_size_t depth;
  unsigned long long enqueued;
  unsigned long long dequeued;
  unsigned long long steals;
} JytWorkerQueue;

/* One worker's run queue: a fixed ring that only its owner pushes to, popped by the owner and stolen from by other workers with a compare-and-swap on `head` (the Go runtime's runq design). `runnext` holds the actor most recently made ready by this worker, so a reply runs next while its message is still in cache. head and tail sit on separate cache lines because thieves write head while the owner writes tail. */
/* Far larger than Go's and Tokio's rings: with thousands of runnable actors per worker (many independent ping-pong pairs), a small ring overflowed into the mutex-guarded injection queue on most turns, and that mutex became the hottest point of the scheduler. */
#define JYT_RUNQ_SIZE 4096u
#define JYT_RUNQ_LINE 128
typedef struct {
  _Alignas(JYT_RUNQ_LINE) _Atomic unsigned int head;
  _Alignas(JYT_RUNQ_LINE) _Atomic unsigned int tail;
  _Atomic(JytActor *) runnext;
  _Atomic(JytActor *) buf[JYT_RUNQ_SIZE];
} JytRunQueue;

enum {
  JYT_WORKER_RUNNING = 0,
  JYT_WORKER_SPINNING = 1,
  JYT_WORKER_PARKED = 2
};

typedef struct JytWorkerStart {
  /* Each slot starts on its own cache line and so is padded to whole lines: the owner writes tick, turn_seq and state on every turn, and a neighbour sharing the line would pay for each write. */
  _Alignas(JYT_RUNQ_LINE) size_t index;
  unsigned long long rng_state;
  unsigned int failed_probe_rounds;
  unsigned int tick;
  unsigned int runnext_streak;
  size_t steal_probe_limit;
  atomic_int state;
  /* Bumped by the owner at the start of every actor turn; the monitor thread reads it to tell a long turn from a series of short ones. */
  atomic_uint turn_seq;
  atomic_ullong processed;
  /* Single-writer statistics (relaxed); only bumped when JYT_SCHEDULER_STATS or JYT_SCHEDULER_PROFILE is set. */
  atomic_ullong enqueued;
  atomic_ullong dequeued;
  atomic_ullong steals;
  /* Parking. A parked worker sleeps on its OWN condition variable, so waking one worker never touches the others. `spinning` is this worker's share of jyt_worker_pool.nspinning; `woken_spinning` is set by the waker, under the pool mutex, when it counted this worker as a spinner on its behalf. */
  pthread_mutex_t park_mutex;
  pthread_cond_t park_cond;
  int notified;
  int spinning;
  int woken_spinning;
  int idle_listed;
  int park_poll_fd;
  int park_wake_fd;
  struct JytWorkerStart *next_idle;
  /* Cross-worker timer stealing & 10 ms cooperative loop preemption state. */
  pthread_mutex_t bind_mutex;
  void *bound_fibers;
  _Atomic uintptr_t *bound_guard;
  _Atomic int *bound_reason;
  _Atomic(JytActor *) running_actor;
  atomic_int preempt_armed;
  atomic_int stop_armed;
  atomic_ullong earliest_stealable_wake_ns;
  atomic_ullong earliest_any_wake_ns;
} JytWorkerStart;

/* An OS thread that can carry a worker slot. Slots (JytWorkerStart: run queue, parking) are fixed at one per core; threads are not: a thread that is about to block in an actor (sleep) hands its slot to a spare thread, so the core keeps running other actors, and becomes a spare itself once its turn ends (the Go runtime's handoff of a P when an M blocks). */
typedef struct JytWorkerThread {
  pthread_t thread;
  pthread_mutex_t mutex;
  pthread_cond_t cond;
  size_t assigned;
  int has_assignment;
  struct JytWorkerThread *next_spare;
  struct JytWorkerThread *next_all;
} JytWorkerThread;

typedef struct {
  pthread_mutex_t mutex;          /* start/shutdown, the idle-worker list and the thread lists; never taken on the per-message path */
  pthread_cond_t cond;
  JytWorkerThread *all_threads;
  JytWorkerThread *spare_threads;
  size_t thread_total;            /* threads started, joined at shutdown */
  size_t live_threads;            /* threads not yet ended; bounded by max_threads */
  size_t spare_count;
  size_t max_threads;
  atomic_ullong handoffs;
  atomic_ullong inline_turns;
  atomic_ullong hog_warnings;
  atomic_ullong turn_timeout_ns;
  JytWorkerStart *starts;
  JytRunQueue *runqs;
  JytWorkerQueue injection;
  size_t thread_count;
  int started;
  atomic_int shutting_down;
  atomic_size_t next_queue;
  JytWorkerStart *idle_list;
  atomic_size_t npidle;           /* workers on idle_list */
  atomic_size_t nspinning;        /* workers looking for work without having found any; the wakeup protocol's counter */
  atomic_size_t running_workers;  /* state census for scheduler_info; transitions only */
  atomic_size_t spinning_workers;
  atomic_size_t parked_workers;
  size_t max_spinning_workers;
  int stats_enabled;
  int profile_enabled;
  atomic_ullong max_ready_depth;
  atomic_ullong sleep_events;
  atomic_ullong wake_signals;
  /* The monitor thread (see jyt_worker_monitor_main): rescues actors queued behind a turn that runs or blocks for long. */
  pthread_t monitor_thread;
  pthread_mutex_t monitor_mutex;
  pthread_cond_t monitor_cond;
  int monitor_started;
  atomic_ullong monitor_rescues;
  atomic_ullong backpressure_waits;  /* counted only when JYT_SCHEDULER_STATS or JYT_SCHEDULER_PROFILE is set */
  atomic_ullong unrun_receiver_waits;  /* likewise: senders that stopped for a queued receiver that was not running (jyt_send_note_unrun) */
  atomic_size_t stealable_sleepers;  /* fast-path count of parked pure-sleep fibers eligible for cross-worker stealing */
} JytWorkerPool;

typedef struct {
  atomic_ullong registry_lock_wait_ns;
  atomic_ullong registry_lock_acquires;
  atomic_ullong registry_nodes_scanned;
  atomic_ullong mailbox_lock_wait_ns;
  atomic_ullong mailbox_lock_acquires;
  atomic_ullong mailbox_enqueues;       /* messages accepted, not atomic publications */
  atomic_ullong mailbox_chain_publishes; /* successful receiver-inbox atomic chain publishes */
  atomic_ullong fiber_timer_parks;      /* real worker-local sleeping turn placements */
  atomic_ullong fiber_timer_insert_compares; /* ordered-list insertion nodes examined */
  atomic_ullong mailbox_dequeues;
  atomic_ullong message_pool_lock_wait_ns;
  atomic_ullong message_pool_lock_acquires;
  atomic_ullong message_allocations;
  atomic_ullong message_reuses;
  atomic_ullong message_returns;
  atomic_ullong queue_lock_wait_ns;
  atomic_ullong queue_lock_acquires;
  atomic_ullong local_queue_pops;
  atomic_ullong steal_attempts;
  atomic_ullong steal_lock_attempts;
  atomic_ullong steal_empty_skips;
  atomic_ullong steal_successes;
  atomic_ullong steal_probe_rounds;
  atomic_ullong steal_full_sweeps;
  atomic_ullong steal_batches;
  atomic_ullong stolen_actors;
  atomic_ullong injection_enqueues;
  atomic_ullong injection_drains;
  atomic_ullong injection_actors;
  atomic_ullong park_events;
  atomic_ullong yield_events;
  atomic_ullong state_transitions;
  atomic_ullong actor_turns;
  atomic_ullong actor_turn_runtime_ns;
  atomic_ullong value_clone_calls;
  atomic_ullong value_release_calls;
  atomic_ullong deep_value_clones;
  atomic_ullong refcount_value_clones;
} JytSchedulerProfile;

#if JYT_RT_IN_ACTORS_JOBS
static JytWorkerPool jyt_worker_pool = {
  .mutex = PTHREAD_MUTEX_INITIALIZER,
  .cond = PTHREAD_COND_INITIALIZER,
  .next_queue = ATOMIC_VAR_INIT(0)
};
/* A synchronous local call is an external ingress boundary, never an actor suspension. */
static _Thread_local JytActor *jyt_current_actor = NULL;
#endif
extern atomic_int jyt_concurrent_user_threads;
#if JYT_RT_IN_CORE
JYT_RT_GLOBAL int jyt_scheduler_profile_enabled = 0;
JYT_RT_GLOBAL JytSchedulerProfile jyt_scheduler_profile = {0};
JYT_RT_GLOBAL _Thread_local size_t jyt_current_worker_index = SIZE_MAX;
#else
JYT_RT_GLOBAL_DECL int jyt_scheduler_profile_enabled;
JYT_RT_GLOBAL_DECL JytSchedulerProfile jyt_scheduler_profile;
JYT_RT_GLOBAL_DECL _Thread_local size_t jyt_current_worker_index;
#endif

JYT_RT_INTERNAL_HELPER void jyt_scheduler_profile_reset(void) {
  atomic_store_explicit(&jyt_scheduler_profile.registry_lock_wait_ns, 0, memory_order_relaxed);
  atomic_store_explicit(&jyt_scheduler_profile.registry_lock_acquires, 0, memory_order_relaxed);
  atomic_store_explicit(&jyt_scheduler_profile.registry_nodes_scanned, 0, memory_order_relaxed);
  atomic_store_explicit(&jyt_scheduler_profile.mailbox_lock_wait_ns, 0, memory_order_relaxed);
  atomic_store_explicit(&jyt_scheduler_profile.mailbox_lock_acquires, 0, memory_order_relaxed);
  atomic_store_explicit(&jyt_scheduler_profile.mailbox_enqueues, 0, memory_order_relaxed);
  atomic_store_explicit(&jyt_scheduler_profile.mailbox_chain_publishes, 0, memory_order_relaxed);
  atomic_store_explicit(&jyt_scheduler_profile.fiber_timer_parks, 0, memory_order_relaxed);
  atomic_store_explicit(&jyt_scheduler_profile.fiber_timer_insert_compares, 0, memory_order_relaxed);
  atomic_store_explicit(&jyt_scheduler_profile.mailbox_dequeues, 0, memory_order_relaxed);
  atomic_store_explicit(&jyt_scheduler_profile.message_pool_lock_wait_ns, 0, memory_order_relaxed);
  atomic_store_explicit(&jyt_scheduler_profile.message_pool_lock_acquires, 0, memory_order_relaxed);
  atomic_store_explicit(&jyt_scheduler_profile.message_allocations, 0, memory_order_relaxed);
  atomic_store_explicit(&jyt_scheduler_profile.message_reuses, 0, memory_order_relaxed);
  atomic_store_explicit(&jyt_scheduler_profile.message_returns, 0, memory_order_relaxed);
  atomic_store_explicit(&jyt_scheduler_profile.queue_lock_wait_ns, 0, memory_order_relaxed);
  atomic_store_explicit(&jyt_scheduler_profile.queue_lock_acquires, 0, memory_order_relaxed);
  atomic_store_explicit(&jyt_scheduler_profile.local_queue_pops, 0, memory_order_relaxed);
  atomic_store_explicit(&jyt_scheduler_profile.steal_attempts, 0, memory_order_relaxed);
  atomic_store_explicit(&jyt_scheduler_profile.steal_lock_attempts, 0, memory_order_relaxed);
  atomic_store_explicit(&jyt_scheduler_profile.steal_empty_skips, 0, memory_order_relaxed);
  atomic_store_explicit(&jyt_scheduler_profile.steal_successes, 0, memory_order_relaxed);
  atomic_store_explicit(&jyt_scheduler_profile.steal_probe_rounds, 0, memory_order_relaxed);
  atomic_store_explicit(&jyt_scheduler_profile.steal_full_sweeps, 0, memory_order_relaxed);
  atomic_store_explicit(&jyt_scheduler_profile.steal_batches, 0, memory_order_relaxed);
  atomic_store_explicit(&jyt_scheduler_profile.stolen_actors, 0, memory_order_relaxed);
  atomic_store_explicit(&jyt_scheduler_profile.injection_enqueues, 0, memory_order_relaxed);
  atomic_store_explicit(&jyt_scheduler_profile.injection_drains, 0, memory_order_relaxed);
  atomic_store_explicit(&jyt_scheduler_profile.injection_actors, 0, memory_order_relaxed);
  atomic_store_explicit(&jyt_scheduler_profile.park_events, 0, memory_order_relaxed);
  atomic_store_explicit(&jyt_scheduler_profile.yield_events, 0, memory_order_relaxed);
  atomic_store_explicit(&jyt_scheduler_profile.state_transitions, 0, memory_order_relaxed);
  atomic_store_explicit(&jyt_scheduler_profile.actor_turns, 0, memory_order_relaxed);
  atomic_store_explicit(&jyt_scheduler_profile.actor_turn_runtime_ns, 0, memory_order_relaxed);
  atomic_store_explicit(&jyt_scheduler_profile.value_clone_calls, 0, memory_order_relaxed);
  atomic_store_explicit(&jyt_scheduler_profile.value_release_calls, 0, memory_order_relaxed);
  atomic_store_explicit(&jyt_scheduler_profile.deep_value_clones, 0, memory_order_relaxed);
  atomic_store_explicit(&jyt_scheduler_profile.refcount_value_clones, 0, memory_order_relaxed);
}


#if JYT_RT_IN_CORE
JYT_RT_GLOBAL pthread_mutex_t jyt_stdout_mutex = PTHREAD_MUTEX_INITIALIZER;
#ifdef JYT_RUNTIME_TEST_HOOKS
JYT_RT_GLOBAL int jyt_alloc_stats_enabled = 0;
JYT_RT_GLOBAL int jyt_rc_assert_enabled = 0;
JYT_RT_GLOBAL int jyt_rc_cow_force_shared = 0;
JYT_RT_GLOBAL int jyt_violate_cow_uniqueness_enabled = 0;
JYT_RT_GLOBAL int jyt_violate_value_semantics_enabled = 0;
#endif
JYT_RT_GLOBAL int jyt_stats_enabled = 0;
JYT_RT_GLOBAL int jyt_opt_profile_enabled = 0;
JYT_RT_GLOBAL int jyt_violate_box_isolation_enabled = 0;
JYT_RT_GLOBAL _Thread_local int jyt_unit_failed_reason = JYT_UNIT_REASON_NONE;
JYT_RT_GLOBAL _Atomic int jyt_count_errors = 0;
JYT_RT_GLOBAL _Thread_local int jyt_runtime_error_silence_depth = 0;
JYT_RT_GLOBAL pthread_mutex_t jyt_argv_mutex = PTHREAD_MUTEX_INITIALIZER;
JYT_RT_GLOBAL int jyt_argc_snapshot = 0;
JYT_RT_GLOBAL char **jyt_argv_snapshot = NULL;
JYT_RT_GLOBAL atomic_int jyt_error_count_value = ATOMIC_VAR_INIT(0);
JYT_RT_GLOBAL _Thread_local char jyt_thread_error_message[256];
JYT_RT_GLOBAL _Thread_local char *jyt_thread_error_full;
JYT_RT_GLOBAL _Thread_local size_t jyt_thread_error_length;
JYT_RT_GLOBAL _Thread_local JytFailureKind jyt_thread_error_kind;
JYT_RT_GLOBAL pthread_once_t jyt_error_key_once = PTHREAD_ONCE_INIT;
JYT_RT_GLOBAL pthread_key_t jyt_error_key;
#else
JYT_RT_GLOBAL_DECL pthread_mutex_t jyt_stdout_mutex;
#ifdef JYT_RUNTIME_TEST_HOOKS
JYT_RT_GLOBAL_DECL int jyt_alloc_stats_enabled;
JYT_RT_GLOBAL_DECL int jyt_rc_assert_enabled;
JYT_RT_GLOBAL_DECL int jyt_rc_cow_force_shared;
JYT_RT_GLOBAL_DECL int jyt_violate_cow_uniqueness_enabled;
JYT_RT_GLOBAL_DECL int jyt_violate_value_semantics_enabled;
#endif
JYT_RT_GLOBAL_DECL int jyt_stats_enabled;
JYT_RT_GLOBAL_DECL int jyt_opt_profile_enabled;
JYT_RT_GLOBAL_DECL int jyt_violate_box_isolation_enabled;
JYT_RT_GLOBAL_DECL _Thread_local int jyt_unit_failed_reason;
JYT_RT_GLOBAL_DECL _Atomic int jyt_count_errors;
JYT_RT_GLOBAL_DECL _Thread_local int jyt_runtime_error_silence_depth;
JYT_RT_GLOBAL_DECL pthread_mutex_t jyt_argv_mutex;
JYT_RT_GLOBAL_DECL int jyt_argc_snapshot;
JYT_RT_GLOBAL_DECL char **jyt_argv_snapshot;
JYT_RT_GLOBAL_DECL atomic_int jyt_error_count_value;
JYT_RT_GLOBAL_DECL _Thread_local char jyt_thread_error_message[256];
JYT_RT_GLOBAL_DECL _Thread_local char *jyt_thread_error_full;
JYT_RT_GLOBAL_DECL _Thread_local size_t jyt_thread_error_length;
JYT_RT_GLOBAL_DECL _Thread_local JytFailureKind jyt_thread_error_kind;
JYT_RT_GLOBAL_DECL pthread_once_t jyt_error_key_once;
JYT_RT_GLOBAL_DECL pthread_key_t jyt_error_key;
#endif
#ifndef JYT_RUNTIME_TEST_HOOKS
enum { jyt_alloc_stats_enabled = 0, jyt_rc_assert_enabled = 0, jyt_violate_value_semantics_enabled = 0 };
#endif

JYT_RT_INTERNAL_HELPER void jyt_stdout_flush_before_diagnostic(void) {
  fflush(stdout);
}
JYT_RT_INTERNAL void jyt_opt_profile_init_from_env(void);
JYT_RT_INTERNAL void jyt_opt_profile_report_once(int free_live);
JYT_RT_INTERNAL void jyt_opt_note_cow_copy(size_t copied_bytes, uintptr_t caller_pc);
JYT_RT_INTERNAL void jyt_opt_note_ic_miss(uintptr_t ic_addr, uintptr_t caller_pc,
                                          uint32_t shape_id, const char *field_key,
                                          size_t field_key_len);
JYT_RT_INTERNAL void jyt_opt_note_box_sample_slow(JytOptThreadSketch *sk,
                                                  int64_t *countdown_ptr,
                                                  uintptr_t caller_pc);
JYT_RT_INTERNAL_HELPER void jyt_error_buffer_destroy(void *buffer) {
  /* POSIX clears the key before this callback. Another TLS destructor can
   * report a fresh error afterward: do not leave its previous owner dangling. */
  if (jyt_thread_error_full == buffer) {
    jyt_thread_error_full = NULL;
    jyt_thread_error_length = 0;
  }
  free(buffer);
}
JYT_RT_INTERNAL_HELPER void jyt_error_key_initialize(void) {
  if (pthread_key_create(&jyt_error_key, jyt_error_buffer_destroy) != 0) {
    fputs("hey: could not allocate thread error owner\n", stderr); abort();
  }
}
JYT_RT_INTERNAL_HELPER void jyt_runtime_error_buffer_clear(void) {
  if (!jyt_thread_error_full) return;
  if (pthread_setspecific(jyt_error_key, NULL) != 0) {
    /* A registered pointer remains owned by its key; never free it twice. */
    fputs("hey: could not detach thread error owner\n", stderr); abort();
  }
  free(jyt_thread_error_full);
  jyt_thread_error_full = NULL;
  jyt_thread_error_length = 0;
}

#if defined(_WIN32)
#define JYT_RUNTIME_RECOVERY_JUMP(recovery) longjmp((recovery)->jump, 1)
#else
#define JYT_RUNTIME_RECOVERY_JUMP(recovery) JYT_RUNTIME_RECOVERY_LONGJMP(recovery)
#endif
/* I4-a2 forward decls: the borrowed readers run the same lookup on the ORIGINAL box and still return a fresh clone of the element */
JYT_RT_INTERNAL JytValue jyt_json_get_key_borrowed(const JytValue *object, const char *key);
JYT_RT_INTERNAL JytValue jyt_json_get_borrowed(const JytValue *collection, const JytValue *key);
JYT_RT_INTERNAL int jyt_int_index_size_borrowed(const JytValue *key, size_t *position);
/* <NEXT-SPEC>: `has` dispatches on receiver kind and key runtime type; both lanes share this one body so they cannot drift (standing rule 25) */
JYT_RT_INTERNAL int jyt_json_has_borrowed(const JytValue *collection, const JytValue *key);
JYT_RT_INTERNAL void jyt_worker_pool_shutdown(void);
JYT_RT_INTERNAL void jyt_stateless_worker_pools_prepare_shutdown(void);
JYT_RT_INTERNAL void jyt_stateless_worker_scaler_shutdown(void);
JYT_RT_INTERNAL void jyt_stateless_worker_pools_cleanup(void);
JYT_RT_INTERNAL void jyt_named_jobs_cleanup(void);
JYT_RT_INTERNAL void jyt_named_job_retry_shutdown(void);
JYT_RT_INTERNAL void jyt_scheduler_report_if_enabled(void);
JYT_RT_INTERNAL void jyt_io_reactor_shutdown(void);
JYT_RT_INTERNAL void jyt_actor_free_joined(JytActor *actor);
JYT_RT_INTERNAL void jyt_actor_release_joined_payload(JytActor *actor);
JYT_RT_INTERNAL void jyt_actor_link_monitor_shutdown(void);
JYT_RT_INTERNAL void jyt_actor_enqueue(JytActor *actor, JytValue message);
JYT_RT_INTERNAL int jyt_actor_enqueue_by_pid(unsigned long pid, JytValue message);
JYT_RT_INTERNAL int jyt_safepoint_preempt_arm(_Atomic uintptr_t *guard, _Atomic int *reason);
JYT_RT_INTERNAL void jyt_safepoint_preempt_disarm(_Atomic uintptr_t *guard, _Atomic int *reason, int clear_flag);
JYT_RT_INTERNAL void jyt_fiber_preempt_yield(void);
/* Every listening socket gets one accept-queue depth. An undersized queue drops handshakes (connect stalls) and,
 * on macOS, resets established connections before accept() returns them, so a burst or brief stall loses requests. */
#define JYT_LISTEN_BACKLOG 128

/* I5 stage (b): the thread-handoff / shared-state isolating copy, defined beside jyt_value_clone */
JYT_RT_INTERNAL JytValue jyt_value_copy_isolated(JytValue value);
JYT_RT_INTERNAL void jyt_link_propagate_exit(unsigned long pid, const char *reason);
JYT_RT_INTERNAL JytValue jyt_actor_spawn_pooled_llvm_values_internal(const char *name, int model, void *step, size_t count, JytValue values[]);

JYT_RT_INTERNAL void *jyt_xmalloc(size_t size);
JYT_RT_INTERNAL size_t jyt_default_worker_count(void);
JYT_RT_INTERNAL int jyt_wait_fd_readable(int fd, long timeout_ms);
JYT_RT_INTERNAL int jyt_wait_fd_writable(int fd, long timeout_ms);
JYT_RT_INTERNAL int jyt_write_all_fd_cstr(int fd, const char *data, size_t len);
JYT_RT_INTERNAL int jyt_net_fd_from_value(JytValue value);
JYT_RT_INTERNAL long jyt_object_field_int(JytValue object, const char *key, long fallback);


/* The counting halves stay out of line; the gate test is inlined into every allocation. */
__attribute__((noinline)) static void jyt_alloc_note_xmalloc_counted(size_t size) {
  JytAllocShard *shard = jyt_alloc_shard_local();
  jyt_alloc_shard_bump(shard, JYT_SHARD_XMALLOC_CALLS, 1);
  jyt_alloc_shard_bump(shard, JYT_SHARD_XMALLOC_BYTES, (unsigned long long)size);
}

__attribute__((noinline)) static void jyt_alloc_note_strdup_counted(size_t size) {
  JytAllocShard *shard = jyt_alloc_shard_local();
  jyt_alloc_shard_bump(shard, JYT_SHARD_STRDUP_CALLS, 1);
  jyt_alloc_shard_bump(shard, JYT_SHARD_STRDUP_BYTES, (unsigned long long)size);
}

static inline void jyt_alloc_note_xmalloc(size_t size) {
  /* Hot path on every jyt_xmalloc; gated, and when ON both bumps land on THIS THREAD'S shard -- no shared cacheline, no RMW */
  if (__builtin_expect(jyt_alloc_stats_enabled, 0)) jyt_alloc_note_xmalloc_counted(size);
}

static inline void jyt_alloc_note_strdup(size_t size) {
  if (__builtin_expect(jyt_alloc_stats_enabled, 0)) jyt_alloc_note_strdup_counted(size);
}


typedef struct {
  char *data;
  size_t length;
  size_t capacity;
  /* Bytes reserved in front of data: 0 for a plain buffer (data is the allocation), the SDS header size for
   * a buffer that finishes as an SDS String (jyt_buffer_init_sds / jyt_buffer_finish_sds). */
  size_t prefix;
} JytBuffer;




/* Privatized internal runtime helpers (removed from public jyt_runtime.h) */
JYT_RT_INTERNAL int jyt_value_is_actor_init(JytValue value);
JYT_RT_INTERNAL JytValue jyt_actor_arg_clone(void *arg, size_t index);
JYT_RT_INTERNAL void jyt_actor_arg_set(void *arg, size_t index, JytValue value);
JYT_RT_INTERNAL void jyt_actor_args_release(void *arg);

/* Cross-unit internal PAL & runtime forward declarations */
JYT_RT_INTERNAL void jyt_rc_assert_acyclic(const void *parent_header, JytValue child,
                                  const char *site);
JYT_RT_INTERNAL int jyt_rc_count_is_unique(size_t refs);
JYT_RT_INTERNAL int jyt_rc_object_is_unique(const JytJsonObject *object);
JYT_RT_INTERNAL int jyt_rc_array_is_unique(const JytJsonArray *array);
JYT_RT_INTERNAL void jyt_box_pool_thread_end(void *pool);
JYT_RT_INTERNAL void jyt_box_cell_retire(JytValue *box);
JYT_RT_INTERNAL void *jyt_small_take(size_t bytes);
JYT_RT_INTERNAL void jyt_small_give(void *block, size_t bytes);
JYT_RT_INTERNAL void jyt_box_isolation_violation_touch(void);
JYT_RT_INTERNAL int jyt_string_clone_is_bump(void);
JYT_RT_INTERNAL void jyt_alloc_stats_add(_Atomic unsigned long long *field, unsigned long long amount);
JYT_RT_INTERNAL void jyt_alloc_shard_bind_thread(void);
JYT_RT_INTERNAL char *jyt_strdup(const char *value);
JYT_RT_INTERNAL void *jyt_xmalloc(size_t size);
JYT_RT_INTERNAL void *jyt_xrealloc(void *ptr, size_t size);
JYT_RT_INTERNAL int jyt_hex_nibble(char c);
JYT_RT_INTERNAL char *jyt_bytes_to_hex(const unsigned char *data, size_t length);
JYT_RT_INTERNAL int jyt_bytes_are_utf8(const unsigned char *data, size_t length);
JYT_RT_INTERNAL unsigned long long jyt_now_ns(void);
JYT_RT_INTERNAL JytValue jyt_result_make(int ok, JytValue value, JytValue error, JytValue code);
JYT_RT_INTERNAL JytValue jyt_result_ok_take(JytValue value);
JYT_RT_INTERNAL JytValue jyt_result_error_with_value_take(const char *code, const char *message, JytValue value);
JYT_RT_INTERNAL JytValue jyt_result_error_cstr(const char *code, const char *message);
JYT_RT_INTERNAL void *jyt_region_carve_object(size_t bytes);
JYT_RT_INTERNAL void *jyt_region_carve_aux_for(const void *owner_hdr, size_t bytes);
JYT_RT_INTERNAL void *jyt_region_carve_zero_rc_box(void);
JYT_RT_INTERNAL void *jyt_region_carve_zero_rc_bytes(size_t aligned_bytes, void **out_slab, size_t *out_slab_size);
#define JYT_REGION_CHUNK_SHIFT 21u
#define JYT_REGION_CHUNK_BYTES ((size_t)1 << JYT_REGION_CHUNK_SHIFT) /* 2 MiB aligned TLS bump slab */
JYT_RT_INTERNAL void *jyt_region_carve_arena_zrc(void *arena_ptr, size_t aligned_bytes, void **out_slab, size_t *out_slab_size);
JYT_RT_INTERNAL int jyt_region_owns_box_cell(const void *box);
JYT_RT_INTERNAL void jyt_region_object_died(const void *object);
JYT_RT_INTERNAL void *jyt_region_current_opaque(void);
JYT_RT_INTERNAL void jyt_region_unwind_to(void *saved);
JYT_RT_INTERNAL void *jyt_region_push_turn(void);
JYT_RT_INTERNAL void jyt_region_pop_turn(void *region);
typedef struct JytRegionSuspend {
  void *active;
  uint32_t zero_rc_depth;
} JytRegionSuspend;
JYT_RT_INTERNAL JytRegionSuspend jyt_region_suspend_begin(void);
JYT_RT_INTERNAL void jyt_region_suspend_end(JytRegionSuspend saved);
JYT_RT_INTERNAL void jyt_region_fiber_clean(void);
JYT_RT_INTERNAL void jyt_arena_shutdown(void);
JYT_RT_INTERNAL JytValue jyt_region_promote_value(JytValue value);
JYT_RT_INTERNAL void jyt_region_stats_enable(int enabled);
JYT_RT_INTERNAL void jyt_region_stats_report(void);
JYT_RT_INTERNAL JytJsonObject *jyt_json_object_new(void);
JYT_RT_INTERNAL void jyt_json_object_promote_borrowed_keys(JytJsonObject *object);
JYT_RT_INTERNAL int jyt_json_object_entries_inline(const JytJsonObject *object);
JYT_RT_INTERNAL void jyt_json_object_unshape(JytJsonObject *object);
JYT_RT_INTERNAL JytJsonPair *jyt_json_object_grow_entries(JytJsonObject *object, size_t capacity);
JYT_RT_INTERNAL void jyt_json_object_reserve(JytJsonObject *object, size_t needed);
JYT_RT_INTERNAL void jyt_json_index_copy_into(JytJsonObject *copy, const JytJsonHashIndex *source_index);
JYT_RT_INTERNAL JytValue jyt_value_isolate_owned(JytValue value);
JYT_RT_INTERNAL void jyt_runtime_error_take_range(JytFailureKind kind, char *message, size_t length);
JYT_RT_INTERNAL char *jyt_runtime_failure_reason(void);
JYT_RT_INTERNAL void *jyt_unit_deadline_park(void);
JYT_RT_INTERNAL void jyt_unit_deadline_resume(void *handle);
JYT_RT_INTERNAL void *jyt_unit_deadline_begin_cancelable(unsigned long long timeout_ns);
JYT_RT_INTERNAL void *jyt_unit_deadline_begin_at(unsigned long long timeout_ns, unsigned long long now_ns);
JYT_RT_INTERNAL void jyt_unit_deadline_arm_cancel_after(void *handle, unsigned long long grace_ns, int reason);
JYT_RT_INTERNAL int jyt_safepoint_interrupt_arm(_Atomic uintptr_t *guard, _Atomic int *reason, int why);
JYT_RT_INTERNAL void jyt_safepoint_interrupt_disarm(_Atomic int *reason, int expected_why, int clear_flag);
void jyt_unit_fail_reason(int reason, uint32_t site);
JYT_RT_INTERNAL int jyt_ascii_strncasecmp(const char *a, const char *b, size_t n);
JYT_RT_INTERNAL char *jyt_web_owned_string_key(JytValue object, const char *key);
JYT_RT_INTERNAL long jyt_web_int_key_or(JytValue object, const char *key, long fallback);
JYT_RT_INTERNAL const JytValue *jyt_web_borrow_key_ref(JytValue object, const char *key);
JYT_RT_INTERNAL const char *jyt_web_borrow_string_key(JytValue object, const char *key,
                                             char scratch[13], int *valid);
JYT_RT_INTERNAL const char *jyt_web_report_string_key(JytValue object, const char *key,
                                             char scratch[13], int *valid);
JYT_RT_INTERNAL JytValue jyt_json_put_key_sds(JytValue collection, const char *key, JytValue value);
JYT_RT_INTERNAL JytValue jyt_json_put_key_owned_static(JytValue collection, const char *key, JytValue value);
JYT_RT_INTERNAL JytValue jyt_json_put_owned(JytValue collection, JytValue key, JytValue value);
JYT_RT_INTERNAL void jyt_string_cap_require(size_t length);
JYT_RT_INTERNAL JytStringBacking *jyt_string_backing_new_uninit(size_t length);
JYT_RT_INTERNAL JytStringBacking *jyt_string_backing_new_owned(const char *text, size_t length);
JYT_RT_INTERNAL void jyt_string_backing_retain(JytStringBacking *backing);
JYT_RT_INTERNAL void jyt_string_backing_release(JytStringBacking *backing);
JYT_RT_INTERNAL JytStringBacking *jyt_string_backing_grow(JytStringBacking *backing, size_t need);
JYT_RT_INTERNAL void jyt_runtime_owner_recovery_push(JytRuntimeRecovery *recovery);
JYT_RT_INTERNAL void jyt_runtime_owner_recovery_pop(JytRuntimeRecovery *recovery);
JYT_RT_INTERNAL JytValue jyt_value_copy_isolated(JytValue value);
JYT_RT_INTERNAL JytValue jyt_string_from_str_owned(JytStr owned);
JYT_RT_INTERNAL JytValue jyt_string_from_backing(JytStringBacking *backing, size_t offset, size_t length, int retain);
JYT_RT_INTERNAL void jyt_buffer_init_sds(JytBuffer *buffer);
JYT_RT_INTERNAL char *jyt_buffer_finish_sds(JytBuffer *buffer);
JYT_RT_INTERNAL char *jyt_sds_take_string(JytValue value);
JYT_RT_INTERNAL JytValue jyt_sds_value(const char *data);
JYT_RT_INTERNAL JytValue jyt_string_borrowed_sds(const char *data);
JYT_RT_INTERNAL JytValue jyt_string_take(char *owned, size_t length);
JYT_RT_INTERNAL JytBytesBacking *jyt_bytes_backing_new_uninit(size_t length);
JYT_RT_INTERNAL JytBytesBacking *jyt_bytes_backing_new_owned(const unsigned char *data, size_t length);
JYT_RT_INTERNAL JytBytesBacking *jyt_bytes_backing_new_mapped(unsigned char *base, size_t length);
JYT_RT_INTERNAL void jyt_bytes_backing_release(JytBytesBacking *backing);
JYT_RT_INTERNAL JytValue jyt_bytes_from_backing(JytBytesBacking *backing, size_t offset, size_t length, int retain);
JYT_RT_INTERNAL long jyt_find_bytes(const unsigned char *haystack, size_t hay_len, const unsigned char *needle, size_t needle_len);
JYT_RT_INTERNAL long jyt_text_to_i64_strict(const char *data, size_t length, int base);
JYT_RT_INTERNAL JytValue jyt_text_to_int_strict(const char *data, size_t length, int base);
JYT_RT_INTERNAL const pthread_attr_t *jyt_default_worker_thread_attr(int is_actor);
JYT_RT_INTERNAL int jyt_int_index_size_borrowed(const JytValue *value, size_t *index);
JYT_RT_INTERNAL JytValue jyt_big_make(const uint64_t *d, size_t n, int neg);
JYT_RT_INTERNAL JytValue jyt_owned_binary_take(JytValue *slot);
JYT_RT_INTERNAL JytValue jyt_owned_binary_finish(JytFrameCleanup *frame, JytValue *left,
                                       JytValue *right, JytValue result);
JYT_RT_INTERNAL int jyt_value_is_string_literal(JytValue value, const char *literal);
JYT_RT_INTERNAL int jyt_io_target_require_cstr(JytValue target, const char *context);
JYT_RT_INTERNAL char *jyt_io_mode_cstr(JytValue mode, const char *fallback);
JYT_RT_INTERNAL char *jyt_json_field_owned_cstr(JytValue object, const char *key_name);
JYT_RT_INTERNAL int jyt_io_target_is_kind(JytValue target, const char *kind);
JYT_RT_INTERNAL void jyt_write_text_to_stream(FILE *stream, const char *text, size_t length, int newline, pthread_mutex_t *mutex);
JYT_RT_INTERNAL uint32_t jyt_empty_object_shape_id(void);
JYT_RT_INTERNAL void jyt_shape_registry_shutdown(void);
JYT_RT_INTERNAL void jyt_json_object_reserve_exact(JytJsonObject *object, size_t needed);
JYT_RT_INTERNAL JytJsonPair *jyt_json_find_pair_range(JytJsonObject *object, const char *key, size_t length);
JYT_RT_INTERNAL void jyt_json_object_set_take(JytJsonObject *object, const char *key, JytValue value);
JYT_RT_INTERNAL void jyt_json_object_set_take_static(JytJsonObject *object, const char *key, JytValue value);
JYT_RT_INTERNAL void jyt_json_object_set_take_sds(JytJsonObject *object, const char *key, JytValue value);
JYT_RT_INTERNAL void jyt_json_object_release(JytJsonObject *object);
JYT_RT_INTERNAL JytJsonObject *jyt_json_object_clone(JytJsonObject *object);
JYT_RT_INTERNAL JytValue jyt_json_value_take(JytJsonObject *object);
JYT_RT_INTERNAL JytValue jyt_json_array_value_take(JytJsonArray *array);
JYT_RT_INTERNAL void jyt_json_array_resize_storage(JytJsonArray *array, size_t next, JytArrayRepr repr);
JYT_RT_INTERNAL JytJsonArray *jyt_json_array_new(void);
JYT_RT_INTERNAL void jyt_json_array_append_take(JytJsonArray *array, JytValue value);
JYT_RT_INTERNAL void jyt_json_array_set_take(JytJsonArray *array, size_t index, JytValue value);
JYT_RT_INTERNAL void jyt_json_array_release(JytJsonArray *array);
JYT_RT_INTERNAL JytJsonArray *jyt_json_array_clone(JytJsonArray *array);
JYT_RT_INTERNAL int jyt_rc_write_decision(int reuse);
JYT_RT_INTERNAL JytValue jyt_rc_cow_unshare_object(JytValue collection);
JYT_RT_INTERNAL JytValue jyt_rc_cow_unshare_array(JytValue collection);
JYT_RT_INTERNAL void jyt_buffer_dispose(JytBuffer *buffer);
JYT_RT_INTERNAL int jyt_i64_to_decimal(char *out, int64_t value);
JYT_RT_INTERNAL void jyt_buffer_init(JytBuffer *buffer);
JYT_RT_INTERNAL void jyt_buffer_reserve(JytBuffer *buffer, size_t extra);
JYT_RT_INTERNAL void jyt_buffer_append(JytBuffer *buffer, const char *text);
JYT_RT_INTERNAL void jyt_buffer_append_slice(JytBuffer *buffer, const char *text, size_t len);
JYT_RT_INTERNAL const char *jyt_shape_kind_name(JytValue value);
JYT_RT_INTERNAL int jyt_value_is_child_down(JytValue value);
#ifdef JYT_RUNTIME_TEST_HOOKS
JYT_RT_INTERNAL JytValue jyt_value_semantics_violation_perturb(JytValue value);
#endif
JYT_RT_INTERNAL JytValue jyt_json_get_key_borrowed(const JytValue *object, const char *key);
JYT_RT_INTERNAL JytValue jyt_json_get_borrowed(const JytValue *collection, const JytValue *key);
JYT_RT_INTERNAL int jyt_json_has_borrowed(const JytValue *collection, const JytValue *key);
JYT_RT_INTERNAL const char *jyt_type_name_borrowed(const JytValue *value);
JYT_RT_INTERNAL void jyt_rt_fail_arithmetic(const char *message);
JYT_RT_INTERNAL JytJsonObject *jyt_json_shaped_new(const char *const *keys, uint32_t count);
JYT_RT_INTERNAL JytValue jyt_io_target_value(const char *kind, JytValue a, JytValue b);
JYT_RT_INTERNAL char *jyt_llvm_value_to_string_cstr_raw(JytValue *value);
JYT_RT_INTERNAL double jyt_rt_value_to_f64(JytValue *value);
JYT_RT_INTERNAL long jyt_rt_json_get_index_i64(JytValue *collection, long index);
JYT_RT_INTERNAL long jyt_rt_index_read_index_i64(JytValue *collection, long index);
JYT_RT_INTERNAL double jyt_rt_index_read_index_f64(JytValue *collection, long index);
JYT_RT_INTERNAL double jyt_rt_json_get_index_f64(JytValue *collection, long index);
JYT_RT_INTERNAL JytValue jyt_callable_make(JytKind kind, const char *name, long arity, JytValue environment,
                                  const char *source, const char *source_path, long source_line);
JYT_RT_INTERNAL JytValue *jyt_rt_callable_invoke_owned_argv(JytValue *callable, JytValue **argv, long argc);
JYT_RT_INTERNAL void jyt_rt_non_callable_error(JytValue *value);
JYT_RT_INTERNAL int jyt_fixed_digit_push(unsigned long *value, unsigned long digit);
JYT_RT_INTERNAL int jyt_fixed_compose(unsigned long whole, unsigned long factor, unsigned long fraction, int negative, long *out);
JYT_RT_INTERNAL int jyt_cstr_fields_require(JytValue object,const char *const *fields,size_t count,const char *context);
JYT_RT_INTERNAL char *jyt_object_field_cstr_dup(JytValue object, const char *key);
JYT_RT_INTERNAL JytValue jyt_row_batch_materialize_hrb1(const uint8_t *buf, size_t len, char *error, size_t error_len);
JYT_RT_INTERNAL long jyt_object_field_int(JytValue object, const char *key, long fallback);
JYT_RT_INTERNAL int jyt_mkdir_p_cstr(const char *path);
/* jyt_io_kind_is_actor_governed is static inline above */
JYT_RT_INTERNAL JytValue jyt_io_handle_commit_transfer(JytValue value);
JYT_RT_INTERNAL void jyt_array_append_cstr_range(JytJsonArray *array, const char *start, size_t len);
JYT_RT_INTERNAL JytValue jyt_io_handle_value_take(JytIoHandle *handle);
JYT_RT_INTERNAL JytIoHandle *jyt_io_handle_new(JytIoKind kind, int fd, FILE *file, const char *label);
JYT_RT_INTERNAL JytValue jyt_io_error(const char *code, const char *message);
JYT_RT_INTERNAL ssize_t jyt_io_read_once(JytIoHandle *handle, unsigned char *buffer, size_t length);
JYT_RT_INTERNAL size_t jyt_io_unread(const JytIoHandle *handle);
JYT_RT_INTERNAL int jyt_io_tls_pending(JytIoHandle *handle);
JYT_RT_INTERNAL ssize_t jyt_io_write_once(JytIoHandle *handle, const unsigned char *buffer, size_t length);
JYT_RT_INTERNAL int jyt_io_bytes_view(const JytValue *value, const unsigned char **data, size_t *length, char **owned);
JYT_RT_INTERNAL JytIoHandle *jyt_io_kind_handle(JytValue value, JytIoKind kind, const char *operation);
JYT_RT_INTERNAL int jyt_socket_address(const char *host, long port, int socktype, int passive, struct sockaddr_storage *storage, socklen_t *length);
JYT_RT_INTERNAL JytValue *jyt_llvm_box_value(JytValue value);
JYT_RT_INTERNAL JytValue *jyt_llvm_box_int(int64_t value);
JYT_RT_INTERNAL JytValue jyt_runtime_take_boxed_value(JytValue *boxed, JytValue fallback);
JYT_RT_INTERNAL JytValue jyt_read_async(JytValue source, JytValue watcher);
JYT_RT_INTERNAL void jyt_secure_cleanse(void *data, size_t length);
JYT_RT_INTERNAL int jyt_tcp_connect_host_cstr(const char *host, const char *port, char *error, size_t error_len);
JYT_RT_INTERNAL int jyt_wait_fd_writable(int fd, long timeout_ms);
JYT_RT_INTERNAL int jyt_wait_fd_readable(int fd, long timeout_ms);
JYT_RT_INTERNAL int jyt_write_all_fd_cstr(int fd, const char *data, size_t len);
JYT_RT_INTERNAL int jyt_net_fd_from_value(JytValue value);
JYT_RT_INTERNAL void jyt_io_reactor_shutdown(void);
typedef struct {
  size_t small_pages_mapped;
  size_t small_pool_pages;
  size_t small_return_calls;
  int has_mimalloc;
  size_t mi_committed_bytes;
  size_t mi_reserved_bytes;
} JytAllocSelflog;

JYT_RT_INTERNAL void jyt_alloc_selflog_snapshot(JytAllocSelflog *out);
JYT_RT_INTERNAL void jyt_thread_idle_collect(void);
JYT_RT_INTERNAL void jyt_web_install_fatal_handlers(void);
JYT_RT_INTERNAL void *jyt_web_monitor_main(void *arg);
JYT_RT_INTERNAL JytValue jyt_web_borrow_key(JytValue object, const char *key);
JYT_RT_INTERNAL int jyt_socket_cloexec(int domain, int type, int protocol);
JYT_RT_INTERNAL int jyt_accept_cloexec(int listen_fd, struct sockaddr *addr, socklen_t *addr_len);
JYT_RT_INTERNAL void jyt_native_loader_shutdown(void);
JYT_RT_INTERNAL void jyt_message_cache_flush(void);
JYT_RT_INTERNAL void jyt_message_spill_flush(void);
JYT_RT_INTERNAL void jyt_actor_registry_shutdown(void);
JYT_RT_INTERNAL int jyt_actor_enqueue_by_pid(unsigned long pid, JytValue message);
JYT_RT_INTERNAL void jyt_link_propagate_exit(unsigned long pid, const char *reason);
JYT_RT_INTERNAL void jyt_actor_names_shutdown(void);
JYT_RT_INTERNAL void jyt_actor_link_monitor_shutdown(void);
JYT_RT_INTERNAL void jyt_actor_unref(JytActor *actor);
JYT_RT_INTERNAL void jyt_outbox_flush(void);
JYT_RT_INTERNAL int jyt_fiber_sleep(unsigned long long duration_ns);
JYT_RT_INTERNAL int jyt_fiber_wait_fd(int fd, int want_write, long timeout_ms);
JYT_RT_INTERNAL void jyt_netpoller_cancel_fd(int fd);
JYT_RT_INTERNAL int jyt_worker_handoff_before_blocking(void);
JYT_RT_INTERNAL void jyt_worker_before_blocking(void);
JYT_RT_INTERNAL void *jyt_worker_monitor_main(void *arg);
JYT_RT_INTERNAL size_t jyt_default_worker_count(void);
JYT_RT_INTERNAL void jyt_worker_pool_shutdown(void);
JYT_RT_INTERNAL void jyt_send_note_unrun(JytActor *actor, unsigned int count);
JYT_RT_INTERNAL void jyt_turn_flush_sends(void);
JYT_RT_INTERNAL void jyt_actor_enqueue_take(JytActor *actor, JytValue message);
JYT_RT_INTERNAL void jyt_actor_enqueue(JytActor *actor, JytValue message);
JYT_RT_INTERNAL long jyt_cost_ns(int which);
JYT_RT_INTERNAL void jyt_scheduler_env_init(void);
JYT_RT_INTERNAL void jyt_scheduler_report_if_enabled(void);
JYT_RT_INTERNAL int jyt_object_kind_is(JytValue object, const char *expected);
JYT_RT_INTERNAL JytValue jyt_actor_spawn_record_owned(const char *name, JytRecordActorStepFn step, size_t states, size_t parameters, JytValue *owned);
JYT_RT_INTERNAL JytValue jyt_actor_spawn_pooled_llvm_values_internal(const char *name, int model, void *step, size_t count, JytValue values[]);
JYT_RT_INTERNAL void jyt_actor_release_joined_payload(JytActor *actor);
JYT_RT_INTERNAL void jyt_actor_free_joined(JytActor *actor);
JYT_RT_INTERNAL JytValue jyt_current_actor_arg_clone(size_t index);
JYT_RT_INTERNAL void jyt_stateless_worker_scaler_shutdown(void);
JYT_RT_INTERNAL JytValue jyt_workers_enqueue_internal(JytValue descriptor, JytValue message,
                                             JytWorkerTaskCompletionFn completion,
                                             JytWorkerTaskCancelFn cancel,
                                             void *completion_context);
JYT_RT_INTERNAL void jyt_named_job_retry_shutdown(void);
JYT_RT_INTERNAL JytValue *jyt_rt_jobs_ensure_worker_value(const char *name, const char *worker_name, JytLlvmWorkerFn fn,
                                            long count, long min_workers, long max_workers,
                                            long latency_target_ns, long capacity, long retries,
                                            long result_capacity, long dead_letter_capacity,
                                            long backoff_ms, long max_backoff_ms,
                                            long idempotency_capacity,
                                            JytValue *journal_path_value, long journal_compact_after,
                                            const char *partition_name, JytLlvmWorkerFn partition_fn,
                                            long partition_count, long attempt_timeout_ns);
JYT_RT_INTERNAL long jyt_rt_constructor_int_option(JytValue *value, long minimum, const char *constructor, const char *option);
JYT_RT_INTERNAL void jyt_named_jobs_cleanup(void);
JYT_RT_INTERNAL void jyt_stateless_worker_pools_prepare_shutdown(void);
JYT_RT_INTERNAL void jyt_stateless_worker_pools_cleanup(void);
JYT_RT_INTERNAL void jyt_workers_jobs_reset_init_state(void);

/* Shared inline array & managed-int helpers */


/* An array whose header block was carved from a region (runtime REGIONS section) sets capacity's top bit. */
#define JYT_JSON_ARRAY_REGION_FLAG ((size_t)1 << (sizeof(size_t) * 8 - 1))
/* Values kept inline right after the header, in the same carved block (a region array literal or compact parsed
 * array), set the bit below it. It is a flag, not an address test: a separately malloc'd buffer can start exactly
 * where a 32-byte header ends, and taking it for inline storage leaked it and resized it by copying. */
#define JYT_JSON_ARRAY_INLINE_FLAG ((size_t)1 << (sizeof(size_t) * 8 - 2))
/* Three bits below INLINE_FLAG tag the element representation: EMPTY (0), I64 (1), F64 (2), BOXED (3), BOOL (4). */
#define JYT_JSON_ARRAY_REPR_SHIFT  (sizeof(size_t) * 8 - 5)
#define JYT_JSON_ARRAY_REPR_MASK   ((size_t)7 << JYT_JSON_ARRAY_REPR_SHIFT)
/* Grown element storage carved from the owning region slab (never free'd or realloc'd). */
#define JYT_JSON_ARRAY_STORAGE_REGION_FLAG ((size_t)1 << (sizeof(size_t) * 8 - 6))
#define JYT_JSON_ARRAY_META_MASK   (JYT_JSON_ARRAY_REGION_FLAG | JYT_JSON_ARRAY_INLINE_FLAG | JYT_JSON_ARRAY_REPR_MASK | JYT_JSON_ARRAY_STORAGE_REGION_FLAG)
#if SIZE_MAX == UINT64_MAX
_Static_assert(JYT_JSON_ARRAY_REPR_SHIFT == 59 &&
               JYT_ARRAY_REPR_I64 == 1 &&
               JYT_ARRAY_REPR_F64 == 2 &&
               JYT_ARRAY_REPR_BOOL == 4 &&
               JYT_ARRAY_REPR_RECORD == 5,
               "JytJsonArray capacity repr bits must fit 3-bit repr + 3 flags in 64-bit size_t");
#endif

static inline size_t jyt_json_array_capacity(const JytJsonArray *array) { return array->capacity & ~JYT_JSON_ARRAY_META_MASK; }
static inline int jyt_json_array_in_region(const JytJsonArray *array) { return (array->capacity & JYT_JSON_ARRAY_REGION_FLAG) != 0; }
static inline int jyt_json_array_values_inline(const JytJsonArray *array) { return (array->capacity & JYT_JSON_ARRAY_INLINE_FLAG) != 0; }
static inline int jyt_json_array_storage_in_region(const JytJsonArray *array) { return (array->capacity & JYT_JSON_ARRAY_STORAGE_REGION_FLAG) != 0; }
static inline JytArrayRepr jyt_json_array_repr(const JytJsonArray *array) {
  return (JytArrayRepr)((array->capacity & JYT_JSON_ARRAY_REPR_MASK) >> JYT_JSON_ARRAY_REPR_SHIFT);
}
static inline size_t jyt_json_array_repr_bits(JytArrayRepr repr) {
  return ((size_t)repr & (size_t)7) << JYT_JSON_ARRAY_REPR_SHIFT;
}
static inline size_t jyt_json_array_elem_size(JytArrayRepr repr) {
  if (repr == JYT_ARRAY_REPR_I64 || repr == JYT_ARRAY_REPR_F64) return sizeof(int64_t);
  if (repr == JYT_ARRAY_REPR_BOOL) return sizeof(uint8_t);
  return sizeof(JytValue);
}

static inline JytValue jyt_i64_to_value(int64_t v) {
#if LONG_MAX >= INT64_MAX
  return jyt_int((long)v);
#else
  if (v >= (int64_t)LONG_MIN && v <= (int64_t)LONG_MAX) return jyt_int((long)v);
  uint64_t mag = v < 0 ? 0ULL - (uint64_t)v : (uint64_t)v;
  return jyt_big_make(&mag, 1, v < 0);
#endif
}

static inline JytValue jyt_f64_to_value_unchecked(double d) {
  JytValue out;
  memset(&out, 0, sizeof(out));
  out.kind = JYT_FLOAT;
  out.as.float_value = d;
  return out;
}

static inline JytValue jyt_json_array_get_elem(const JytJsonArray *array, size_t index) {
  switch (jyt_json_array_repr(array)) {
  case JYT_ARRAY_REPR_I64:
    return jyt_i64_to_value(array->storage.i64_items[index]);
  case JYT_ARRAY_REPR_F64:
    return jyt_f64_to_value_unchecked(array->storage.f64_items[index]);
  case JYT_ARRAY_REPR_BOOL:
    return jyt_bool(array->storage.bool_items[index] != 0);
  case JYT_ARRAY_REPR_BOXED:
    return array->storage.items[index];
  case JYT_ARRAY_REPR_RECORD:
  case JYT_ARRAY_REPR_EMPTY:
  default:
    return jyt_nil();
  }
}

static inline JytValue jyt_json_array_clone_elem(const JytJsonArray *array, size_t index) {
  switch (jyt_json_array_repr(array)) {
  case JYT_ARRAY_REPR_I64:
    return jyt_i64_to_value(array->storage.i64_items[index]);
  case JYT_ARRAY_REPR_F64:
    return jyt_f64_to_value_unchecked(array->storage.f64_items[index]);
  case JYT_ARRAY_REPR_BOOL:
    return jyt_bool(array->storage.bool_items[index] != 0);
  case JYT_ARRAY_REPR_BOXED:
    return jyt_value_clone(array->storage.items[index]);
  case JYT_ARRAY_REPR_RECORD:
    return jyt_json_array_materialize_record_elem(array, index);
  case JYT_ARRAY_REPR_EMPTY:
  default:
    return jyt_nil();
  }
}

static inline JytValue jyt_json_array_borrow_elem(const JytJsonArray *array, size_t index, int *must_release) {
  if (__builtin_expect(jyt_json_array_repr(array) == JYT_ARRAY_REPR_RECORD, 0)) {
    *must_release = 1;
    return jyt_json_array_materialize_record_elem(array, index);
  }
  *must_release = 0;
  return jyt_json_array_get_elem(array, index);
}


#define JYT_MI_MIN (-(INT64_C(1) << 62))
#define JYT_MI_MAX ((INT64_C(1) << 62) - 1)

static inline int jyt_mi_is_inline(const JytValue *p) {
  return ((uintptr_t)p & 1u) != 0u;
}

static inline int64_t jyt_mi_decode_inline(const JytValue *p) {
  return ((int64_t)(uintptr_t)p) >> 1;
}

static inline JytValue *jyt_mi_encode_inline(int64_t v) {
  return (JytValue *)(uintptr_t)(((uint64_t)v << 1) | 1ULL);
}

static inline int jyt_i64_fits_mi(int64_t v) {
  return v >= JYT_MI_MIN && v <= JYT_MI_MAX;
}

static inline void jyt_slot_write_payload(JytValue *slot, JytValue v) {
  JytValue stored = jyt_value_for_storage(v);
  slot->kind = stored.kind;
  slot->as = stored.as;
}

static inline void jyt_slot_clear_nil(JytValue *slot) {
  slot->kind = JYT_NIL;
  slot->as.int_value = 0;
}

static inline JytValue *jyt_value_to_mi_consume(JytValue v) {
  if (v.kind == JYT_INT) {
    int64_t iv = (int64_t)v.as.int_value;
    if (jyt_i64_fits_mi(iv)) return jyt_mi_encode_inline(iv);
    return jyt_llvm_box_value(v);
  }
  return jyt_llvm_box_value(v);
}

static inline JytValue jyt_mi_peek_value(const JytValue *p) {
  if (jyt_mi_is_inline(p)) return jyt_i64_to_value(jyt_mi_decode_inline(p));
  return p ? *p : jyt_nil();
}

static inline JytValue jyt_mi_clone_value(const JytValue *p) {
  if (jyt_mi_is_inline(p)) return jyt_i64_to_value(jyt_mi_decode_inline(p));
  return p ? jyt_value_clone(*p) : jyt_nil();
}

static inline int jyt_mi_fits_i64(const JytValue *p, int64_t *out) {
  if (jyt_mi_is_inline(p)) {
    *out = jyt_mi_decode_inline(p);
    return 1;
  }
  if (!p) return 0;
  JytValue viewed = *p;
  if (viewed.kind == JYT_INT) {
    *out = (int64_t)viewed.as.int_value;
    return 1;
  }
#if LONG_MAX < INT64_MAX
  if (viewed.kind == JYT_BIGINT && viewed.as.bigint_value && viewed.as.bigint_value->size == 1) {
    uint64_t limb = viewed.as.bigint_value->limbs[0];
    if (!viewed.as.bigint_value->negative && limb <= (uint64_t)INT64_MAX) {
      *out = (int64_t)limb;
      return 1;
    }
    if (viewed.as.bigint_value->negative && limb <= (uint64_t)INT64_MAX + 1ULL) {
      *out = limb == (uint64_t)INT64_MAX + 1ULL ? INT64_MIN : -(int64_t)limb;
      return 1;
    }
  }
#endif
  return 0;
}

#define JYT_IMMORTAL_REFS32 ((uint32_t)1u << 30)
#define JYT_IMMORTAL_REFS_SZ ((size_t)1u << 30)
/* Sticky shared-atomic RC flag bit inside JytJsonArray::refs (strictly below JYT_IMMORTAL_REFS_SZ and JYT_SLAB_OWNED_BIAS). */
#define JYT_RC_SHARED_ATOMIC_BIT_SZ ((size_t)1u << 29)
_Static_assert(JYT_RC_SHARED_ATOMIC_BIT32 < JYT_IMMORTAL_REFS32,
               "JYT_RC_SHARED_ATOMIC_BIT32 must sit strictly below JYT_IMMORTAL_REFS32");
_Static_assert(JYT_RC_SHARED_ATOMIC_BIT_SZ < JYT_IMMORTAL_REFS_SZ,
               "JYT_RC_SHARED_ATOMIC_BIT_SZ must sit strictly below JYT_IMMORTAL_REFS_SZ");
_Static_assert(JYT_STR_SHARED_ATOMIC_BIT == JYT_RC_SHARED_ATOMIC_BIT_SZ,
               "JYT_STR_SHARED_ATOMIC_BIT must match JYT_RC_SHARED_ATOMIC_BIT_SZ");

JYT_RT_INTERNAL void jyt_value_prepare_global_share(JytValue *value);
JYT_RT_INTERNAL void jyt_mir_drain_const_aggregates(void);
JYT_RT_INTERNAL void jyt_callable_positional_range(JytValue callable, long *min_out, long *max_out);

static inline int jyt_box_is_sole(const JytValue *box) {
  return box && __atomic_load_n(&box->box_refs, __ATOMIC_ACQUIRE) == 0u;
}

typedef struct JytDistActorWireRef {
  const char *node_name;
  size_t node_name_len;
  const char *node_host;
  size_t node_host_len;
  long node_port;
  const char *node_incarnation;
  size_t node_incarnation_len;
  long remote_pid;
  const char *actor_name;
  size_t actor_name_len;
} JytDistActorWireRef;

JYT_RT_INTERNAL uint32_t jyt_crc32c_update(uint32_t crc, const unsigned char *data, size_t len);
JYT_RT_INTERNAL int jyt_dist_actor_export_wire_ref(JytActor *actor, JytDistActorWireRef *out,
                                                   char **owned_name, char **owned_host,
                                                   char **owned_inc, char **owned_actor_name);
JYT_RT_INTERNAL JytValue jyt_dist_actor_import_wire_ref(const JytDistActorWireRef *ref);

/* ============================================================================
 * Shared Runtime Macros, Types & Modular Subsystem Hooks (M3)
 * ============================================================================ */

#define JYT_STRING_MAX_BYTES ((size_t)UINT32_MAX)
#define JYT_STACK_RESERVE ((uintptr_t)64 * 1024)
#define JYT_SMALL_MAX_BYTES 1024u
#define JYT_VALUE_SEMANTICS_VIOLATION_SITES 23

JYT_RT_INTERNAL void *jyt_region_current_ptr(void);
JYT_RT_INTERNAL void jyt_unit_deadline_clear_current(void);
JYT_RT_COLD_NOINLINE JYT_RT_INTERNAL JytBuffer jyt_fail_at_message(JytValue message, const char *file, size_t file_length, long line, long column, const char *hint, size_t hint_length);

JYT_RT_COLD_NOINLINE _Noreturn JYT_RT_INTERNAL void jyt_rc_assert_fail(const char *kind, const char *site,
                                                                      const void *header, size_t observed,
                                                                      const char *expected);

#define JYT_RC_ASSERT_LIVE(kind, site, hdr)                                                                    \
  do {                                                                                                         \
    if (jyt_rc_assert_enabled && (hdr)) {                                                                      \
      size_t _obs = (size_t)__atomic_load_n(&(hdr)->refs, __ATOMIC_RELAXED);                                   \
      size_t _cnt = (_obs >= JYT_IMMORTAL_REFS_SZ) ? _obs : (_obs & ~JYT_RC_SHARED_ATOMIC_BIT_SZ);             \
      if (_cnt < 1) jyt_rc_assert_fail((kind), (site), (const void *)(hdr), _obs, "refs >= 1 (live header)");  \
    }                                                                                                          \
  } while (0)

#define JYT_RC_ASSERT_SOLE(kind, site, hdr)                                                                          \
  do {                                                                                                               \
    if (jyt_rc_assert_enabled && (hdr)) {                                                                            \
      size_t _obs = (size_t)__atomic_load_n(&(hdr)->refs, __ATOMIC_RELAXED);                                         \
      if (_obs != 1) jyt_rc_assert_fail((kind), (site), (const void *)(hdr), _obs, "refs == 1 (sole owner at free)");\
    }                                                                                                                \
  } while (0)

#ifdef JYT_RUNTIME_TEST_HOOKS
JYT_RT_INTERNAL JytValue jyt_value_semantics_violation_perturb(JytValue value);
#define JYT_VALUE_SEMANTICS_VIOLATION_SITE(slot)                                  \
  do {                                                                            \
    if (jyt_violate_value_semantics_enabled && (slot) &&                          \
        (slot)->box_refs < JYT_IMMORTAL_REFS32)                                   \
      jyt_box_store(slot, jyt_value_semantics_violation_perturb(*(slot)));        \
  } while (0)
#else
#define JYT_VALUE_SEMANTICS_VIOLATION_SITE(slot) ((void)(slot))
#endif

typedef struct {
  unsigned char data[64];
  size_t datalen;
  uint64_t bitlen;
  uint32_t state[8];
} JytSha256Ctx;

JYT_RT_INTERNAL JytJsonObject *jyt_json_shaped_new_uninit(const char *const *keys, uint32_t count);
JYT_RT_INTERNAL void jyt_json_object_set_take_range(JytJsonObject *object, const char *key, size_t length, JytValue value);
JYT_RT_INTERNAL void jyt_safepoint_stack_switch_for_fiber(void *fiber_stack, size_t stack_bytes);
JYT_RT_INTERNAL int jyt_format_double_shortest(char *out, size_t out_size, double value);
JYT_RT_INTERNAL int jyt_format_double_display(char *out, size_t out_size, double value);
JYT_RT_INTERNAL void jyt_write_text_to_stream(FILE *stream, const char *text, size_t length, int newline, pthread_mutex_t *mutex);
JYT_RT_INTERNAL int jyt_display_rendering_active(void);
JYT_RT_INTERNAL JytValue jyt_region_promote_value_suspended(JytValue value);
JYT_RT_INTERNAL void jyt_buffer_append_char(JytBuffer *buffer, char c);
JYT_RT_INTERNAL void jyt_buffer_append_json_string_range(JytBuffer *buffer, const char *text, size_t length);
JYT_RT_INTERNAL void jyt_buffer_append_json_string(JytBuffer *buffer, const char *text);

#if JYT_RT_IN_CORE
JYT_RT_GLOBAL int jyt_regions_ever_opened = 0;
JYT_RT_GLOBAL int jyt_zero_rc_ever_opened = 0;
JYT_RT_GLOBAL int jyt_region_stats_enabled = 0;
#else
JYT_RT_GLOBAL_DECL int jyt_regions_ever_opened;
JYT_RT_GLOBAL_DECL int jyt_zero_rc_ever_opened;
JYT_RT_GLOBAL_DECL int jyt_region_stats_enabled;
#endif

typedef void (*JytRtShutdownHookFn)(void);
JYT_RT_INTERNAL void jyt_rt_register_shutdown_hook(JytRtShutdownHookFn fn, int order);

typedef struct JytRtContainerOps {
  void (*release_object)(JytJsonObject *object);
  void (*release_array)(JytJsonArray *array);
  JytJsonObject *(*clone_object)(JytJsonObject *object);
  JytJsonArray *(*clone_array)(JytJsonArray *array);
  char *(*json_owned_text)(JytValue value);
  JytValue (*allocations_value)(void);
  JytValue (*promote_region_value)(JytValue value);
  void (*prepare_global_share)(JytValue *value);
} JytRtContainerOps;

typedef struct JytRtBigIntOps {
  void (*retain)(JytBigInt *value);
  void (*release)(JytBigInt *value);
  char *(*to_decimal)(const JytBigInt *value);
} JytRtBigIntOps;

typedef struct JytRtActorOps {
  void (*unref)(JytActor *actor);
  JytValue (*actor_value)(JytActor *actor);
  const char *(*actor_name)(JytActor *actor);
  void (*fiber_preempt_yield)(void);
  int (*dist_export_wire_ref)(JytActor *actor, JytDistActorWireRef *out,
                              char **owned_name, char **owned_host,
                              char **owned_inc, char **owned_actor_name);
  JytValue (*dist_import_wire_ref)(const JytDistActorWireRef *ref);
  void (*jobs_mark_system_hidden)(JytValue desc);
  void (*netpoller_cancel_fd)(int fd);
} JytRtActorOps;

typedef struct JytRtSecretOps {
  void (*retain)(JytSecret *secret);
  void (*release)(JytSecret *secret);
  int (*equal)(JytValue left, JytValue right);
} JytRtSecretOps;

typedef struct JytRtTensorOps {
  void (*retain)(JytTensor *tensor);
  void (*release)(JytTensor *tensor);
  int (*equal)(JytValue left, JytValue right);
  char *(*to_cstr)(JytTensor *tensor);
  void (*append_json)(JytBuffer *buffer, JytTensor *tensor, int canonical);
} JytRtTensorOps;

typedef struct JytRtNativeHandleOps {
  void (*retain)(JytNativeHandleBox *handle);
  void (*release)(JytNativeHandleBox *handle);
  int (*equal)(JytValue left, JytValue right);
  char *(*to_cstr)(JytNativeHandleBox *handle);
} JytRtNativeHandleOps;

typedef struct JytRtOptProfileOps {
  void (*attach_sketch)(void *pool);
  void (*detach_sketch)(void *pool);
  void (*note_box_sample_slow)(JytOptThreadSketch *sk, int64_t *countdown_ptr, uintptr_t caller_pc);
} JytRtOptProfileOps;

typedef JytValue (*JytRtIoHandleCrossActorFn)(JytValue value);
JYT_RT_INTERNAL JytActor *jyt_current_pooled_record_actor(void);

JYT_RT_INTERNAL void *jyt_box_pool_current_opaque(int create);
JYT_RT_INTERNAL int jyt_box_pool_is_ended_opaque(const void *pool);
JYT_RT_INTERNAL JytOptThreadSketch **jyt_box_pool_opt_sketch_slot(void *pool);
JYT_RT_INTERNAL int64_t *jyt_box_pool_countdown_slot(void *pool);

#if JYT_RT_IN_CORE
JYT_RT_GLOBAL const JytRtContainerOps *jyt_rt_container_ops = NULL;
JYT_RT_GLOBAL const JytRtBigIntOps *jyt_rt_bigint_ops = NULL;
JYT_RT_GLOBAL const JytRtActorOps *jyt_rt_actor_ops = NULL;
JYT_RT_GLOBAL const JytRtSecretOps *jyt_rt_secret_ops = NULL;
JYT_RT_GLOBAL const JytRtTensorOps *jyt_rt_tensor_ops = NULL;
JYT_RT_GLOBAL const JytRtNativeHandleOps *jyt_rt_native_handle_ops = NULL;
JYT_RT_GLOBAL const JytRtOptProfileOps *jyt_rt_opt_profile_ops = NULL;
JYT_RT_GLOBAL JytRtIoHandleCrossActorFn jyt_rt_io_handle_cross_actor_fn = NULL;
#else
JYT_RT_GLOBAL_DECL const JytRtContainerOps *jyt_rt_container_ops;
JYT_RT_GLOBAL_DECL const JytRtBigIntOps *jyt_rt_bigint_ops;
JYT_RT_GLOBAL_DECL const JytRtActorOps *jyt_rt_actor_ops;
JYT_RT_GLOBAL_DECL const JytRtSecretOps *jyt_rt_secret_ops;
JYT_RT_GLOBAL_DECL const JytRtTensorOps *jyt_rt_tensor_ops;
JYT_RT_GLOBAL_DECL const JytRtNativeHandleOps *jyt_rt_native_handle_ops;
JYT_RT_GLOBAL_DECL const JytRtOptProfileOps *jyt_rt_opt_profile_ops;
JYT_RT_GLOBAL_DECL JytRtIoHandleCrossActorFn jyt_rt_io_handle_cross_actor_fn;
#endif

#endif /* JYT_RT_INTERNAL_H */
