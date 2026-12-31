// SPDX-License-Identifier: Apache-2.0
#ifndef HEY_RT_INTERNAL_H
#define HEY_RT_INTERNAL_H

#ifdef HEY_RT_BUNDLE_TU
#if defined(__GNUC__) || defined(__clang__)
#define HEY_RT_INTERNAL static __attribute__((unused))
#else
#define HEY_RT_INTERNAL static
#endif
#define HEY_RT_GLOBAL static
#define HEY_RT_GLOBAL_DECL static
#define HEY_RT_IN_CORE 1
#define HEY_RT_IN_CONTAINERS 1
#define HEY_RT_IN_BIGINT 1
#define HEY_RT_IN_IO_FS_PROC 1
#define HEY_RT_IN_ACTORS_JOBS 1
#define HEY_RT_IN_NET_WEB 1
#define HEY_RT_IN_TLS_CRYPTO 1
#define HEY_RT_IN_TENSOR 1
#else
#define HEY_RT_INTERNAL
#define HEY_RT_GLOBAL
#define HEY_RT_GLOBAL_DECL extern
#ifdef HEY_RT_MEMBER_CORE
#define HEY_RT_IN_CORE 1
#else
#define HEY_RT_IN_CORE 0
#endif
#ifdef HEY_RT_MEMBER_CONTAINERS
#define HEY_RT_IN_CONTAINERS 1
#else
#define HEY_RT_IN_CONTAINERS 0
#endif
#ifdef HEY_RT_MEMBER_BIGINT
#define HEY_RT_IN_BIGINT 1
#else
#define HEY_RT_IN_BIGINT 0
#endif
#ifdef HEY_RT_MEMBER_IO_FS_PROC
#define HEY_RT_IN_IO_FS_PROC 1
#else
#define HEY_RT_IN_IO_FS_PROC 0
#endif
#ifdef HEY_RT_MEMBER_ACTORS_JOBS
#define HEY_RT_IN_ACTORS_JOBS 1
#else
#define HEY_RT_IN_ACTORS_JOBS 0
#endif
#ifdef HEY_RT_MEMBER_NET_WEB
#define HEY_RT_IN_NET_WEB 1
#else
#define HEY_RT_IN_NET_WEB 0
#endif
#ifdef HEY_RT_MEMBER_TLS_CRYPTO
#define HEY_RT_IN_TLS_CRYPTO 1
#else
#define HEY_RT_IN_TLS_CRYPTO 0
#endif
#ifdef HEY_RT_MEMBER_TENSOR
#define HEY_RT_IN_TENSOR 1
#else
#define HEY_RT_IN_TENSOR 0
#endif
#endif

#if defined(__GNUC__) || defined(__clang__)
#define HEY_RT_INTERNAL_HELPER static __attribute__((unused))
#define HEY_RT_COLD_NOINLINE __attribute__((cold, noinline))
#else
#define HEY_RT_INTERNAL_HELPER static
#define HEY_RT_COLD_NOINLINE
#endif

#if defined(__clang__)
#define HEY_ALWAYS_INLINE __attribute__((always_inline))
#else
#define HEY_ALWAYS_INLINE
#endif

typedef struct HeyValue (*HeyWorkerContextFn)(struct HeyValue message, void *context);
typedef void (*HeyWorkerContextFreeFn)(void *context);

#define HEY_STOP_CHILD_DOWN 1
#define HEY_STOP_ACTOR_INIT 2
#define HEY_F_CLONE(v) ((v) ? hey_value_clone(*(v)) : hey_nil())

#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE 1
#endif
/* glibc counterpart to _DARWIN_C_SOURCE: without it sigaltstack/SA_ONSTACK vanish under -std=c11 and hey_web_install_fatal_handlers fails to compile. */
#if defined(__linux__) && !defined(_DEFAULT_SOURCE)
#define _DEFAULT_SOURCE 1
#endif
#define _POSIX_C_SOURCE 200809L

#include "hey_runtime.h"
#include "hey_str.h"
#include "hey_runtime_internal.h"
#include "hey_native_abi.h"
#include "hey_abi_assert.h"


#include <ctype.h>
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static inline const char *hey_getenv_canon(const char *heyon_name, const char *hey_name, const char *alt_name) {
  const char *v = heyon_name ? getenv(heyon_name) : NULL;
  if (v && v[0] != '\0') return v;
  v = hey_name ? getenv(hey_name) : NULL;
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
#include "hey_windows_platform.h"
#include "hey_windows_iocp.h"
#if !defined(HEY_RUNTIME_NO_TLS_CLIENT) && !defined(HEY_RUNTIME_PLATFORM_TLS)
#define HEY_RUNTIME_PLATFORM_TLS 1
#endif
#if !defined(HEY_RUNTIME_NO_OPENSSL)
#define HEY_RUNTIME_NO_OPENSSL 1
#endif
#if !defined(HEY_RUNTIME_NO_TLS_SERVER)
#define HEY_RUNTIME_NO_TLS_SERVER 1
#endif
#if !defined(HEY_RUNTIME_NO_AEAD)
#define HEY_RUNTIME_NO_AEAD 1
#endif
#if !defined(HEY_RUNTIME_NO_PASSWORD_KDF)
#define HEY_RUNTIME_NO_PASSWORD_KDF 1
#endif
#include "hey_windows_schannel.h"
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
#if HEY_RT_IN_CONTAINERS
#include "hey_opt_sketch.h"
#else
typedef struct HeyOptThreadSketch HeyOptThreadSketch;
#endif

/* tvOS/watchOS make spawn/exec/fork/system and sigaltstack calls COMPILE errors; both guards derive from TargetConditionals so a missing -D fails closed. */
#if defined(__APPLE__) && \
    ((defined(TARGET_OS_TV) && TARGET_OS_TV) || \
     (defined(TARGET_OS_WATCH) && TARGET_OS_WATCH))
#if !defined(HEY_RUNTIME_NO_PROCESS_SPAWN)
#define HEY_RUNTIME_NO_PROCESS_SPAWN 1
#endif
#if !defined(HEY_RUNTIME_NO_SIGALTSTACK)
#define HEY_RUNTIME_NO_SIGALTSTACK 1
#endif
/* TLS SERVER IS A PLATFORM CAPABILITY, NOT AN UNCONDITIONAL RUNTIME FEATURE.
 *
 * hey_runtime_bundle.c compiles to ONE object, and a linker takes an object whole: every external symbol it
 * references must resolve even when the code referencing them is unreachable. So a TLS-server
 * implementation sitting unused in this file made OpenSSL's server API a MANDATORY native dependency
 * of every Hey program on every target -- including an Apple TV quiz app that never opens a socket.
 * That is how 1bef2febf (TLS server-side accept) stopped a downstream app from linking: it added
 * twelve undefined symbols (BIO_*, EVP_PKEY_free, PEM_read_bio_*, the SSL_CTX_use_* server setters,
 * SSL_CTX_check_private_key, SSL_accept, TLS_server_method) that no tvOS program can satisfy.
 *
 * WHY NOT STUB THEM. The tvOS lane already carries a hand-written bank of abort()ing fake OpenSSL
 * symbols (hey_ios_tv/tools/hey_tvos_link_stubs.c) whose own header calls regenerating it a
 * "standing maintenance tax". Growing that bank is the wrong direction and it is a SECURITY
 * direction: it makes "a binary containing TLS code that cannot do TLS" a linkable, shippable state,
 * maintained by hand, one careless edit from a silent no-op. X509_V_OK is 0, so a stub that returned
 * a value instead of aborting would report certificate verification as PASSED. Do not stub crypto.
 * Exclude the capability, so there is no TLS-server code in the binary to reach or to degrade.
 *
 * Derived from TargetConditionals like the two guards above, so a missing -D fails closed. */
#if !defined(HEY_RUNTIME_NO_TLS_SERVER)
#define HEY_RUNTIME_NO_TLS_SERVER 1
#endif
#if !defined(HEY_RUNTIME_NO_AEAD)
#define HEY_RUNTIME_NO_AEAD 1
#endif
#if !defined(HEY_RUNTIME_NO_PASSWORD_KDF)
#define HEY_RUNTIME_NO_PASSWORD_KDF 1
#endif
#endif /* tvOS/watchOS */

/* Apple mobile/embedded targets (iOS, iPadOS, tvOS, watchOS, visionOS) have no OpenSSL in the SDK;
 * wire TLS client directly to Apple's native Network.framework + Security.framework unless the caller
 * explicitly disables TLS client via -DHEY_RUNTIME_NO_TLS_CLIENT=1. */
#if defined(__APPLE__) && defined(TARGET_OS_IPHONE) && TARGET_OS_IPHONE
#if !defined(HEY_RUNTIME_NO_TLS_SERVER)
#define HEY_RUNTIME_NO_TLS_SERVER 1
#endif
#if !defined(HEY_RUNTIME_NO_AEAD)
#define HEY_RUNTIME_NO_AEAD 1
#endif
#if !defined(HEY_RUNTIME_NO_PASSWORD_KDF)
#define HEY_RUNTIME_NO_PASSWORD_KDF 1
#endif
#if !defined(HEY_RUNTIME_NO_TLS_CLIENT) && !defined(HEY_RUNTIME_APPLE_NW_TLS)
#define HEY_RUNTIME_APPLE_NW_TLS 1
#endif
#if !defined(HEY_RUNTIME_NO_OPENSSL)
#define HEY_RUNTIME_NO_OPENSSL 1
#endif
#endif

/* Desktop macOS: enable native Apple Network.framework TLS 1.2/1.3 client alongside Apple
 * CommonCrypto so macOS never requires Homebrew OpenSSL for client TLS or core crypto.
 * If OpenSSL 3 headers are absent at compile time (or HEY_RUNTIME_NO_OPENSSL is set), exclude
 * OpenSSL-only server/AEAD/scrypt features cleanly; if OpenSSL headers ARE present, both backends
 * are compiled and OpenSSL remains dlopen-on-first-use with automatic Network.framework fallback. */
#if defined(__APPLE__) && (!defined(TARGET_OS_IPHONE) || !TARGET_OS_IPHONE)
#if !defined(HEY_RUNTIME_NO_TLS_CLIENT) && !defined(HEY_RUNTIME_APPLE_NW_TLS)
#define HEY_RUNTIME_APPLE_NW_TLS 1
#endif
#if !defined(HEY_RUNTIME_NO_OPENSSL) && defined(__has_include)
#if !__has_include(<openssl/ssl.h>)
#define HEY_RUNTIME_NO_OPENSSL 1
#endif
#endif
#if defined(HEY_RUNTIME_NO_OPENSSL)
#if !defined(HEY_RUNTIME_NO_TLS_SERVER)
#define HEY_RUNTIME_NO_TLS_SERVER 1
#endif
#if !defined(HEY_RUNTIME_NO_AEAD)
#define HEY_RUNTIME_NO_AEAD 1
#endif
#if !defined(HEY_RUNTIME_NO_PASSWORD_KDF)
#define HEY_RUNTIME_NO_PASSWORD_KDF 1
#endif
#endif
#endif

/* PLATFORM CRYPTO IS A SMALL, TARGET-NEUTRAL SEAM. SHA-256 is implemented in-tree for every
 * target. A platform only supplies secure random bytes and constant-time compare. Apple wires those
 * to CommonCrypto/libSystem; other targets may provide HEY_RUNTIME_PLATFORM_CRYPTO_HEADER without
 * claiming to be Apple. PBKDF2 is target-neutral and uses the same in-tree SHA-256. */
#if defined(__APPLE__)
#if !defined(HEY_RUNTIME_PLATFORM_CRYPTO)
#define HEY_RUNTIME_PLATFORM_CRYPTO 1
#endif
#if !defined(HEY_RUNTIME_APPLE_CRYPTO)
#define HEY_RUNTIME_APPLE_CRYPTO 1
#endif
#endif

/* Target-neutral platform TLS client seam (for Android Conscrypt/SSLSocket, Windows Schannel, or
 * custom embedded TLS without OpenSSL). */
#if defined(HEY_RUNTIME_PLATFORM_TLS) && defined(HEY_RUNTIME_PLATFORM_TLS_HEADER)
#include HEY_RUNTIME_PLATFORM_TLS_HEADER
#endif

/* DERIVED, never set by hand. A target that can neither connect nor accept TLS cannot own a
 * HEY_IO_TLS handle, so the TLS arms inside ordinary I/O (hey_io_read_once / hey_io_write_once /
 * the reactor's readiness probe / handle teardown) are unreachable BY CONSTRUCTION. */
#if defined(HEY_RUNTIME_NO_TLS_CLIENT) && defined(HEY_RUNTIME_NO_TLS_SERVER)
#define HEY_RUNTIME_NO_TLS_HANDLE 1
#endif

/* DERIVED. OpenSSL is included only if some capability still needs it. When every consumer is either
 * excluded or served by a real platform implementation, the headers are not reached at all -- which
 * is how host-header contamination is removed at the root instead of being redirected with a -I. */
#if (defined(HEY_RUNTIME_NO_TLS_HANDLE) || \
     (defined(HEY_RUNTIME_NO_TLS_SERVER) && (defined(HEY_RUNTIME_APPLE_NW_TLS) || defined(HEY_RUNTIME_PLATFORM_TLS)))) && \
    defined(HEY_RUNTIME_NO_AEAD) && defined(HEY_RUNTIME_NO_PASSWORD_KDF) && defined(HEY_RUNTIME_PLATFORM_CRYPTO)
#if !defined(HEY_RUNTIME_NO_OPENSSL)
#define HEY_RUNTIME_NO_OPENSSL 1
#endif
#endif

#if HEY_RT_IN_TLS_CRYPTO
#if defined(HEY_RUNTIME_APPLE_NW_TLS) && !defined(HEY_RUNTIME_NO_TLS_CLIENT)
#include <Network/Network.h>
#include <Security/Security.h>
#include <CoreFoundation/CoreFoundation.h>
#include <dispatch/dispatch.h>
#endif

#if !defined(HEY_RUNTIME_NO_OPENSSL)
#if defined(__linux__) || defined(HEY_RUNTIME_FORCE_CLEAN_ROOM_OPENSSL_ABI)
#define HEY_OPENSSL_CLEAN_ROOM_ABI 1
#include "hey_openssl_abi.h"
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
#define HEY_OPENSSL_CLEAN_ROOM_ABI 1
#include "hey_openssl_abi.h"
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
#endif /* HEY_RT_IN_TLS_CRYPTO */

#if HEY_RT_IN_TLS_CRYPTO && !defined(HEY_RUNTIME_NO_OPENSSL)
/* OPENSSL IS LOADED ON FIRST USE, NOT AT PROGRAM START.
 *
 * Every program that uses the runtime used to load libssl and libcrypto and run libcrypto's initialiser before
 * main, though most never open TLS. Dead-stripping the TLS code
 * does not help on Mach-O, where both linkers keep a library that any input object references, even from code
 * they removed. So the runtime references no OpenSSL symbol at all: each call below goes through
 * hey_openssl_table, which dlopens the two libraries the first time TLS or crypto runs. They are found through
 * the app's run path (the OpenSSL prefix, or the distribution's lib/hey/native), then the system search. On Linux
 * no libssl-dev headers or -lssl/-lcrypto link flags are needed: hey_openssl_abi.h supplies the clean-room ABI
 * and dlopen probes libssl.so.3/libcrypto.so.3 (falling back to libssl.so.1.1/libcrypto.so.1.1). If they
 * cannot be loaded, Tls.available? answers false and
 * a TLS or crypto operation fails with a message naming the library -- it never degrades to plaintext. */
#if defined(HEY_OPENSSL_CLEAN_ROOM_ABI) || OPENSSL_VERSION_NUMBER >= 0x30200000L
#define HEY_OPENSSL_HAS_KDF_TABLE 1
#define HEY_OPENSSL_KDF_SYMBOLS(X) \
  X(EVP_KDF_CTX_free) X(EVP_KDF_CTX_new) X(EVP_KDF_derive) X(EVP_KDF_fetch) X(EVP_KDF_free) \
  X(OSSL_PARAM_construct_end) X(OSSL_PARAM_construct_octet_string) X(OSSL_PARAM_construct_uint32)
#else
#define HEY_OPENSSL_HAS_KDF_TABLE 0
#define HEY_OPENSSL_KDF_SYMBOLS(X)
#endif
#define HEY_OPENSSL_SYMBOLS(X) \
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

#ifndef TLS1_3_VERSION
#define TLS1_3_VERSION 0x0304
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

typedef struct HeyOpenSslTable {
#define HEY_OPENSSL_FIELD(name) __typeof__(&name) name;
  HEY_OPENSSL_SYMBOLS(HEY_OPENSSL_FIELD)
  HEY_OPENSSL_KDF_SYMBOLS(HEY_OPENSSL_FIELD)
#undef HEY_OPENSSL_FIELD
  /* Optional OpenSSL 3.x / 3.5+ introspection symbols (softly resolved; NULL if absent). */
  const char *(*SSL_get_version)(const SSL *s);
  const SSL_CIPHER *(*SSL_get_current_cipher)(const SSL *s);
  const char *(*SSL_CIPHER_get_name)(const SSL_CIPHER *c);
  const char *(*SSL_group_to_name)(SSL *s, int id);
  const char *(*SSL_get0_group_name)(SSL *s);
  X509 *(*SSL_get1_peer_certificate)(const SSL *s);
  struct stack_st_X509 *(*SSL_get_peer_cert_chain)(const SSL *s);
  int (*SSL_session_reused)(const SSL *s);
  int (*SSL_is_server)(const SSL *s);
  int (*OPENSSL_sk_num)(const OPENSSL_STACK *st);
  void *(*OPENSSL_sk_value)(const OPENSSL_STACK *st, int i);
  X509_NAME *(*X509_get_subject_name)(const X509 *a);
  char *(*X509_NAME_oneline)(const X509_NAME *a, char *buf, int size);
  const char *(*OBJ_nid2sn)(int n);
  void (*CRYPTO_free)(void *ptr, const char *file, int line);
} HeyOpenSslTable;

static HeyOpenSslTable hey_openssl_loaded;
static int hey_openssl_ready;
static int hey_openssl_kdf_ready;
static char hey_openssl_load_error[512];
static pthread_once_t hey_openssl_once = PTHREAD_ONCE_INIT;

#if defined(HEY_OPENSSL_CLEAN_ROOM_ABI)
#define HEY_OPENSSL_SONAME_VERSION "3"
#elif defined(OPENSSL_VERSION_MAJOR) && OPENSSL_VERSION_MAJOR >= 3
#define HEY_OPENSSL_SONAME_VERSION HEY_OPENSSL_STRINGIFY(OPENSSL_VERSION_MAJOR)
#else
#define HEY_OPENSSL_SONAME_VERSION "1.1"
#endif
#define HEY_OPENSSL_STRINGIFY_INNER(x) #x
#define HEY_OPENSSL_STRINGIFY(x) HEY_OPENSSL_STRINGIFY_INNER(x)

#if defined(__APPLE__)
HEY_RT_INTERNAL_HELPER void *hey_openssl_open(const char *library) {
  char name[256];
  char path[1024];
  snprintf(name, sizeof(name), "lib%s." HEY_OPENSSL_SONAME_VERSION ".dylib", library);
  const char *env_dir = hey_getenv_canon("HEYON_OPENSSL_LIB_DIR", "HEY_OPENSSL_LIB_DIR", "HEY_OPENSSL_LIB_DIR");
  if (env_dir && env_dir[0] != '\0') {
    snprintf(path, sizeof(path), "%s/%s", env_dir, name);
    void *env_handle = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    if (env_handle) return env_handle;
  }
  const char *env_prefix = hey_getenv_canon("HEYON_OPENSSL_PREFIX", "HEY_OPENSSL_PREFIX", "HEY_OPENSSL_PREFIX");
  if (env_prefix && env_prefix[0] != '\0' && strcmp(env_prefix, "none") != 0) {
    snprintf(path, sizeof(path), "%s/lib/%s", env_prefix, name);
    void *pfx_handle = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    if (pfx_handle) return pfx_handle;
  }
  snprintf(path, sizeof(path), "@rpath/%s", name);
  void *handle = dlopen(path, RTLD_NOW | RTLD_LOCAL);
  if (handle) return handle;
  /* Prefer Homebrew OpenSSL 3.5+ before bare library lookup so older conda/system OpenSSL does not shadow it. */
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
  void *found = dlopen(name, RTLD_NOW | RTLD_LOCAL);
  if (found) return found;
  const char *reason = dlerror();
  snprintf(hey_openssl_load_error, sizeof(hey_openssl_load_error), "could not load OpenSSL %s: %s", name, reason ? reason : "not found");
  return NULL;
}
#else
static int hey_openssl_open_pair(void **crypto_out, void **ssl_out) {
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
  snprintf(hey_openssl_load_error, sizeof(hey_openssl_load_error),
           "could not load matching OpenSSL pair libssl.so.3/libcrypto.so.3 (or 1.1): %s",
           reason ? reason : "not found");
  return 0;
}
#endif

HEY_RT_INTERNAL_HELPER void hey_openssl_load(void) {
  void *crypto = NULL;
  void *ssl = NULL;
#ifdef __APPLE__
  crypto = hey_openssl_open("crypto");
  ssl = crypto ? hey_openssl_open("ssl") : NULL;
  if (!ssl) {
    if (crypto) dlclose(crypto);
    return;
  }
#else
  if (!hey_openssl_open_pair(&crypto, &ssl)) return;
#endif
#define HEY_OPENSSL_RESOLVE(symbol) \
  hey_openssl_loaded.symbol = (__typeof__(&symbol))dlsym(ssl, #symbol); \
  if (!hey_openssl_loaded.symbol) hey_openssl_loaded.symbol = (__typeof__(&symbol))dlsym(crypto, #symbol); \
  if (!hey_openssl_loaded.symbol) { \
    snprintf(hey_openssl_load_error, sizeof(hey_openssl_load_error), "OpenSSL has no %s", #symbol); \
    dlclose(ssl); \
    dlclose(crypto); \
    return; \
  }
  HEY_OPENSSL_SYMBOLS(HEY_OPENSSL_RESOLVE)
#undef HEY_OPENSSL_RESOLVE
#if HEY_OPENSSL_HAS_KDF_TABLE
  int all_kdf = 1;
#define HEY_OPENSSL_RESOLVE_OPT(symbol) \
  hey_openssl_loaded.symbol = (__typeof__(&symbol))dlsym(crypto, #symbol); \
  if (!hey_openssl_loaded.symbol) hey_openssl_loaded.symbol = (__typeof__(&symbol))dlsym(ssl, #symbol); \
  if (!hey_openssl_loaded.symbol) all_kdf = 0;
  HEY_OPENSSL_KDF_SYMBOLS(HEY_OPENSSL_RESOLVE_OPT)
#undef HEY_OPENSSL_RESOLVE_OPT
  hey_openssl_kdf_ready = all_kdf;
#else
  hey_openssl_kdf_ready = 0;
#endif
  /* Soft-resolve optional OpenSSL 3.x / 3.5+ introspection symbols; never fail load if absent. */
#define HEY_OPENSSL_RESOLVE_SOFT(field, primary, fallback_sym) \
  do { \
    void *p = dlsym(ssl, (primary)); \
    if (!p) p = dlsym(crypto, (primary)); \
    if (!p && (fallback_sym)) { \
      p = dlsym(ssl, (fallback_sym)); \
      if (!p) p = dlsym(crypto, (fallback_sym)); \
    } \
    hey_openssl_loaded.field = (__typeof__(hey_openssl_loaded.field))p; \
  } while (0)
  HEY_OPENSSL_RESOLVE_SOFT(SSL_get_version, "SSL_get_version", NULL);
  HEY_OPENSSL_RESOLVE_SOFT(SSL_get_current_cipher, "SSL_get_current_cipher", NULL);
  HEY_OPENSSL_RESOLVE_SOFT(SSL_CIPHER_get_name, "SSL_CIPHER_get_name", NULL);
  HEY_OPENSSL_RESOLVE_SOFT(SSL_group_to_name, "SSL_group_to_name", NULL);
  HEY_OPENSSL_RESOLVE_SOFT(SSL_get0_group_name, "SSL_get0_group_name", NULL);
  HEY_OPENSSL_RESOLVE_SOFT(SSL_get1_peer_certificate, "SSL_get1_peer_certificate", "SSL_get_peer_certificate");
  HEY_OPENSSL_RESOLVE_SOFT(SSL_get_peer_cert_chain, "SSL_get_peer_cert_chain", NULL);
  HEY_OPENSSL_RESOLVE_SOFT(SSL_session_reused, "SSL_session_reused", NULL);
  HEY_OPENSSL_RESOLVE_SOFT(SSL_is_server, "SSL_is_server", NULL);
  HEY_OPENSSL_RESOLVE_SOFT(OPENSSL_sk_num, "OPENSSL_sk_num", "sk_num");
  HEY_OPENSSL_RESOLVE_SOFT(OPENSSL_sk_value, "OPENSSL_sk_value", "sk_value");
  HEY_OPENSSL_RESOLVE_SOFT(X509_get_subject_name, "X509_get_subject_name", NULL);
  HEY_OPENSSL_RESOLVE_SOFT(X509_NAME_oneline, "X509_NAME_oneline", NULL);
  HEY_OPENSSL_RESOLVE_SOFT(OBJ_nid2sn, "OBJ_nid2sn", NULL);
  HEY_OPENSSL_RESOLVE_SOFT(CRYPTO_free, "CRYPTO_free", NULL);
#undef HEY_OPENSSL_RESOLVE_SOFT
  hey_openssl_ready = 1;
}

static int hey_openssl_available(void) {
  pthread_once(&hey_openssl_once, hey_openssl_load);
  return hey_openssl_ready;
}

HEY_RT_INTERNAL_HELPER int hey_openssl_kdf_available(void) {
  return hey_openssl_available() && hey_openssl_kdf_ready;
}

static const HeyOpenSslTable *hey_openssl_table(void) {
  if (!hey_openssl_available()) hey_fail(hey_string(hey_openssl_load_error));
  return &hey_openssl_loaded;
}

/* From here on every OpenSSL name is a call through the loaded table. */
#define BIO_free (hey_openssl_table()->BIO_free)
#define BIO_new_mem_buf (hey_openssl_table()->BIO_new_mem_buf)
#define CRYPTO_memcmp (hey_openssl_table()->CRYPTO_memcmp)
#define d2i_X509_fp (hey_openssl_table()->d2i_X509_fp)
#define ERR_clear_error (hey_openssl_table()->ERR_clear_error)
#define ERR_error_string_n (hey_openssl_table()->ERR_error_string_n)
#define ERR_peek_last_error (hey_openssl_table()->ERR_peek_last_error)
#define EVP_aes_256_gcm (hey_openssl_table()->EVP_aes_256_gcm)
#define EVP_CIPHER_CTX_ctrl (hey_openssl_table()->EVP_CIPHER_CTX_ctrl)
#define EVP_CIPHER_CTX_free (hey_openssl_table()->EVP_CIPHER_CTX_free)
#define EVP_CIPHER_CTX_new (hey_openssl_table()->EVP_CIPHER_CTX_new)
#define EVP_DecryptFinal_ex (hey_openssl_table()->EVP_DecryptFinal_ex)
#define EVP_DecryptInit_ex (hey_openssl_table()->EVP_DecryptInit_ex)
#define EVP_DecryptUpdate (hey_openssl_table()->EVP_DecryptUpdate)
#define EVP_EncryptFinal_ex (hey_openssl_table()->EVP_EncryptFinal_ex)
#define EVP_EncryptInit_ex (hey_openssl_table()->EVP_EncryptInit_ex)
#define EVP_EncryptUpdate (hey_openssl_table()->EVP_EncryptUpdate)
#define EVP_PBE_scrypt (hey_openssl_table()->EVP_PBE_scrypt)
#define EVP_PKEY_free (hey_openssl_table()->EVP_PKEY_free)
#define OpenSSL_version (hey_openssl_table()->OpenSSL_version)
#define PEM_read_bio_PrivateKey (hey_openssl_table()->PEM_read_bio_PrivateKey)
#define PEM_read_bio_X509 (hey_openssl_table()->PEM_read_bio_X509)
#define RAND_bytes (hey_openssl_table()->RAND_bytes)
#define SSL_accept (hey_openssl_table()->SSL_accept)
#define SSL_connect (hey_openssl_table()->SSL_connect)
#define SSL_CTX_check_private_key (hey_openssl_table()->SSL_CTX_check_private_key)
#define SSL_CTX_ctrl (hey_openssl_table()->SSL_CTX_ctrl)
#define SSL_CTX_free (hey_openssl_table()->SSL_CTX_free)
#define SSL_CTX_get_cert_store (hey_openssl_table()->SSL_CTX_get_cert_store)
#define SSL_CTX_load_verify_locations (hey_openssl_table()->SSL_CTX_load_verify_locations)
#define SSL_CTX_new (hey_openssl_table()->SSL_CTX_new)
#define SSL_CTX_set_default_verify_paths (hey_openssl_table()->SSL_CTX_set_default_verify_paths)
#define SSL_CTX_set_verify (hey_openssl_table()->SSL_CTX_set_verify)
#define SSL_CTX_use_certificate (hey_openssl_table()->SSL_CTX_use_certificate)
#define SSL_CTX_use_certificate_chain_file (hey_openssl_table()->SSL_CTX_use_certificate_chain_file)
#define SSL_CTX_use_PrivateKey (hey_openssl_table()->SSL_CTX_use_PrivateKey)
#define SSL_CTX_use_PrivateKey_file (hey_openssl_table()->SSL_CTX_use_PrivateKey_file)
#define SSL_ctrl (hey_openssl_table()->SSL_ctrl)
#define SSL_free (hey_openssl_table()->SSL_free)
#define SSL_get_error (hey_openssl_table()->SSL_get_error)
#define SSL_get_verify_result (hey_openssl_table()->SSL_get_verify_result)
#define SSL_get0_param (hey_openssl_table()->SSL_get0_param)
#define SSL_new (hey_openssl_table()->SSL_new)
#define SSL_pending (hey_openssl_table()->SSL_pending)
#define SSL_read (hey_openssl_table()->SSL_read)
#define SSL_set_fd (hey_openssl_table()->SSL_set_fd)
#define SSL_shutdown (hey_openssl_table()->SSL_shutdown)
#define SSL_write (hey_openssl_table()->SSL_write)
#define TLS_client_method (hey_openssl_table()->TLS_client_method)
#define TLS_server_method (hey_openssl_table()->TLS_server_method)
#define X509_free (hey_openssl_table()->X509_free)
#define X509_STORE_add_cert (hey_openssl_table()->X509_STORE_add_cert)
#define X509_VERIFY_PARAM_set_hostflags (hey_openssl_table()->X509_VERIFY_PARAM_set_hostflags)
#define X509_VERIFY_PARAM_set1_host (hey_openssl_table()->X509_VERIFY_PARAM_set1_host)
#define X509_VERIFY_PARAM_set1_ip_asc (hey_openssl_table()->X509_VERIFY_PARAM_set1_ip_asc)
#if HEY_OPENSSL_HAS_KDF_TABLE
#define EVP_KDF_CTX_free (hey_openssl_table()->EVP_KDF_CTX_free)
#define EVP_KDF_CTX_new (hey_openssl_table()->EVP_KDF_CTX_new)
#define EVP_KDF_derive (hey_openssl_table()->EVP_KDF_derive)
#define EVP_KDF_fetch (hey_openssl_table()->EVP_KDF_fetch)
#define EVP_KDF_free (hey_openssl_table()->EVP_KDF_free)
#define OSSL_PARAM_construct_end (hey_openssl_table()->OSSL_PARAM_construct_end)
#define OSSL_PARAM_construct_octet_string (hey_openssl_table()->OSSL_PARAM_construct_octet_string)
#define OSSL_PARAM_construct_uint32 (hey_openssl_table()->OSSL_PARAM_construct_uint32)
#endif
#endif

#if defined(HEY_RUNTIME_APPLE_CRYPTO)
#include <CommonCrypto/CommonRandom.h>
#endif

#if defined(HEY_RUNTIME_PLATFORM_CRYPTO) && !defined(HEY_RUNTIME_APPLE_CRYPTO)
#if !defined(HEY_RUNTIME_PLATFORM_CRYPTO_HEADER)
#error "HEY_RUNTIME_PLATFORM_CRYPTO requires HEY_RUNTIME_PLATFORM_CRYPTO_HEADER off Apple"
#endif
#include HEY_RUNTIME_PLATFORM_CRYPTO_HEADER
#endif

#if defined(HEY_RUNTIME_APPLE_CRYPTO)
HEY_RT_INTERNAL_HELPER int hey_runtime_platform_random_bytes(unsigned char *out, size_t length) {
  return CCRandomGenerateBytes(out, length) == kCCSuccess;
}

HEY_RT_INTERNAL_HELPER int hey_runtime_platform_constant_time_bcmp(const void *left, const void *right, size_t length) {
  return timingsafe_bcmp(left, right, length);
}
#endif

extern char **environ;

/* The capability profile is read from the environment once per process, at first use, and kept:
 * Native.call and file I/O ask on every operation, and getenv takes a libc lock that every thread
 * shares. pthread_once makes the one read safe against threads asking at the same time. The read
 * count is reported by HEY_STATS so a gate can see it stays at one. */
#if HEY_RT_IN_CORE
HEY_RT_GLOBAL pthread_once_t hey_browser_capability_profile_once = PTHREAD_ONCE_INIT;
HEY_RT_GLOBAL int hey_browser_capability_profile_browser = 0;
HEY_RT_GLOBAL _Atomic unsigned long hey_browser_capability_profile_reads = 0;
#else
HEY_RT_GLOBAL_DECL pthread_once_t hey_browser_capability_profile_once;
HEY_RT_GLOBAL_DECL int hey_browser_capability_profile_browser;
HEY_RT_GLOBAL_DECL _Atomic unsigned long hey_browser_capability_profile_reads;
#endif

HEY_RT_INTERNAL_HELPER void hey_browser_capability_profile_read(void) {
  const char *profile = hey_test_hook_getenv("HEY_CAPABILITY_PROFILE");
  atomic_fetch_add_explicit(&hey_browser_capability_profile_reads, 1, memory_order_relaxed);
  hey_browser_capability_profile_browser = profile && strcmp(profile, "browser") == 0;
}

static int hey_browser_capability_profile_enabled(void) {
  pthread_once(&hey_browser_capability_profile_once, hey_browser_capability_profile_read);
  return hey_browser_capability_profile_browser;
}

HEY_RT_INTERNAL_HELPER void hey_browser_capability_require(const char *capability) {
  if (!hey_browser_capability_profile_enabled()) return;
  char message[256];
  snprintf(message, sizeof(message),
           "browser capability profile denies %s",
           capability ? capability : "this operation");
  hey_runtime_error(message);
}

/* Some macOS SDKs hide mkdtemp under strict C11 despite POSIX.1-2008. */
extern char *mkdtemp(char *);

/* Compact 16-byte inline mailbox slot for small messages (scalars, actor/container handles, SSO strings <= 13 B). */
typedef union HeyInlineMsg {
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
} HeyInlineMsg;
_Static_assert(sizeof(HeyInlineMsg) == 16, "HeyInlineMsg must be exactly 16 bytes");

#define HEY_MSG_BATCH_CAP 64u

typedef struct HeyMessage {
  HeyValue value;
  struct HeyMessage *next;
  /* Meaningful only on a pooled actor's mailbox head between turns: how many messages head..tail holds. It sits in what was malloc padding, so it costs nothing per message. */
  unsigned int backlog;
  /* 0 = single HeyMessage using `value`; >0 = HeyMsgBatch header with `batch_count` packed HeyInlineMsg slots. */
  unsigned short batch_count;
  unsigned short batch_head;
} HeyMessage;

typedef struct HeyMsgBatch {
  HeyMessage hdr;
  HeyInlineMsg slots[HEY_MSG_BATCH_CAP];
} HeyMsgBatch;

typedef struct {
  size_t count;
  HeyValue *values;
} HeyActorArgs;

/* Insertion-ordered: key order is OBSERVABLE on JSON round-trip and an overwrite keeps its position. That ordering is a semantic contract, not an implementation detail. For lookup cost, read `HeyJsonObject.index` in hey_runtime_internal.h rather than a number restated here. */
/* HeyJsonPair and HeyJsonObject live in hey_runtime_internal.h so the private generated compiler-node layer shares their exact ABI. */

/* General records only: a shaped record has no HeyJsonPair, so everything else iterates with HEY_JSON_FOREACH_KV. */
/* `obj` is evaluated twice so it must be side-effect free; a HeyJsonPair* is invalidated by any set_take appending to the same object -- read the value first. */
#define HEY_JSON_FOREACH(pair, obj)                                            \
  for (HeyJsonPair *pair = hey_json_entries_begin(obj),                        \
                   *pair##__end = hey_json_entries_end(obj);                   \
       pair != pair##__end; ++pair)                                            \
    if ((pair)->key != NULL)

/* NULL/NULL for an empty or absent object, so the loop runs zero times without forming NULL + 0 (undefined behaviour). */
static inline HeyJsonPair *hey_json_entries_begin(const HeyJsonObject *object) {
  return (object && object->count) ? object->entries : NULL;
}
static inline HeyJsonPair *hey_json_entries_end(const HeyJsonObject *object) {
  return (object && object->count) ? object->entries + object->count : NULL;
}
static inline size_t hey_json_object_count(const HeyJsonObject *object) {
  return object ? object->count : 0;
}

/* Record read accessors. Code outside the storage internals (allocation, growth, release, clone,
 * set, delete, the hash index, shape names) reads keys and values ONLY through these, so a second
 * record representation needs to teach just these and the write paths. `i` must be below count. */
/* OPTION C2: a shaped record's values start where a general record's index pointer is. Its block,
 * 24 + 32 * count bytes with count >= 1, is never smaller than the general header, which is what lets
 * hey_json_object_unshape rewrite it as a general record in place. */
#define HEY_JSON_SHAPED_VALUES_OFFSET offsetof(HeyJsonObject, index)
_Static_assert(offsetof(HeyJsonObject, index) == 24, "a shaped record's values follow a 24-byte header");
_Static_assert(sizeof(HeyJsonObject) <= offsetof(HeyJsonObject, index) + sizeof(HeyValue), "a one-key shaped record must fit the general header");
static inline int hey_json_object_is_shaped(const HeyJsonObject *object) {
  return (object->capacity & HEY_JSON_SHAPED_FLAG) != 0;
}
static inline int hey_json_object_is_flat(const HeyJsonObject *object) {
  return (object->capacity & HEY_JSON_FLAT_FLAG) != 0;
}
static inline const HeyFlatRecordDesc *hey_json_flat_desc(const HeyJsonObject *object) {
  return (const HeyFlatRecordDesc *)(const void *)object->entries;
}
static inline const char *const *hey_json_shaped_keys(const HeyJsonObject *object) {
  return (const char *const *)(const void *)object->entries;
}
static inline HeyValue *hey_json_shaped_values(HeyJsonObject *object) {
  return (HeyValue *)(void *)((unsigned char *)object + HEY_JSON_SHAPED_VALUES_OFFSET);
}
static inline const char *hey_json_key_at(const HeyJsonObject *object, uint32_t i) {
  if (hey_json_object_is_shaped(object)) return hey_json_shaped_keys(object)[i];
  if (hey_json_object_is_flat(object)) return hey_json_flat_desc(object)->keys[i];
  return object->entries[i].key;
}
static inline HeyValue *hey_json_flat_slot_value_into(HeyJsonObject *object, uint32_t i, HeyValue *tmp) {
  const HeyFlatRecordDesc *desc = hey_json_flat_desc(object);
  unsigned char *base = (unsigned char *)object + desc->offsets[i];
  uint8_t sk = desc->slot_kinds[i];
  if (sk == HEY_FLAT_SLOT_VALUE) return (HeyValue *)(void *)base;
  memset(tmp, 0, sizeof(*tmp));
  tmp->box_refs = ((uint32_t)1u << 30); /* immortal stack sentinel */
  if (sk == HEY_FLAT_SLOT_I64) {
    int64_t iv;
    memcpy(&iv, base, sizeof(iv));
    tmp->kind = HEY_INT;
    tmp->as.int_value = (long)iv;
  } else if (sk == HEY_FLAT_SLOT_F64) {
    double fv;
    memcpy(&fv, base, sizeof(fv));
    tmp->kind = HEY_FLOAT;
    tmp->as.float_value = fv;
  } else if (sk == HEY_FLAT_SLOT_BOOL) {
    tmp->kind = HEY_BOOL;
    tmp->as.bool_value = (*base != 0) ? 1 : 0;
  } else {
    tmp->kind = HEY_NIL;
  }
  return tmp;
}
static inline int hey_json_flat_slot_try_write(HeyJsonObject *object, uint32_t i, HeyValue value) {
  const HeyFlatRecordDesc *desc = hey_json_flat_desc(object);
  unsigned char *base = (unsigned char *)object + desc->offsets[i];
  uint8_t sk = desc->slot_kinds[i];
  if (sk == HEY_FLAT_SLOT_VALUE) {
    HeyValue *slot = (HeyValue *)(void *)base;
    HeyValue old = *slot;
    *slot = hey_value_for_storage(value);
    if (old.kind != HEY_NIL) hey_value_release(old);
    return 1;
  }
  if (sk == HEY_FLAT_SLOT_I64 && value.kind == HEY_INT) {
    int64_t iv = (int64_t)value.as.int_value;
    memcpy(base, &iv, sizeof(iv));
    return 1;
  }
  if (sk == HEY_FLAT_SLOT_F64 && value.kind == HEY_FLOAT) {
    double fv = value.as.float_value;
    memcpy(base, &fv, sizeof(fv));
    return 1;
  }
  if (sk == HEY_FLAT_SLOT_BOOL && value.kind == HEY_BOOL) {
    *base = value.as.bool_value ? 1u : 0u;
    return 1;
  }
  if (sk == HEY_FLAT_SLOT_NIL && value.kind == HEY_NIL) {
    return 1;
  }
  return 0;
}
/* One borrowed display view: existing Strings retain their authoritative
 * length; other values retain the existing owned formatting conversion. */
typedef struct HeyTextView {
  const char *data;
  size_t length;
  char *owned;
} HeyTextView;


HEY_RT_INTERNAL_HELPER HeyTextView hey_text_view(const HeyValue *value) {
  HeyTextView view;
  view.owned = NULL;
  if (value->kind == HEY_STRING) {
    view.data = hey_string_value_data(value);
    view.length = hey_string_value_length(value);
  } else {
    view.owned = hey_value_to_owned_cstr(*value);
    view.data = view.owned;
    view.length = strlen(view.data);
  }
  return view;
}

/* All counted data crossing an actual C-string ABI is checked while its
 * immutable owner is held. Callers must propagate false before any effect. */
HEY_RT_INTERNAL_HELPER int hey_cstr_range_valid(const char *data, size_t length) {
  return !((!data && length) || (length && memchr(data, 0, length)));
}

HEY_RT_INTERNAL_HELPER void hey_cstr_range_error(const char *context) {
  char message[224];
  snprintf(message, sizeof(message), "%s: embedded NUL cannot cross a C-string boundary", context);
  hey_runtime_error(message);
}

HEY_RT_INTERNAL_HELPER int hey_cstr_range_require(const char *data, size_t length, const char *context) {
  if (!hey_cstr_range_valid(data, length)) {
    hey_cstr_range_error(context);
    return 0;
  }
  return 1;
}

HEY_RT_INTERNAL_HELPER int hey_cstr_value_require(HeyValue value, const char *context) {
  return value.kind != HEY_STRING || hey_cstr_range_require(hey_string_value_data(&value), hey_string_value_length(&value), context);
}

/* A C-string loan owns its String and its terminator scratch at the caller's
 * stable address. Opened loans close in LIFO order; ordinary unwind releases
 * abandoned loans through the same registered String cleanup owner. */
typedef struct HeyCstrLease {
  HeyStr value;
  char scratch[13];
  void *slots[1];
  HeyFrameCleanup frame;
} HeyCstrLease;

HEY_RT_INTERNAL_HELPER void hey_cstr_lease_init(HeyCstrLease *lease) {
  lease->value = hey_str_empty();
  lease->slots[0] = &lease->value;
  hey_frame_cleanup_push(&lease->frame, lease->slots, "S", 1);
}

HEY_RT_INTERNAL_HELPER void hey_cstr_lease_close(HeyCstrLease *lease) {
  hey_str_release(&lease->value);
  lease->value = hey_str_empty();
  hey_frame_cleanup_pop(&lease->frame);
}

HEY_RT_INTERNAL_HELPER const char *hey_cstr_lease_finish(HeyCstrLease *lease) {
  char *heap = NULL;
  const char *text = hey_str_cstr(&lease->value, lease->scratch, sizeof(lease->scratch), &heap);
  /* Unbox supplies owned/static/short storage, so scratch13 always suffices. */
  if (heap) { free(heap); abort(); }
  return text;
}

/* NULL means a returning refusal and the new frame is already closed. A
 * non-NULL result (including empty String) requires one matching close. */
HEY_RT_INTERNAL_HELPER const char *hey_cstr_lease_open(HeyCstrLease *lease, const HeyValue *value,
                                      const char *context) {
  hey_cstr_lease_init(lease);
  if (!value || value->kind != HEY_STRING) {
    hey_runtime_fail(HEY_FAILURE_CONVERSION, "C-string lease requires a String");
    hey_cstr_lease_close(lease);
    return NULL;
  }
  if (!hey_cstr_range_require(hey_string_value_data(value), hey_string_value_length(value), context)) {
    hey_cstr_lease_close(lease);
    return NULL;
  }
  lease->value = hey_llvm_string_unbox(value);
  return hey_cstr_lease_finish(lease);
}

/* Consumes the original credit before a NUL diagnostic or C effect can
 * abandon it. Other owned C arguments need their own registered V slots. */
HEY_RT_INTERNAL_HELPER const char *hey_cstr_lease_take(HeyCstrLease *lease, HeyValue *source,
                                      const char *context) {
  hey_cstr_lease_init(lease);
  if (!source || source->kind != HEY_STRING) {
    if (source) { hey_value_release(*source); *source = hey_nil(); }
    hey_runtime_fail(HEY_FAILURE_CONVERSION, "C-string lease requires a String");
    hey_cstr_lease_close(lease);
    return NULL;
  }
  lease->value = hey_llvm_string_unbox(source);
  hey_value_release(*source);
  *source = hey_nil();
  if (!hey_cstr_range_require(hey_str_data(&lease->value), hey_str_length(&lease->value), context)) {
    hey_cstr_lease_close(lease);
    return NULL;
  }
  return hey_cstr_lease_finish(lease);
}

/* Normal-return counterpart of the V unwind rule. Only private frames whose
 * slots are owned stack values use this helper; moved slots must already be Nil. */
HEY_RT_INTERNAL_HELPER void hey_owned_values_close(HeyFrameCleanup *frame) {
  for (long i = 0; i < frame->count; i++) {
    if (frame->kinds[i] != 'V') abort();
    HeyValue *value = (HeyValue *)frame->slots[i];
    hey_value_release(*value);
    *value = hey_nil();
  }
  hey_frame_cleanup_pop(frame);
}



static inline void hey_alloc_note_strdup(size_t size);

/* An owned map key is an SDS String (docs/agents/sds-strings.md): its length is the header's. */
HEY_RT_INTERNAL_HELPER char *hey_json_key_copy_range(const char *bytes, size_t length) {
  return hey_sds_new(bytes, length);
}

static inline int hey_json_key_equal_range(const char *left, size_t left_length,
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

HEY_RT_INTERNAL HeyValue *hey_flat_tls_scratch_next(void);

static inline HeyValue *hey_json_value_at_into(HeyJsonObject *object, uint32_t i, HeyValue *tmp) {
  if (hey_json_object_is_shaped(object)) return &hey_json_shaped_values(object)[i];
  if (hey_json_object_is_flat(object)) return hey_json_flat_slot_value_into(object, i, tmp);
  return &object->entries[i].value;
}

static inline HeyValue *hey_json_value_at(HeyJsonObject *object, uint32_t i) {
  if (hey_json_object_is_shaped(object)) return &hey_json_shaped_values(object)[i];
  if (hey_json_object_is_flat(object)) return hey_json_flat_slot_value_into(object, i, hey_flat_tls_scratch_next());
  return &object->entries[i].value;
}
/* First index at or after `i` (and below `end`) whose key is non-NULL; `end` when there is none. */
static inline uint32_t hey_json_live_index_from(const HeyJsonObject *object, uint32_t i, uint32_t end) {
  while (i < end && hey_json_key_at(object, i) == NULL) ++i;
  return i;
}
HEY_RT_INTERNAL HeyJsonPair *hey_json_find_pair_range(HeyJsonObject *object, const char *key, size_t length);
/* NULL when the key is absent; the pointer is invalidated by any set_take on the same object. */
/* A shaped record's keys are NUL-terminated and NUL-free. Compare a counted key against one in a single pass:
 * the same pointer is the same key; otherwise every counted byte must match and the stored key must end there.
 * (Measuring each stored key with strlen on every probe cost W11 26%.) */
static inline int hey_json_shaped_key_equal(const char *stored, const char *key, size_t length) {
  if (stored == key) return stored[length] == '\0';
  for (size_t j = 0; j < length; j++) {
    if (stored[j] != key[j] || stored[j] == '\0') return 0;
  }
  return stored[length] == '\0';
}

static inline int hey_json_flat_find_slot_range(const HeyJsonObject *object, const char *key, size_t length) {
  const HeyFlatRecordDesc *desc = hey_json_flat_desc(object);
  const char *const *keys = desc->keys;
  for (uint32_t i = 0; i < object->count; i++) {
    if (hey_json_shaped_key_equal(keys[i], key, length)) return (int)i;
  }
  return -1;
}

static inline int hey_json_flat_find_slot(const HeyJsonObject *object, const char *key) {
  const HeyFlatRecordDesc *desc = hey_json_flat_desc(object);
  const char *const *keys = desc->keys;
  for (uint32_t i = 0; i < object->count; i++) {
    if (keys[i] == key || strcmp(keys[i], key) == 0) return (int)i;
  }
  return -1;
}

static inline HeyValue *hey_json_find_value_range_into(HeyJsonObject *object, const char *key, size_t length, HeyValue *tmp) {
  if (object && key) {
    if (hey_json_object_is_shaped(object)) {
      const char *const *keys = hey_json_shaped_keys(object);
      for (uint32_t i = 0; i < object->count; i++) {
        if (hey_json_shaped_key_equal(keys[i], key, length)) return &hey_json_shaped_values(object)[i];
      }
      return NULL;
    }
    if (hey_json_object_is_flat(object)) {
      int slot = hey_json_flat_find_slot_range(object, key, length);
      if (slot < 0) return NULL;
      return hey_json_flat_slot_value_into(object, (uint32_t)slot, tmp);
    }
  }
  HeyJsonPair *pair = hey_json_find_pair_range(object, key, length);
  return pair ? &pair->value : NULL;
}

static inline HeyValue *hey_json_find_value_range(HeyJsonObject *object, const char *key, size_t length) {
  if (object && key && hey_json_object_is_flat(object)) {
    int slot = hey_json_flat_find_slot_range(object, key, length);
    if (slot < 0) return NULL;
    return hey_json_flat_slot_value_into(object, (uint32_t)slot, hey_flat_tls_scratch_next());
  }
  return hey_json_find_value_range_into(object, key, length, NULL);
}

static inline HeyValue *hey_json_find_value_into(HeyJsonObject *object, const char *key, HeyValue *tmp) {
  if (object && key) {
    if (hey_json_object_is_shaped(object)) {
      const char *const *keys = hey_json_shaped_keys(object);
      for (uint32_t i = 0; i < object->count; i++) {
        if (keys[i] == key || strcmp(keys[i], key) == 0) return &hey_json_shaped_values(object)[i];
      }
      return NULL;
    }
    if (hey_json_object_is_flat(object)) {
      int slot = hey_json_flat_find_slot(object, key);
      if (slot < 0) return NULL;
      return hey_json_flat_slot_value_into(object, (uint32_t)slot, tmp);
    }
    if (!object->index && object->keys_borrowed) {
      for (uint32_t i = 0; i < object->count; i++) {
        const char *stored = object->entries[i].key;
        if (stored && (stored == key || strcmp(stored, key) == 0)) return &object->entries[i].value;
      }
      return NULL;
    }
  }
  return hey_json_find_value_range_into(object, key, key ? strlen(key) : 0, tmp);
}

static inline HeyValue *hey_json_find_value(HeyJsonObject *object, const char *key) {
  if (object && key && hey_json_object_is_flat(object)) {
    int slot = hey_json_flat_find_slot(object, key);
    if (slot < 0) return NULL;
    return hey_json_flat_slot_value_into(object, (uint32_t)slot, hey_flat_tls_scratch_next());
  }
  return hey_json_find_value_into(object, key, NULL);
}

/* Visits every entry whose key is non-NULL, in insertion order, binding `const char *key_var` and
 * `HeyValue *value_var`. The entry count is read once at loop start, as HEY_JSON_FOREACH does.
 * `obj` is evaluated several times so it must be side-effect free. `break` and `continue` in the
 * body behave as in a plain loop: the two inner one-pass loops exist only to declare the two
 * differently typed variables, and `key_var##__stop` carries a body `break` out to the outer loop
 * (it is 1 while the body runs and the inner loop's step clears it, which a `break` skips; the
 * outer step then reads nothing, so a body may release `obj` and break). */
#define HEY_JSON_FOREACH_KV(key_var, value_var, obj)                                         \
  for (uint32_t key_var##__end = (uint32_t)hey_json_object_count(obj),                        \
                key_var##__i = hey_json_live_index_from((obj), 0, key_var##__end),            \
                key_var##__stop = 0;                                                           \
       !key_var##__stop && key_var##__i < key_var##__end;                                      \
       key_var##__i = key_var##__stop ? key_var##__i                                           \
                                      : hey_json_live_index_from((obj), key_var##__i + 1, key_var##__end)) \
    for (const char *key_var = hey_json_key_at((obj), key_var##__i); key_var != NULL;          \
         key_var = NULL)                                                                       \
      for (HeyValue key_var##__tmp,                                                            \
           *value_var = (key_var##__stop = 1, hey_json_value_at_into((obj), key_var##__i, &key_var##__tmp)); \
           key_var##__stop && ((void)value_var, 1); key_var##__stop = 0)

typedef enum {
  HEY_ARRAY_REPR_EMPTY  = 0,
  HEY_ARRAY_REPR_I64    = 1,
  HEY_ARRAY_REPR_F64    = 2,
  HEY_ARRAY_REPR_BOXED  = 3,
  HEY_ARRAY_REPR_BOOL   = 4,
  HEY_ARRAY_REPR_RECORD = 5
} HeyArrayRepr;

#define HEY_RECORD_ARRAY_MAX_FIELDS 15u

typedef struct HeyRecordArrayBuf {
  const HeyFlatRecordDesc *desc; /* non-NULL for flat-packed AoS; NULL for shaped HeyValue AoS */
  const char *const *keys;       /* static key table (borrowed, immortal for program lifetime) */
  uint32_t shape_id;             /* canonical interned shape_id (non-zero) */
  uint32_t layout_id;            /* desc->layout_id when flat; 0 when shaped */
  uint32_t field_count;          /* 1..HEY_RECORD_ARRAY_MAX_FIELDS */
  uint32_t elem_bytes;           /* byte stride per element (multiple of 8) */
  uint32_t has_managed;          /* 1 if any slot may hold refcounted HeyValue; 0 if pure primitive */
  uint32_t reserved;
  uint64_t pad_align;
} HeyRecordArrayBuf;

_Static_assert(sizeof(HeyRecordArrayBuf) == 48,
               "HeyRecordArrayBuf header must be 48 bytes (16-byte aligned payload)");
_Static_assert(offsetof(HeyRecordArrayBuf, layout_id) == 20 &&
               offsetof(HeyRecordArrayBuf, elem_bytes) == 28,
               "HeyMirLlvm record-array fast paths rely on HeyRecordArrayBuf {layout_id@20, elem_bytes@28, data@48}");

struct HeyJsonArray {
  size_t refs; /* I5 stage (a) -- see the note on HeyJsonObject::refs */
  size_t count;
  size_t capacity;
  union {
    void *raw_data;
    HeyValue *items;
    int64_t *i64_items;
    double *f64_items;
    uint8_t *bool_items;
    HeyRecordArrayBuf *rec_buf;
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
_Static_assert(sizeof(HeyJsonObject) == 40,
               "HeyJsonObject is 40 bytes (option A: 32-bit counts, no per-record shape name)");
_Static_assert(sizeof(HeyJsonArray) == 32,
               "HeyJsonArray must stay in the 32-byte malloc class (I5 refs field budget)");
_Static_assert(offsetof(HeyValue, kind) == 0 && sizeof(((HeyValue *)0)->kind) == 4,
               "HeyMirLlvm fast paths rely on HeyValue.kind i32 at offset 0");
_Static_assert(offsetof(HeyValue, box_refs) == 4 && sizeof(((HeyValue *)0)->box_refs) == 4,
               "HeyMirLlvm fast paths rely on HeyValue.box_refs i32 at offset 4");
#ifdef HEY_VALUE_LAYOUT_COMPACT16
_Static_assert(offsetof(HeyValue, as) == 8 && sizeof(HeyValue) == 16,
               "HeyMirLlvm compact16 relies on HeyValue.as at offset 8 and 16-byte HeyValue");
HEY_RT_INTERNAL HeyCompactBytes *hey_compact_bytes_new(unsigned char *data, size_t length, HeyBytesBacking *backing);
HEY_RT_INTERNAL void hey_compact_bytes_retain(HeyCompactBytes *cb);
HEY_RT_INTERNAL void hey_compact_bytes_release(HeyCompactBytes *cb);
#else
_Static_assert(offsetof(HeyValue, as) == 8 && sizeof(HeyValue) == 32,
               "HeyMirLlvm fast paths rely on HeyValue.as at offset 8 and 32-byte HeyValue");
_Static_assert(offsetof(HeyValue, as.bytes_value.data) == 8 && offsetof(HeyValue, as.bytes_value.length) == 16,
               "HeyMirLlvm Bytes.at fast path relies on HeyValue.as.bytes_value {data @ 8, length @ 16}");
#endif
_Static_assert(HEY_ARRAY == 7 && HEY_BYTES == 9,
               "HeyMirLlvm fast paths rely on HEY_ARRAY == 7 and HEY_BYTES == 9");
_Static_assert(offsetof(HeyJsonArray, refs) == 0 &&
               offsetof(HeyJsonArray, count) == 8 &&
               offsetof(HeyJsonArray, capacity) == 16 &&
               offsetof(HeyJsonArray, storage) == 24,
               "HeyMirLlvm array fast paths rely on HeyJsonArray {refs@0, count@8, capacity@16, storage@24}");

#if HEY_RT_IN_CORE
#ifdef HEY_RUNTIME_TEST_HOOKS
const uint8_t hey_llvm_rt_hooks_flag = 1;
#else
const uint8_t hey_llvm_rt_hooks_flag = 0;
#endif
#else
extern const uint8_t hey_llvm_rt_hooks_flag;
#endif

static inline HeyValue hey_json_array_get_elem(const HeyJsonArray *array, size_t index);
HEY_RT_INTERNAL HeyValue hey_json_array_materialize_record_elem(const HeyJsonArray *array, size_t index);

struct HeyBytesBacking {
  atomic_size_t refs;
  unsigned char *base;
  size_t length;
  int mapped;
};

/* Legacy SDS views share only a terminated suffix. Canonical HeyStr slices use counted bytes and promote borrowed storage before escape. */
typedef enum {
  HEY_STRING_ORIGIN_INLINE = 0,  /* text lives in the tail of this allocation */
  HEY_STRING_ORIGIN_ADOPTED = 1  /* base is a separate malloc we now own */
} HeyStringOrigin;

struct HeyStringBacking {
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

#define HEY_STRING_ORIGIN_MASK ((size_t)1 << (sizeof(size_t) * 8 - 1))
/* The backing's header block was carved from a region (runtime REGIONS section). */
#define HEY_STRING_REGION_MASK ((size_t)1 << (sizeof(size_t) * 8 - 2))
/* Bit 61: cached 30-bit wyhash lives in bits 31..60 when capacity fits in bits 0..30 (< 2 GiB). */
#define HEY_STRING_HASH_CACHED_MASK ((size_t)1 << (sizeof(size_t) * 8 - 3))
#define HEY_STRING_HASH_SHIFT 31u
#define HEY_STRING_HASH_BITS ((size_t)0x3fffffffULL)
#define HEY_STRING_CAP_MASK ((size_t)0x7fffffffULL)
static inline size_t hey_string_backing_capacity(const HeyStringBacking *b) {
  size_t co = __atomic_load_n(&b->cap_origin, __ATOMIC_RELAXED);
  if (co & HEY_STRING_HASH_CACHED_MASK) return co & HEY_STRING_CAP_MASK;
  return co & ~(HEY_STRING_ORIGIN_MASK | HEY_STRING_REGION_MASK);
}
static inline int hey_string_backing_in_region(const HeyStringBacking *b) { return (__atomic_load_n(&b->cap_origin, __ATOMIC_RELAXED) & HEY_STRING_REGION_MASK) != 0; }
static inline int hey_string_backing_origin(const HeyStringBacking *b) { return (__atomic_load_n(&b->cap_origin, __ATOMIC_RELAXED) & HEY_STRING_ORIGIN_MASK) ? HEY_STRING_ORIGIN_ADOPTED : HEY_STRING_ORIGIN_INLINE; }
static inline void hey_string_backing_set(HeyStringBacking *b, size_t capacity, int origin) {
  /* The region bit is a fact about the header block, so it survives every capacity or origin change.
   * Any capacity/origin change clears any cached hash. */
  size_t cur = __atomic_load_n(&b->cap_origin, __ATOMIC_RELAXED);
  size_t next = (capacity & ~(HEY_STRING_ORIGIN_MASK | HEY_STRING_REGION_MASK | HEY_STRING_HASH_CACHED_MASK)) |
                (origin == HEY_STRING_ORIGIN_ADOPTED ? HEY_STRING_ORIGIN_MASK : (size_t)0) |
                (cur & HEY_STRING_REGION_MASK);
  __atomic_store_n(&b->cap_origin, next, __ATOMIC_RELAXED);
}
static inline void hey_string_backing_clear_hash(HeyStringBacking *b) {
  size_t co = __atomic_load_n(&b->cap_origin, __ATOMIC_RELAXED);
  if (co & HEY_STRING_HASH_CACHED_MASK) {
    size_t clean = (co & (HEY_STRING_ORIGIN_MASK | HEY_STRING_REGION_MASK | HEY_STRING_CAP_MASK));
    __atomic_store_n(&b->cap_origin, clean, __ATOMIC_RELAXED);
  }
}
static inline int hey_string_backing_cached_hash(const HeyStringBacking *b, uint32_t *out_h30) {
  size_t co = __atomic_load_n(&b->cap_origin, __ATOMIC_RELAXED);
  if (__builtin_expect((co & HEY_STRING_HASH_CACHED_MASK) != 0u, 1)) {
    *out_h30 = (uint32_t)((co >> HEY_STRING_HASH_SHIFT) & HEY_STRING_HASH_BITS);
    return 1;
  }
  return 0;
}
static inline void hey_string_backing_store_hash(HeyStringBacking *b, uint32_t h30) {
  /* Never write to immortal/static .rodata headers (refs >= HEY_STR_IMMORTAL_REFS). */
  if (atomic_load_explicit(&b->refs, memory_order_relaxed) >= HEY_STR_IMMORTAL_REFS) return;
  size_t co = __atomic_load_n(&b->cap_origin, __ATOMIC_RELAXED);
  size_t cap = (co & HEY_STRING_HASH_CACHED_MASK) ? (co & HEY_STRING_CAP_MASK)
                                                  : (co & ~(HEY_STRING_ORIGIN_MASK | HEY_STRING_REGION_MASK));
  if (__builtin_expect(cap <= HEY_STRING_CAP_MASK, 1)) {
    size_t next = (co & (HEY_STRING_ORIGIN_MASK | HEY_STRING_REGION_MASK)) |
                  HEY_STRING_HASH_CACHED_MASK |
                  (((size_t)(h30 & 0x3fffffffu)) << HEY_STRING_HASH_SHIFT) | cap;
    __atomic_store_n(&b->cap_origin, next, __ATOMIC_RELAXED);
  }
}

/* SHARED SHORT STRINGS. The empty String and every one-byte String share permanent backings from this table
 * instead of each taking a fresh allocation: a character-at-a-time scan makes one such String per byte. A
 * shared backing is never written and never freed -- retain and release skip it, and its count is far from
 * 1, so no sole-owner fast path (in-place append, growth) can ever take it. Byte 0 is absent: a String
 * never contains NUL. */
#define HEY_SHORT_TEXT1(n) {(char)(n), 0}
#define HEY_SHORT_TEXT4(n) HEY_SHORT_TEXT1(n), HEY_SHORT_TEXT1((n) + 1), HEY_SHORT_TEXT1((n) + 2), HEY_SHORT_TEXT1((n) + 3)
#define HEY_SHORT_TEXT16(n) HEY_SHORT_TEXT4(n), HEY_SHORT_TEXT4((n) + 4), HEY_SHORT_TEXT4((n) + 8), HEY_SHORT_TEXT4((n) + 12)
#define HEY_SHORT_TEXT64(n) HEY_SHORT_TEXT16(n), HEY_SHORT_TEXT16((n) + 16), HEY_SHORT_TEXT16((n) + 32), HEY_SHORT_TEXT16((n) + 48)
#define HEY_SHORT_COUNT ((size_t)1 << (sizeof(size_t) * 8 - 2))
/* Entry 0 is the empty String (its text is the NUL of byte 0); entry n is the one-byte String n. */
#define HEY_SHORT_BACKING1(n) {HEY_SHORT_COUNT, hey_short_string_text[n], (n) == 0 ? 0 : 1, (n) == 0 ? 0 : 1}
#define HEY_SHORT_BACKING4(n) HEY_SHORT_BACKING1(n), HEY_SHORT_BACKING1((n) + 1), HEY_SHORT_BACKING1((n) + 2), HEY_SHORT_BACKING1((n) + 3)
#define HEY_SHORT_BACKING16(n) HEY_SHORT_BACKING4(n), HEY_SHORT_BACKING4((n) + 4), HEY_SHORT_BACKING4((n) + 8), HEY_SHORT_BACKING4((n) + 12)
#define HEY_SHORT_BACKING64(n) HEY_SHORT_BACKING16(n), HEY_SHORT_BACKING16((n) + 16), HEY_SHORT_BACKING16((n) + 32), HEY_SHORT_BACKING16((n) + 48)
#if HEY_RT_IN_CORE
HEY_RT_GLOBAL char hey_short_string_text[256][2] = {HEY_SHORT_TEXT64(0), HEY_SHORT_TEXT64(64), HEY_SHORT_TEXT64(128), HEY_SHORT_TEXT64(192)};
HEY_RT_GLOBAL HeyStringBacking hey_short_string_backings[256] = {HEY_SHORT_BACKING64(0), HEY_SHORT_BACKING64(64), HEY_SHORT_BACKING64(128), HEY_SHORT_BACKING64(192)};
HEY_RT_GLOBAL char hey_permanent_text_result[] = "result";
HEY_RT_GLOBAL char hey_permanent_text_ok[] = "ok";
HEY_RT_GLOBAL HeyStringBacking hey_permanent_string_backings[2] = {
  {HEY_SHORT_COUNT, hey_permanent_text_result, sizeof(hey_permanent_text_result) - 1, sizeof(hey_permanent_text_result) - 1},
  {HEY_SHORT_COUNT, hey_permanent_text_ok, sizeof(hey_permanent_text_ok) - 1, sizeof(hey_permanent_text_ok) - 1},
};
#else
HEY_RT_GLOBAL_DECL char hey_short_string_text[256][2];
HEY_RT_GLOBAL_DECL HeyStringBacking hey_short_string_backings[256];
HEY_RT_GLOBAL_DECL HeyStringBacking hey_permanent_string_backings[2];
#endif
HEY_RT_INTERNAL char *hey_sds_take_string(HeyValue value);
HEY_RT_INTERNAL HeyValue hey_sds_value(const char *data);
#define HEY_PERMANENT_RESULT (&hey_permanent_string_backings[0])
#define HEY_PERMANENT_OK (&hey_permanent_string_backings[1])

static inline int hey_string_backing_is_permanent(const HeyStringBacking *b) {
  return (b >= hey_short_string_backings && b < hey_short_string_backings + 256) ||
         (b >= hey_permanent_string_backings && b < hey_permanent_string_backings + 2) ||
         atomic_load_explicit(&b->refs, memory_order_relaxed) >= HEY_STR_IMMORTAL_REFS;
}

static inline void hey_string_backing_mark_shared(HeyStringBacking *b) {
  if (!b || hey_string_backing_is_permanent(b)) return;
  size_t refs = atomic_load_explicit(&b->refs, memory_order_acquire);
  if ((refs & HEY_STR_SHARED_ATOMIC_BIT) != 0u) return;
  atomic_fetch_or_explicit(&b->refs, HEY_STR_SHARED_ATOMIC_BIT, memory_order_acq_rel);
}

/* The raw-string ABI shares the same texts: a raw String the compiled code releases with
 * hey_llvm_release_string_ptr may be one of these, which that release recognises and skips. Only that
 * release may see one, so only the shims whose results it releases hand them out. */
static inline int hey_raw_string_is_shared_short(const char *text) {
  return text >= &hey_short_string_text[0][0] && text < &hey_short_string_text[0][0] + sizeof(hey_short_string_text);
}

static inline size_t hey_json_pair_key_length(const HeyJsonObject *object, const HeyJsonPair *pair) {
  const char *key = pair->key;
  if (__builtin_expect(!key, 0)) return 0;
  if (__builtin_expect(!object->keys_borrowed, 1)) {
    if (__builtin_expect(((uintptr_t)key & 15u) == 0u && !hey_raw_string_is_shared_short(key), 1)) {
      const HeyStringBacking *hdr = (const HeyStringBacking *)(const void *)key - 1;
      if (__builtin_expect(hdr->base == key, 1)) return hdr->length;
    }
    return hey_sds_length(key);
  }
  return strlen(key);
}

static inline size_t hey_json_key_length_at(const HeyJsonObject *object, uint32_t i) {
  if (hey_json_object_is_shaped(object)) return strlen(hey_json_shaped_keys(object)[i]);
  if (hey_json_object_is_flat(object)) return strlen(hey_json_flat_desc(object)->keys[i]);
  return hey_json_pair_key_length(object, &object->entries[i]);
}

static inline char *hey_raw_short_string(const char *text, size_t length) {
  if (length == 0) return hey_short_string_text[0];
  if (length == 1 && text && text[0] != 0) return hey_short_string_text[(unsigned char)text[0]];
  return NULL;
}

struct HeyCallable {
  atomic_size_t refs;
  HeyCallableEntry entry;
  HeyRecordActorStepFn actor_step;
  int64_t actor_state_count;
  char *name;
  long arity;
  long min_positional;
  long max_positional;
  HeyValue environment;
  char *source;
  char *source_path;
  long source_line;
  /* A compiled worker named as a value: reflection reports kind `worker`. */
  int worker;
  /* How a call binds its arguments: HEY_CALLABLE_BINDS_BY_POSITION, or HEY_CALLABLE_BINDS_BY_DECLARATION when the
   * entry is the definition's spread-pair instance and each call packs its arguments into one List and one Map. */
  int binding;
  /* HEY_RC_ASSERT only: the thread that first read this callable's captured environment (0 = none yet). */
  _Atomic(uintptr_t) captures_thread;

};

typedef enum {
  HEY_IO_FILE = 1,
  HEY_IO_PIPE_READ = 2,
  HEY_IO_PIPE_WRITE = 3,
  HEY_IO_PROCESS = 4,
  HEY_IO_SOCKET = 5,
  HEY_IO_LISTENER = 6,
  HEY_IO_UDP = 7,
  HEY_IO_CANCEL = 8,
  HEY_IO_MAPPING = 9,
  HEY_IO_TLS = 10
} HeyIoKind;

/* The session state carries OpenSSL handles only where a TLS handle can exist. On a target with no
 * TLS capability the two OpenSSL session members are not merely unused -- they are not declared, so the
 * teardown path cannot reference SSL_shutdown/SSL_free/SSL_CTX_free and those three symbols leave
 * the object with the capability that needed them.
 *
 * The session operations -- release, read, write, buffered-byte check -- are installed by the constructor that
 * creates the OpenSSL handles. Generic handle code (value release, stream read and write, the reactor's
 * readiness check) reaches OpenSSL only through them, so a program that never opens TLS references no OpenSSL
 * symbol: the linker dead-strips the TLS code and drops the OpenSSL libraries from the app. */
struct HeyTlsState;
typedef struct HeyTlsSessionOps {
  void (*release)(struct HeyTlsState *state);
  ssize_t (*read)(struct HeyTlsState *state, unsigned char *buffer, size_t length);
  ssize_t (*write)(struct HeyTlsState *state, const unsigned char *buffer, size_t length);
  int (*pending)(struct HeyTlsState *state);
} HeyTlsSessionOps;

typedef struct HeyTlsState {
  const HeyTlsSessionOps *ops;
  char *peer_name;
#if HEY_RT_IN_TLS_CRYPTO && !defined(HEY_RUNTIME_NO_TLS_HANDLE) && !defined(HEY_RUNTIME_NO_OPENSSL)
  SSL_CTX *ctx;
  SSL *ssl;
#else
  void *ctx;
  void *ssl;
#endif
  void *platform_ctx;
  int strict_pq;
  int is_server;
} HeyTlsState;

HEY_RT_INTERNAL_HELPER void hey_tls_state_release(HeyTlsState *state) {
  if (!state) return;
  if (state->ops) state->ops->release(state);
  free(state->peer_name);
  free(state);
}

#if HEY_RT_IN_TLS_CRYPTO && !defined(HEY_RUNTIME_NO_TLS_HANDLE) && !defined(HEY_RUNTIME_NO_OPENSSL)
HEY_RT_INTERNAL_HELPER void hey_tls_openssl_release(HeyTlsState *state) {
  if (state->ssl) {
    SSL_shutdown(state->ssl);
    SSL_free(state->ssl);
  }
  if (state->ctx) SSL_CTX_free(state->ctx);
}

HEY_RT_INTERNAL_HELPER ssize_t hey_tls_openssl_read(HeyTlsState *state, unsigned char *buffer, size_t length) {
  int got = SSL_read(state->ssl, buffer, (int)(length > INT_MAX ? INT_MAX : length));
  if (got > 0) return got;
  int error = SSL_get_error(state->ssl, got);
  if (error == SSL_ERROR_ZERO_RETURN) return 0;
  if (error == SSL_ERROR_WANT_READ || error == SSL_ERROR_WANT_WRITE) errno = EAGAIN;
  else errno = EIO;
  return -1;
}

HEY_RT_INTERNAL_HELPER ssize_t hey_tls_openssl_write(HeyTlsState *state, const unsigned char *buffer, size_t length) {
  int wrote = SSL_write(state->ssl, buffer, (int)(length > INT_MAX ? INT_MAX : length));
  if (wrote > 0) return wrote;
  int error = SSL_get_error(state->ssl, wrote);
  if (error == SSL_ERROR_WANT_READ || error == SSL_ERROR_WANT_WRITE) errno = EAGAIN;
  else errno = EIO;
  return -1;
}

static int hey_tls_openssl_pending(HeyTlsState *state) {
  return state->ssl ? SSL_pending(state->ssl) : 0;
}

static const HeyTlsSessionOps hey_tls_openssl_session_ops = {
  hey_tls_openssl_release, hey_tls_openssl_read, hey_tls_openssl_write, hey_tls_openssl_pending
};
#endif

struct HeyIoHandle {
  atomic_size_t refs;
  HeyIoKind io_kind;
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
  HeyBytesBacking *mapping_backing;
  size_t mapping_length;
  HeyTlsState *tls_state;
  /* Actor-owned-IO (v1, move-only): transfer_armed is set by Io.into_actor to authorize ONE actor-boundary
     crossing (the crossing MOVEs the OS resource into a fresh struct and poisons this one). poisoned marks a
     source whose fd/SSL* were moved out: any subsequent Io.* on it is a clean runtime error, never UB. */
  int transfer_armed;
  int poisoned;
  atomic_int shared_cross_thread;
};

/* Exact IEEE-754 decimal-to-f64 fast path (Clinger + Eisel-Lemire 128-bit for q in [-30, 30]).
 * Guaranteed 100% bit-identical to strtod; returns 0 on rare tie/extreme cases so caller falls back to strtod. */
static inline int hey_fast_decimal_to_f64(uint64_t mantissa, int exp10, int neg, double *out) {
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
static inline int hey_io_kind_is_actor_governed(HeyIoKind kind) {
  return kind == HEY_IO_SOCKET || kind == HEY_IO_LISTENER || kind == HEY_IO_TLS;
}

typedef struct HeyIoAsyncRequest HeyIoAsyncRequest;

typedef struct {
  HeyIoAsyncRequest *request;
  int fd;
  size_t entry_index;
  int cancel;
  int active;
} HeyIoReactorRegistration;

typedef struct {
  int fd;
  long source_index;
  short events;
  short revents;
  HeyValue handle;
  HeyIoReactorRegistration registration;
} HeyIoAsyncEntry;

struct HeyIoAsyncRequest {
  unsigned long id;
  HeyIoAsyncEntry *entries;
  size_t entry_count;
  int cancel_fd;
  short cancel_revents;
  HeyIoReactorRegistration cancel_registration;
  long timeout_ms;
  unsigned long long deadline_ns;
  HeyValue watcher;
  HeyValue tag;
  int registered;
  struct HeyIoAsyncRequest *next;
};

#if HEY_RT_IN_TLS_CRYPTO
static pthread_once_t hey_io_reactor_once = PTHREAD_ONCE_INIT;
static pthread_mutex_t hey_io_reactor_mutex = PTHREAD_MUTEX_INITIALIZER;
static HeyIoAsyncRequest *hey_io_reactor_pending_head = NULL;
static HeyIoAsyncRequest *hey_io_reactor_pending_tail = NULL;
static int hey_io_reactor_wake[2] = {-1, -1};
static int hey_io_reactor_queue = -1;
static pthread_t hey_io_reactor_thread;
static int hey_io_reactor_thread_started = 0;
static int hey_io_reactor_shutting_down = 0;
static size_t hey_io_reactor_registration_count = 0;
static size_t hey_io_reactor_peak_registrations = 0;
static unsigned long long hey_io_reactor_register_calls = 0;
static unsigned long long hey_io_reactor_unregister_calls = 0;
static unsigned long long hey_io_reactor_wait_calls = 0;
static unsigned long long hey_io_reactor_completions = 0;
static unsigned long hey_io_reactor_next_id = 1;
#endif

typedef void (*HeyWorkerTaskCompletionFn)(HeyValue result, void *context);
typedef void (*HeyWorkerTaskCancelFn)(void *context);

typedef struct HeyWorkerTask {
  HeyValue message;
  unsigned long long enqueued_ns;
  HeyWorkerTaskCompletionFn completion;
  HeyWorkerTaskCancelFn cancel;
  void *completion_context;
  struct HeyWorkerTask *next;
} HeyWorkerTask;

#define HEY_SCALE_DEMAND_RING_CAP 32

typedef struct HeyScaleDemandSample {
  unsigned long long ts_ns;
  long demand;
} HeyScaleDemandSample;

typedef struct HeyStatelessWorkerPool {
  unsigned long id;
  char *name;
  pthread_mutex_t mutex;
  HeyWorkerContextFn context_fn;
  void *context;
  HeyWorkerContextFreeFn context_free;
  HeyLlvmWorkerFn llvm_fn;
  long worker_count;
  long min_workers;
  long max_workers;
  long desired_workers;
  long capacity;
  HeyValue *actors;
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
  unsigned long long failed;
  unsigned long long rejected;
  unsigned long long queue_wait_total_ns;
  unsigned long long queue_wait_max_ns;
  int closed; struct HeyScaleDecisionLog *decision_log; /* the scaler's decision ring; NULL: not kept (one line: citations below keep their numbers) */
  HeyWorkerTask *head;
  HeyWorkerTask *tail;
  struct HeyStatelessWorkerPool *next;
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
  HeyScaleDemandSample demand_ring[HEY_SCALE_DEMAND_RING_CAP];
  long demand_head;
  long demand_count;
} HeyStatelessWorkerPool;

HEY_RT_INTERNAL void hey_actor_mark_system_hidden(HeyValue actor_val);
HEY_RT_INTERNAL void hey_jobs_mark_system_hidden(HeyValue job_desc);

HEY_RT_INTERNAL HeyValue hey_json_array_value_take(HeyJsonArray *array);
HEY_RT_INTERNAL HeyJsonArray *hey_json_array_new(void);
HEY_RT_INTERNAL void hey_array_append_cstr_range(HeyJsonArray *array, const char *start, size_t len);
HEY_RT_INTERNAL HeyValue hey_string_take(char *owned, size_t length);

/* Independent relaxed atomic statistics (no counter gates correctness). Every counter bumped once per value
 * or per map operation lives in the per-thread HeyAllocShard instead; see HEY_SHARD_STRING_VALUES. */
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
} HeyAllocStats;

extern HeyAllocStats hey_alloc_stats;
#if HEY_RT_IN_CORE
HEY_RT_GLOBAL uint64_t hey_fast_json_puts = 0;
HEY_RT_GLOBAL uint64_t hey_fast_array_appends = 0;
#else
HEY_RT_GLOBAL_DECL uint64_t hey_fast_json_puts;
HEY_RT_GLOBAL_DECL uint64_t hey_fast_array_appends;
#endif

#define HEY_ALLOC_STATS_FIELD_COUNT (sizeof(HeyAllocStats) / sizeof(_Atomic unsigned long long))

/* Cacheline-aligned per-thread shards: shared fetch-adds cost 18.7 ns/bump at 4 threads, 37.3 at 8, vs 0.02 with stats off; summed totals are eventually exact. */
#define HEY_ALLOC_SHARD_LINE 128  /* >= the 128B line on Apple silicon and the 64B line on x86-64 */
#define HEY_ALLOC_SHARD_COUNT 128 /* index 0 = shared fallback; 1..127 single-writer */

enum {
  HEY_SHARD_XMALLOC_CALLS = 0,
  HEY_SHARD_XMALLOC_BYTES,
  HEY_SHARD_STRDUP_CALLS,
  HEY_SHARD_STRDUP_BYTES,
  HEY_SHARD_CLONES,
  HEY_SHARD_RELEASES,
  HEY_SHARD_STRING_GROWS,  /* Track C: sole-owned string-append backing reallocs; a runaway count = the amortized fast path regressed to per-append growth. */
  /* Per-message counters live here, not in HeyAllocStats: a shared atomic bumped on every send was a cache line every worker fought over. */
  HEY_SHARD_MESSAGE_ALLOCS,
  HEY_SHARD_MESSAGE_REUSES,
  HEY_SHARD_MESSAGE_RETURNS,
  HEY_SHARD_SEND_CLONES,
  HEY_SHARD_SEND_MOVES,
  /* An actor's `scheduled` flag set and cleared: their difference is how many actors are queued or running. */
  HEY_SHARD_ACTOR_SCHEDULES,
  HEY_SHARD_ACTOR_UNSCHEDULES,
  /* Always counted, stats switch or not, because allocations() reports them to the program (specs 250, 365,
   * 645 and 1219 read them). They used to be shared atomics bumped on every String, Bytes value, append and
   * map read or write, so every worker thread doing ordinary map work fought over one cache line. */
  HEY_SHARD_STRING_VALUES,
  HEY_SHARD_BYTES_VALUES,
  HEY_SHARD_ARRAY_APPENDS,
  HEY_SHARD_JSON_GETS,
  HEY_SHARD_JSON_PUTS,
  HEY_SHARD_JSON_GET_KEY_FAST,
  HEY_SHARD_JSON_PUT_KEY_FAST,
  HEY_SHARD_JSON_HAS_KEY_FAST,
  HEY_SHARD_JSON_DELETE_KEY_FAST,
  /* The reuse-vs-copy OUTCOME of a mutating store, bumped ONLY by hey_rc_write_decision -- never at a
     call boundary, so "reached an _owned shim" can never be reported as "updated in place". Keep them
     separate and never sum them into json_puts, which counts both branches on purpose. */
#ifdef HEY_RUNTIME_TEST_HOOKS
  HEY_SHARD_JSON_WRITE_INPLACE,
  HEY_SHARD_JSON_WRITE_COW_COPY,
  /* THE COPY CENSUS, split by what a clone costs (607a review, concern 4). `clones` counts every
     hey_value_clone call; these say which of them copied nothing (scalar_copies), only bumped a reference
     count (retains), or duplicated payload (deep_copies, deep_copy_bytes: the storage a container or
     string copy duplicated, not counting what its elements retain). Gates' build only, and only under the
     same hey_alloc_stats_enabled test as `clones`, so the shipped runtime has no new code on these paths. */
  HEY_SHARD_SCALAR_COPIES,
  HEY_SHARD_RETAINS,
  HEY_SHARD_DEEP_COPIES,
  HEY_SHARD_DEEP_COPY_BYTES,
#endif
  /* Boxed value cells handed out and retired by the LLVM shims; made minus retired is the number still live, so a compiled loop that leaks a box per iteration shows up as a count that grows with the iteration count. */
  HEY_SHARD_BOXES_MADE,
  HEY_SHARD_BOXES_RETIRED,
  /* Heap String backings (SDS blocks) allocated and finally freed; made minus retired is the number still live, so a
     dropped String release in compiled code shows up as a live backing at exit. Permanent and short backings are
     static and never counted. */
  HEY_SHARD_STRING_BACKINGS_MADE,
  HEY_SHARD_STRING_BACKINGS_RETIRED,
  /* Compiled-code String releases (hey_llvm_string_release) by class: of an owner of a heap backing, or of a short or
     static String, which frees nothing. A deleted release of the second kind is invisible to every live count. */
  HEY_SHARD_STRING_RELEASES_OWNED,
  HEY_SHARD_STRING_RELEASES_UNOWNED,
  /* Map hash indexes built by hashing every key, and indexes a copied map took over from its source. */
  HEY_SHARD_JSON_INDEX_BUILDS,
  HEY_SHARD_JSON_INDEX_COPIES,
  HEY_SHARD_FIELD_COUNT
};

/* A whole number of lines, so no two threads' shards share one. */
#define HEY_ALLOC_SHARD_BYTES (HEY_ALLOC_SHARD_LINE * ((HEY_SHARD_FIELD_COUNT * sizeof(unsigned long long) + HEY_ALLOC_SHARD_LINE - 1) / HEY_ALLOC_SHARD_LINE))
typedef struct {
  _Alignas(HEY_ALLOC_SHARD_LINE) _Atomic unsigned long long fields[HEY_SHARD_FIELD_COUNT];
  char pad[HEY_ALLOC_SHARD_BYTES - HEY_SHARD_FIELD_COUNT * sizeof(unsigned long long)];
} HeyAllocShard;

_Static_assert(sizeof(HeyAllocShard) == HEY_ALLOC_SHARD_BYTES,
               "HeyAllocShard must occupy whole cachelines");
_Static_assert(_Alignof(HeyAllocShard) == HEY_ALLOC_SHARD_LINE,
               "HeyAllocShard must be cacheline-aligned");

#if defined(__ELF__) && (defined(__GNUC__) || defined(__clang__)) && \
    (!defined(__PIC__) || defined(__PIE__))
#define HEY_FAST_TLS 1
#define HEY_TLS_INITIAL_EXEC __attribute__((tls_model("initial-exec")))
#else
#define HEY_FAST_TLS 0
#define HEY_TLS_INITIAL_EXEC
#endif

#if HEY_RT_IN_CORE
HEY_RT_GLOBAL HeyAllocShard hey_alloc_shard0;
HEY_RT_GLOBAL _Atomic(HeyAllocShard *) hey_alloc_shards_extra = NULL;
HEY_RT_GLOBAL _Thread_local HeyAllocShard *hey_alloc_shard_tls HEY_TLS_INITIAL_EXEC = NULL;
HEY_RT_GLOBAL pthread_mutex_t hey_alloc_shard_mutex = PTHREAD_MUTEX_INITIALIZER;
HEY_RT_GLOBAL pthread_key_t hey_alloc_shard_key;
HEY_RT_GLOBAL pthread_once_t hey_alloc_shard_once = PTHREAD_ONCE_INIT;
HEY_RT_GLOBAL size_t hey_alloc_shard_next = 1;                       /* 0 is the shared fallback shard */
HEY_RT_GLOBAL size_t hey_alloc_shard_free[HEY_ALLOC_SHARD_COUNT];
HEY_RT_GLOBAL size_t hey_alloc_shard_free_count = 0;
HEY_RT_GLOBAL int hey_alloc_shard_key_ready = 0;
#else
HEY_RT_GLOBAL_DECL HeyAllocShard hey_alloc_shard0;
HEY_RT_GLOBAL_DECL _Atomic(HeyAllocShard *) hey_alloc_shards_extra;
HEY_RT_GLOBAL_DECL _Thread_local HeyAllocShard *hey_alloc_shard_tls HEY_TLS_INITIAL_EXEC;
HEY_RT_GLOBAL_DECL pthread_key_t hey_alloc_shard_key;
HEY_RT_GLOBAL_DECL int hey_alloc_shard_key_ready;
#endif

HEY_RT_INTERNAL HeyAllocShard *hey_alloc_shard_acquire(void);

/* Hot accessor: one thread-local read plus a never-taken branch; the cold path runs once per thread. On Darwin a
 * _Thread_local read is a call into dyld (_tlv_get_addr), measured at 3% of a map-heavy loop now that the
 * always-on counters live here, so Darwin reads the thread-specific slot instead, as the box free list does. */
static inline HeyAllocShard *hey_alloc_shard_local(void) {
#if defined(__APPLE__)
  HeyAllocShard *shard = __atomic_load_n(&hey_alloc_shard_key_ready, __ATOMIC_ACQUIRE) ? (HeyAllocShard *)pthread_getspecific(hey_alloc_shard_key) : NULL;
#else
  HeyAllocShard *shard = hey_alloc_shard_tls;
#endif
  if (__builtin_expect(shard == NULL, 0)) shard = hey_alloc_shard_acquire();
  return shard;
}

static inline void hey_alloc_shard_bump(HeyAllocShard *shard, int field, unsigned long long amount) {
  _Atomic unsigned long long *slot = &shard->fields[field];
  if (__builtin_expect(shard == &hey_alloc_shard0, 0)) {
    /* Shared fallback: exact but contended (see HEY_ALLOC_SHARD_COUNT above) */
    atomic_fetch_add_explicit(slot, amount, memory_order_relaxed);
    return;
  }
  atomic_store_explicit(slot, atomic_load_explicit(slot, memory_order_relaxed) + amount,
                        memory_order_relaxed);
}

/* Count one event on this thread's shard: a load and a store to a line no other thread writes. */
static inline void hey_alloc_count(int field) {
  if (__builtin_expect(atomic_load_explicit(&hey_concurrent_user_threads, memory_order_relaxed) == 0, 1)) {
    _Atomic unsigned long long *slot = &hey_alloc_shard0.fields[field];
    atomic_store_explicit(slot, atomic_load_explicit(slot, memory_order_relaxed) + 1, memory_order_relaxed);
    return;
  }
  hey_alloc_shard_bump(hey_alloc_shard_local(), field, 1);
}

/* The actor work counters (HEY_SHARD_ACTOR_SCHEDULES and _UNSCHEDULES) are published with release stores, so the
 * exit drain's acquire reads see a schedule whenever they see the unschedule that followed it. */
static inline void hey_alloc_count_published(int field) {
  HeyAllocShard *shard = hey_alloc_shard_local();
  _Atomic unsigned long long *slot = &shard->fields[field];
  if (__builtin_expect(shard == &hey_alloc_shard0, 0)) { atomic_fetch_add_explicit(slot, 1, memory_order_release); return; }
  atomic_store_explicit(slot, atomic_load_explicit(slot, memory_order_relaxed) + 1, memory_order_release);
}

HEY_RT_INTERNAL_HELPER unsigned long long hey_alloc_shard_total_acquire(int field) {
  unsigned long long total = atomic_load_explicit(&hey_alloc_shard0.fields[field], memory_order_acquire);
  HeyAllocShard *extra = atomic_load_explicit(&hey_alloc_shards_extra, memory_order_acquire);
  if (extra) {
    for (size_t i = 0; i < HEY_ALLOC_SHARD_COUNT - 1u; i++) total += atomic_load_explicit(&extra[i].fields[field], memory_order_acquire);
  }
  if (field == HEY_SHARD_JSON_PUTS) total += hey_fast_json_puts;
  else if (field == HEY_SHARD_ARRAY_APPENDS) total += hey_fast_array_appends;
  return total;
}

/* Sum one logical counter across every shard. See the READ STALENESS note */
HEY_RT_INTERNAL_HELPER unsigned long long hey_alloc_shard_total(int field) {
  unsigned long long total = atomic_load_explicit(&hey_alloc_shard0.fields[field], memory_order_relaxed);
  HeyAllocShard *extra = atomic_load_explicit(&hey_alloc_shards_extra, memory_order_acquire);
  if (extra) {
    for (size_t i = 0; i < HEY_ALLOC_SHARD_COUNT - 1u; i++) {
      total += atomic_load_explicit(&extra[i].fields[field], memory_order_relaxed);
    }
  }
  if (field == HEY_SHARD_JSON_PUTS) total += hey_fast_json_puts;
  else if (field == HEY_SHARD_ARRAY_APPENDS) total += hey_fast_array_appends;
  return total;
}

HEY_RT_INTERNAL void hey_alloc_stats_add(_Atomic unsigned long long *field, unsigned long long amount);
HEY_RT_INTERNAL HeyJsonObject *hey_json_object_new(void);
HEY_RT_INTERNAL void hey_json_object_set_take(HeyJsonObject *object, const char *key, HeyValue value);
HEY_RT_INTERNAL HeyValue hey_json_value_take(HeyJsonObject *object);


/* The global injection queue: ready actors handed in by threads that are not pool workers (the main program, thread-model actors, IO threads) and the overflow of a full worker run queue. A mutex is fine here because a worker drains it in batches and only touches it when its own queue is empty. */
typedef struct {
  pthread_mutex_t mutex;
  HeyActor **items;  /* ring buffer; grows under the mutex */
  size_t capacity;
  size_t first;
  atomic_size_t depth;
  unsigned long long enqueued;
  unsigned long long dequeued;
  unsigned long long steals;
} HeyWorkerQueue;

/* One worker's run queue: a fixed ring that only its owner pushes to, popped by the owner and stolen from by other workers with a compare-and-swap on `head` (the Go runtime's runq design). `runnext` holds the actor most recently made ready by this worker, so a reply runs next while its message is still in cache. head and tail sit on separate cache lines because thieves write head while the owner writes tail. */
/* Far larger than Go's and Tokio's rings: with thousands of runnable actors per worker (many independent ping-pong pairs), a small ring overflowed into the mutex-guarded injection queue on most turns, and that mutex became the hottest point of the scheduler. */
#define HEY_RUNQ_SIZE 4096u
#define HEY_RUNQ_LINE 128
typedef struct {
  _Alignas(HEY_RUNQ_LINE) _Atomic unsigned int head;
  _Alignas(HEY_RUNQ_LINE) _Atomic unsigned int tail;
  _Atomic(HeyActor *) runnext;
  _Atomic(HeyActor *) buf[HEY_RUNQ_SIZE];
} HeyRunQueue;

enum {
  HEY_WORKER_RUNNING = 0,
  HEY_WORKER_SPINNING = 1,
  HEY_WORKER_PARKED = 2
};

typedef struct HeyWorkerStart {
  /* Each slot starts on its own cache line and so is padded to whole lines: the owner writes tick, turn_seq and state on every turn, and a neighbour sharing the line would pay for each write. */
  _Alignas(HEY_RUNQ_LINE) size_t index;
  unsigned long long rng_state;
  unsigned int failed_probe_rounds;
  unsigned int tick;
  unsigned int runnext_streak;
  size_t steal_probe_limit;
  atomic_int state;
  /* Bumped by the owner at the start of every actor turn; the monitor thread reads it to tell a long turn from a series of short ones. */
  atomic_uint turn_seq;
  atomic_ullong processed;
  /* Single-writer statistics (relaxed); only bumped when HEY_SCHEDULER_STATS or HEY_SCHEDULER_PROFILE is set. */
  atomic_ullong enqueued;
  atomic_ullong dequeued;
  atomic_ullong steals;
  /* Parking. A parked worker sleeps on its OWN condition variable, so waking one worker never touches the others. `spinning` is this worker's share of hey_worker_pool.nspinning; `woken_spinning` is set by the waker, under the pool mutex, when it counted this worker as a spinner on its behalf. */
  pthread_mutex_t park_mutex;
  pthread_cond_t park_cond;
  int notified;
  int spinning;
  int woken_spinning;
  int idle_listed;
  int park_poll_fd;
  int park_wake_fd;
  struct HeyWorkerStart *next_idle;
  /* Cross-worker timer stealing & 10 ms cooperative loop preemption state. */
  pthread_mutex_t bind_mutex;
  void *bound_fibers;
  _Atomic uintptr_t *bound_guard;
  _Atomic int *bound_reason;
  _Atomic(HeyActor *) running_actor;
  atomic_int preempt_armed;
  atomic_int stop_armed;
  atomic_ullong earliest_stealable_wake_ns;
  atomic_ullong earliest_any_wake_ns;
} HeyWorkerStart;

/* An OS thread that can carry a worker slot. Slots (HeyWorkerStart: run queue, parking) are fixed at one per core; threads are not: a thread that is about to block in an actor (sleep) hands its slot to a spare thread, so the core keeps running other actors, and becomes a spare itself once its turn ends (the Go runtime's handoff of a P when an M blocks). */
typedef struct HeyWorkerThread {
  pthread_t thread;
  pthread_mutex_t mutex;
  pthread_cond_t cond;
  size_t assigned;
  int has_assignment;
  struct HeyWorkerThread *next_spare;
  struct HeyWorkerThread *next_all;
} HeyWorkerThread;

typedef struct {
  pthread_mutex_t mutex;          /* start/shutdown, the idle-worker list and the thread lists; never taken on the per-message path */
  pthread_cond_t cond;
  HeyWorkerThread *all_threads;
  HeyWorkerThread *spare_threads;
  size_t thread_total;            /* threads started, joined at shutdown */
  size_t live_threads;            /* threads not yet ended; bounded by max_threads */
  size_t spare_count;
  size_t max_threads;
  atomic_ullong handoffs;
  atomic_ullong inline_turns;
  atomic_ullong hog_warnings;
  atomic_ullong turn_timeout_ns;
  HeyWorkerStart *starts;
  HeyRunQueue *runqs;
  HeyWorkerQueue injection;
  size_t thread_count;
  size_t spawned_slots;           /* slots backed by a live/parked OS thread (guarded by mutex) */
  int started;
  atomic_int shutting_down;
  atomic_size_t next_queue;
  HeyWorkerStart *idle_list;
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
  /* The monitor thread (see hey_worker_monitor_main): rescues actors queued behind a turn that runs or blocks for long. */
  pthread_t monitor_thread;
  pthread_mutex_t monitor_mutex;
  pthread_cond_t monitor_cond;
  int monitor_started;
  atomic_ullong monitor_rescues;
  atomic_ullong backpressure_waits;  /* counted only when HEY_SCHEDULER_STATS or HEY_SCHEDULER_PROFILE is set */
  atomic_ullong unrun_receiver_waits;  /* likewise: senders that stopped for a queued receiver that was not running (hey_send_note_unrun) */
  atomic_size_t stealable_sleepers;  /* fast-path count of parked pure-sleep fibers eligible for cross-worker stealing */
} HeyWorkerPool;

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
} HeySchedulerProfile;

#if HEY_RT_IN_ACTORS_JOBS
static HeyWorkerPool hey_worker_pool = {
  .mutex = PTHREAD_MUTEX_INITIALIZER,
  .cond = PTHREAD_COND_INITIALIZER,
  .next_queue = ATOMIC_VAR_INIT(0)
};
/* A synchronous local call is an external ingress boundary, never an actor suspension. */
static _Thread_local HeyActor *hey_current_actor = NULL;
#endif
extern atomic_int hey_concurrent_user_threads;
#if HEY_RT_IN_CORE
HEY_RT_GLOBAL int hey_scheduler_profile_enabled = 0;
HEY_RT_GLOBAL HeySchedulerProfile hey_scheduler_profile = {0};
HEY_RT_GLOBAL _Thread_local size_t hey_current_worker_index = SIZE_MAX;
#else
HEY_RT_GLOBAL_DECL int hey_scheduler_profile_enabled;
HEY_RT_GLOBAL_DECL HeySchedulerProfile hey_scheduler_profile;
HEY_RT_GLOBAL_DECL _Thread_local size_t hey_current_worker_index;
#endif

HEY_RT_INTERNAL_HELPER void hey_scheduler_profile_reset(void) {
  atomic_store_explicit(&hey_scheduler_profile.registry_lock_wait_ns, 0, memory_order_relaxed);
  atomic_store_explicit(&hey_scheduler_profile.registry_lock_acquires, 0, memory_order_relaxed);
  atomic_store_explicit(&hey_scheduler_profile.registry_nodes_scanned, 0, memory_order_relaxed);
  atomic_store_explicit(&hey_scheduler_profile.mailbox_lock_wait_ns, 0, memory_order_relaxed);
  atomic_store_explicit(&hey_scheduler_profile.mailbox_lock_acquires, 0, memory_order_relaxed);
  atomic_store_explicit(&hey_scheduler_profile.mailbox_enqueues, 0, memory_order_relaxed);
  atomic_store_explicit(&hey_scheduler_profile.mailbox_chain_publishes, 0, memory_order_relaxed);
  atomic_store_explicit(&hey_scheduler_profile.fiber_timer_parks, 0, memory_order_relaxed);
  atomic_store_explicit(&hey_scheduler_profile.fiber_timer_insert_compares, 0, memory_order_relaxed);
  atomic_store_explicit(&hey_scheduler_profile.mailbox_dequeues, 0, memory_order_relaxed);
  atomic_store_explicit(&hey_scheduler_profile.message_pool_lock_wait_ns, 0, memory_order_relaxed);
  atomic_store_explicit(&hey_scheduler_profile.message_pool_lock_acquires, 0, memory_order_relaxed);
  atomic_store_explicit(&hey_scheduler_profile.message_allocations, 0, memory_order_relaxed);
  atomic_store_explicit(&hey_scheduler_profile.message_reuses, 0, memory_order_relaxed);
  atomic_store_explicit(&hey_scheduler_profile.message_returns, 0, memory_order_relaxed);
  atomic_store_explicit(&hey_scheduler_profile.queue_lock_wait_ns, 0, memory_order_relaxed);
  atomic_store_explicit(&hey_scheduler_profile.queue_lock_acquires, 0, memory_order_relaxed);
  atomic_store_explicit(&hey_scheduler_profile.local_queue_pops, 0, memory_order_relaxed);
  atomic_store_explicit(&hey_scheduler_profile.steal_attempts, 0, memory_order_relaxed);
  atomic_store_explicit(&hey_scheduler_profile.steal_lock_attempts, 0, memory_order_relaxed);
  atomic_store_explicit(&hey_scheduler_profile.steal_empty_skips, 0, memory_order_relaxed);
  atomic_store_explicit(&hey_scheduler_profile.steal_successes, 0, memory_order_relaxed);
  atomic_store_explicit(&hey_scheduler_profile.steal_probe_rounds, 0, memory_order_relaxed);
  atomic_store_explicit(&hey_scheduler_profile.steal_full_sweeps, 0, memory_order_relaxed);
  atomic_store_explicit(&hey_scheduler_profile.steal_batches, 0, memory_order_relaxed);
  atomic_store_explicit(&hey_scheduler_profile.stolen_actors, 0, memory_order_relaxed);
  atomic_store_explicit(&hey_scheduler_profile.injection_enqueues, 0, memory_order_relaxed);
  atomic_store_explicit(&hey_scheduler_profile.injection_drains, 0, memory_order_relaxed);
  atomic_store_explicit(&hey_scheduler_profile.injection_actors, 0, memory_order_relaxed);
  atomic_store_explicit(&hey_scheduler_profile.park_events, 0, memory_order_relaxed);
  atomic_store_explicit(&hey_scheduler_profile.yield_events, 0, memory_order_relaxed);
  atomic_store_explicit(&hey_scheduler_profile.state_transitions, 0, memory_order_relaxed);
  atomic_store_explicit(&hey_scheduler_profile.actor_turns, 0, memory_order_relaxed);
  atomic_store_explicit(&hey_scheduler_profile.actor_turn_runtime_ns, 0, memory_order_relaxed);
  atomic_store_explicit(&hey_scheduler_profile.value_clone_calls, 0, memory_order_relaxed);
  atomic_store_explicit(&hey_scheduler_profile.value_release_calls, 0, memory_order_relaxed);
  atomic_store_explicit(&hey_scheduler_profile.deep_value_clones, 0, memory_order_relaxed);
  atomic_store_explicit(&hey_scheduler_profile.refcount_value_clones, 0, memory_order_relaxed);
}


#if HEY_RT_IN_CORE
HEY_RT_GLOBAL pthread_mutex_t hey_stdout_mutex = PTHREAD_MUTEX_INITIALIZER;
#ifdef HEY_RUNTIME_TEST_HOOKS
HEY_RT_GLOBAL int hey_alloc_stats_enabled = 0;
HEY_RT_GLOBAL int hey_rc_assert_enabled = 0;
HEY_RT_GLOBAL int hey_rc_cow_force_shared = 0;
HEY_RT_GLOBAL int hey_violate_cow_uniqueness_enabled = 0;
HEY_RT_GLOBAL int hey_violate_value_semantics_enabled = 0;
#endif
HEY_RT_GLOBAL int hey_stats_enabled = 0;
HEY_RT_GLOBAL int hey_opt_profile_enabled = 0;
HEY_RT_GLOBAL int hey_violate_box_isolation_enabled = 0;
HEY_RT_GLOBAL _Thread_local int hey_unit_failed_reason = HEY_UNIT_REASON_NONE;
HEY_RT_GLOBAL _Atomic int hey_count_errors = 0;
HEY_RT_GLOBAL _Thread_local int hey_runtime_error_silence_depth = 0;
HEY_RT_GLOBAL pthread_mutex_t hey_argv_mutex = PTHREAD_MUTEX_INITIALIZER;
HEY_RT_GLOBAL int hey_argc_snapshot = 0;
HEY_RT_GLOBAL char **hey_argv_snapshot = NULL;
HEY_RT_GLOBAL atomic_int hey_error_count_value = ATOMIC_VAR_INIT(0);
HEY_RT_GLOBAL _Thread_local char hey_thread_error_message[256];
HEY_RT_GLOBAL _Thread_local char *hey_thread_error_full;
HEY_RT_GLOBAL _Thread_local size_t hey_thread_error_length;
HEY_RT_GLOBAL _Thread_local HeyFailureKind hey_thread_error_kind;
HEY_RT_GLOBAL pthread_once_t hey_error_key_once = PTHREAD_ONCE_INIT;
HEY_RT_GLOBAL pthread_key_t hey_error_key;
#else
HEY_RT_GLOBAL_DECL pthread_mutex_t hey_stdout_mutex;
#ifdef HEY_RUNTIME_TEST_HOOKS
HEY_RT_GLOBAL_DECL int hey_alloc_stats_enabled;
HEY_RT_GLOBAL_DECL int hey_rc_assert_enabled;
HEY_RT_GLOBAL_DECL int hey_rc_cow_force_shared;
HEY_RT_GLOBAL_DECL int hey_violate_cow_uniqueness_enabled;
HEY_RT_GLOBAL_DECL int hey_violate_value_semantics_enabled;
#endif
HEY_RT_GLOBAL_DECL int hey_stats_enabled;
HEY_RT_GLOBAL_DECL int hey_opt_profile_enabled;
HEY_RT_GLOBAL_DECL int hey_violate_box_isolation_enabled;
HEY_RT_GLOBAL_DECL _Thread_local int hey_unit_failed_reason;
HEY_RT_GLOBAL_DECL _Atomic int hey_count_errors;
HEY_RT_GLOBAL_DECL _Thread_local int hey_runtime_error_silence_depth;
HEY_RT_GLOBAL_DECL pthread_mutex_t hey_argv_mutex;
HEY_RT_GLOBAL_DECL int hey_argc_snapshot;
HEY_RT_GLOBAL_DECL char **hey_argv_snapshot;
HEY_RT_GLOBAL_DECL atomic_int hey_error_count_value;
HEY_RT_GLOBAL_DECL _Thread_local char hey_thread_error_message[256];
HEY_RT_GLOBAL_DECL _Thread_local char *hey_thread_error_full;
HEY_RT_GLOBAL_DECL _Thread_local size_t hey_thread_error_length;
HEY_RT_GLOBAL_DECL _Thread_local HeyFailureKind hey_thread_error_kind;
HEY_RT_GLOBAL_DECL pthread_once_t hey_error_key_once;
HEY_RT_GLOBAL_DECL pthread_key_t hey_error_key;
#endif
#ifndef HEY_RUNTIME_TEST_HOOKS
enum { hey_alloc_stats_enabled = 0, hey_rc_assert_enabled = 0, hey_violate_value_semantics_enabled = 0 };
#endif

HEY_RT_INTERNAL_HELPER void hey_stdout_flush_before_diagnostic(void) {
  fflush(stdout);
}
HEY_RT_INTERNAL void hey_opt_profile_init_from_env(void);
HEY_RT_INTERNAL void hey_opt_profile_report_once(int free_live);
HEY_RT_INTERNAL void hey_opt_note_cow_copy(size_t copied_bytes, uintptr_t caller_pc);
HEY_RT_INTERNAL void hey_opt_note_ic_miss(uintptr_t ic_addr, uintptr_t caller_pc,
                                          uint32_t shape_id, const char *field_key,
                                          size_t field_key_len);
HEY_RT_INTERNAL void hey_opt_note_box_sample_slow(HeyOptThreadSketch *sk,
                                                  int64_t *countdown_ptr,
                                                  uintptr_t caller_pc);
HEY_RT_INTERNAL_HELPER void hey_error_buffer_destroy(void *buffer) {
  /* POSIX clears the key before this callback. Another TLS destructor can
   * report a fresh error afterward: do not leave its previous owner dangling. */
  if (hey_thread_error_full == buffer) {
    hey_thread_error_full = NULL;
    hey_thread_error_length = 0;
  }
  free(buffer);
}
HEY_RT_INTERNAL_HELPER void hey_error_key_initialize(void) {
  if (pthread_key_create(&hey_error_key, hey_error_buffer_destroy) != 0) {
    fputs("hey: could not allocate thread error owner\n", stderr); abort();
  }
}
HEY_RT_INTERNAL_HELPER void hey_runtime_error_buffer_clear(void) {
  if (!hey_thread_error_full) return;
  if (pthread_setspecific(hey_error_key, NULL) != 0) {
    /* A registered pointer remains owned by its key; never free it twice. */
    fputs("hey: could not detach thread error owner\n", stderr); abort();
  }
  free(hey_thread_error_full);
  hey_thread_error_full = NULL;
  hey_thread_error_length = 0;
}

#if defined(_WIN32)
#define HEY_RUNTIME_RECOVERY_JUMP(recovery) longjmp((recovery)->jump, 1)
#else
#define HEY_RUNTIME_RECOVERY_JUMP(recovery) HEY_RUNTIME_RECOVERY_LONGJMP(recovery)
#endif
/* I4-a2 forward decls: the borrowed readers run the same lookup on the ORIGINAL box and still return a fresh clone of the element */
HEY_RT_INTERNAL HeyValue hey_json_get_key_borrowed(const HeyValue *object, const char *key);
HEY_RT_INTERNAL HeyValue hey_json_get_borrowed(const HeyValue *collection, const HeyValue *key);
HEY_RT_INTERNAL int hey_int_index_size_borrowed(const HeyValue *key, size_t *position);
/* <NEXT-SPEC>: `has` dispatches on receiver kind and key runtime type; both lanes share this one body so they cannot drift (standing rule 25) */
HEY_RT_INTERNAL int hey_json_has_borrowed(const HeyValue *collection, const HeyValue *key);
HEY_RT_INTERNAL void hey_worker_pool_shutdown(void);
HEY_RT_INTERNAL void hey_stateless_worker_pools_prepare_shutdown(void);
HEY_RT_INTERNAL void hey_stateless_worker_scaler_shutdown(void);
HEY_RT_INTERNAL void hey_stateless_worker_pools_cleanup(void);
HEY_RT_INTERNAL void hey_named_jobs_cleanup(void);
HEY_RT_INTERNAL void hey_named_job_retry_shutdown(void);
HEY_RT_INTERNAL void hey_scheduler_report_if_enabled(void);
HEY_RT_INTERNAL void hey_io_reactor_shutdown(void);
HEY_RT_INTERNAL void hey_actor_free_joined(HeyActor *actor);
HEY_RT_INTERNAL void hey_actor_release_joined_payload(HeyActor *actor);
HEY_RT_INTERNAL void hey_actor_link_monitor_shutdown(void);
HEY_RT_INTERNAL void hey_actor_enqueue(HeyActor *actor, HeyValue message);
HEY_RT_INTERNAL int hey_actor_enqueue_by_pid(unsigned long pid, HeyValue message);
HEY_RT_INTERNAL int hey_safepoint_preempt_arm(_Atomic uintptr_t *guard, _Atomic int *reason);
HEY_RT_INTERNAL void hey_safepoint_preempt_disarm(_Atomic uintptr_t *guard, _Atomic int *reason, int clear_flag);
HEY_RT_INTERNAL void hey_fiber_preempt_yield(void);
/* Every listening socket gets one accept-queue depth. An undersized queue drops handshakes (connect stalls) and,
 * on macOS, resets established connections before accept() returns them, so a burst or brief stall loses requests. */
#define HEY_LISTEN_BACKLOG 128

/* I5 stage (b): the thread-handoff / shared-state isolating copy, defined beside hey_value_clone */
HEY_RT_INTERNAL HeyValue hey_value_copy_isolated(HeyValue value);
HEY_RT_INTERNAL void hey_link_propagate_exit(unsigned long pid, const char *reason);
HEY_RT_INTERNAL HeyValue hey_actor_spawn_pooled_llvm_values_internal(const char *name, int model, void *step, size_t count, HeyValue values[]);

HEY_RT_INTERNAL void *hey_xmalloc(size_t size);
HEY_RT_INTERNAL size_t hey_default_worker_count(void);
HEY_RT_INTERNAL int hey_wait_fd_readable(int fd, long timeout_ms);
HEY_RT_INTERNAL int hey_wait_fd_writable(int fd, long timeout_ms);
HEY_RT_INTERNAL int hey_write_all_fd_cstr(int fd, const char *data, size_t len);
HEY_RT_INTERNAL int hey_net_fd_from_value(HeyValue value);
HEY_RT_INTERNAL long hey_object_field_int(HeyValue object, const char *key, long fallback);


/* The counting halves stay out of line; the gate test is inlined into every allocation. */
__attribute__((noinline)) static void hey_alloc_note_xmalloc_counted(size_t size) {
  HeyAllocShard *shard = hey_alloc_shard_local();
  hey_alloc_shard_bump(shard, HEY_SHARD_XMALLOC_CALLS, 1);
  hey_alloc_shard_bump(shard, HEY_SHARD_XMALLOC_BYTES, (unsigned long long)size);
}

__attribute__((noinline)) static void hey_alloc_note_strdup_counted(size_t size) {
  HeyAllocShard *shard = hey_alloc_shard_local();
  hey_alloc_shard_bump(shard, HEY_SHARD_STRDUP_CALLS, 1);
  hey_alloc_shard_bump(shard, HEY_SHARD_STRDUP_BYTES, (unsigned long long)size);
}

static inline void hey_alloc_note_xmalloc(size_t size) {
  /* Hot path on every hey_xmalloc; gated, and when ON both bumps land on THIS THREAD'S shard -- no shared cacheline, no RMW */
  if (__builtin_expect(hey_alloc_stats_enabled, 0)) hey_alloc_note_xmalloc_counted(size);
}

static inline void hey_alloc_note_strdup(size_t size) {
  if (__builtin_expect(hey_alloc_stats_enabled, 0)) hey_alloc_note_strdup_counted(size);
}


typedef struct {
  char *data;
  size_t length;
  size_t capacity;
  /* Bytes reserved in front of data: 0 for a plain buffer (data is the allocation), the SDS header size for
   * a buffer that finishes as an SDS String (hey_buffer_init_sds / hey_buffer_finish_sds). */
  size_t prefix;
} HeyBuffer;




/* Privatized internal runtime helpers (removed from public hey_runtime.h) */
HEY_RT_INTERNAL int hey_value_is_actor_init(HeyValue value);
HEY_RT_INTERNAL HeyValue hey_actor_arg_clone(void *arg, size_t index);
HEY_RT_INTERNAL void hey_actor_arg_set(void *arg, size_t index, HeyValue value);
HEY_RT_INTERNAL void hey_actor_args_release(void *arg);

/* Cross-unit internal PAL & runtime forward declarations */
HEY_RT_INTERNAL void hey_rc_assert_acyclic(const void *parent_header, HeyValue child,
                                  const char *site);
HEY_RT_INTERNAL int hey_rc_count_is_unique(size_t refs);
HEY_RT_INTERNAL int hey_rc_object_is_unique(const HeyJsonObject *object);
HEY_RT_INTERNAL int hey_rc_array_is_unique(const HeyJsonArray *array);
HEY_RT_INTERNAL void hey_box_pool_thread_end(void *pool);
HEY_RT_INTERNAL void hey_box_cell_retire(HeyValue *box);
HEY_RT_INTERNAL void *hey_small_take(size_t bytes);
HEY_RT_INTERNAL void hey_small_give(void *block, size_t bytes);
HEY_RT_INTERNAL void hey_box_isolation_violation_touch(void);
HEY_RT_INTERNAL int hey_string_clone_is_bump(void);
HEY_RT_INTERNAL void hey_alloc_stats_add(_Atomic unsigned long long *field, unsigned long long amount);
HEY_RT_INTERNAL void hey_alloc_shard_bind_thread(void);
HEY_RT_INTERNAL char *hey_strdup(const char *value);
HEY_RT_INTERNAL void *hey_xmalloc(size_t size);
HEY_RT_INTERNAL void *hey_xrealloc(void *ptr, size_t size);
HEY_RT_INTERNAL int hey_hex_nibble(char c);
HEY_RT_INTERNAL char *hey_bytes_to_hex(const unsigned char *data, size_t length);
HEY_RT_INTERNAL int hey_bytes_are_utf8(const unsigned char *data, size_t length);
HEY_RT_INTERNAL unsigned long long hey_now_ns(void);
HEY_RT_INTERNAL HeyValue hey_result_make(int ok, HeyValue value, HeyValue error, HeyValue code);
HEY_RT_INTERNAL HeyValue hey_result_ok_take(HeyValue value);
HEY_RT_INTERNAL HeyValue hey_result_error_with_value_take(const char *code, const char *message, HeyValue value);
HEY_RT_INTERNAL HeyValue hey_result_error_cstr(const char *code, const char *message);
HEY_RT_INTERNAL void *hey_region_carve_object(size_t bytes);
HEY_RT_INTERNAL void *hey_region_carve_aux_for(const void *owner_hdr, size_t bytes);
HEY_RT_INTERNAL void *hey_region_carve_zero_rc_box(void);
HEY_RT_INTERNAL void *hey_region_carve_zero_rc_bytes(size_t aligned_bytes, void **out_slab, size_t *out_slab_size);
#define HEY_REGION_CHUNK_SHIFT 21u
#define HEY_REGION_CHUNK_BYTES ((size_t)1 << HEY_REGION_CHUNK_SHIFT) /* 2 MiB aligned TLS bump slab */
HEY_RT_INTERNAL void *hey_region_carve_arena_zrc(void *arena_ptr, size_t aligned_bytes, void **out_slab, size_t *out_slab_size);
HEY_RT_INTERNAL int hey_region_owns_box_cell(const void *box);
HEY_RT_INTERNAL void hey_region_object_died(const void *object);
HEY_RT_INTERNAL void *hey_region_current_opaque(void);
HEY_RT_INTERNAL void hey_region_unwind_to(void *saved);
HEY_RT_INTERNAL void *hey_region_push_turn(void);
HEY_RT_INTERNAL void hey_region_pop_turn(void *region);
typedef struct HeyRegionSuspend {
  void *active;
  uint32_t zero_rc_depth;
} HeyRegionSuspend;
HEY_RT_INTERNAL HeyRegionSuspend hey_region_suspend_begin(void);
HEY_RT_INTERNAL void hey_region_suspend_end(HeyRegionSuspend saved);
HEY_RT_INTERNAL void hey_region_fiber_clean(void);
HEY_RT_INTERNAL void hey_arena_shutdown(void);
HEY_RT_INTERNAL HeyValue hey_region_promote_value(HeyValue value);
HEY_RT_INTERNAL void hey_region_stats_enable(int enabled);
HEY_RT_INTERNAL void hey_region_stats_report(void);
HEY_RT_INTERNAL HeyJsonObject *hey_json_object_new(void);
HEY_RT_INTERNAL void hey_json_object_promote_borrowed_keys(HeyJsonObject *object);
HEY_RT_INTERNAL int hey_json_object_entries_inline(const HeyJsonObject *object);
HEY_RT_INTERNAL void hey_json_object_unshape(HeyJsonObject *object);
HEY_RT_INTERNAL HeyJsonPair *hey_json_object_grow_entries(HeyJsonObject *object, size_t capacity);
HEY_RT_INTERNAL void hey_json_object_reserve(HeyJsonObject *object, size_t needed);
HEY_RT_INTERNAL void hey_json_index_copy_into(HeyJsonObject *copy, const HeyJsonHashIndex *source_index);
HEY_RT_INTERNAL void hey_value_share_immortal(HeyValue *value);
HEY_RT_INTERNAL HeyValue hey_value_isolate_owned(HeyValue value);
HEY_RT_INTERNAL void hey_runtime_error_take_range(HeyFailureKind kind, char *message, size_t length);
HEY_RT_INTERNAL char *hey_runtime_failure_reason(void);
HEY_RT_INTERNAL void *hey_unit_deadline_park(void);
HEY_RT_INTERNAL void hey_unit_deadline_resume(void *handle);
HEY_RT_INTERNAL void *hey_unit_deadline_begin_cancelable(unsigned long long timeout_ns);
HEY_RT_INTERNAL void *hey_unit_deadline_begin_at(unsigned long long timeout_ns, unsigned long long now_ns);
HEY_RT_INTERNAL void hey_unit_deadline_arm_cancel_after(void *handle, unsigned long long grace_ns, int reason);
HEY_RT_INTERNAL int hey_safepoint_interrupt_arm(_Atomic uintptr_t *guard, _Atomic int *reason, int why);
HEY_RT_INTERNAL void hey_safepoint_interrupt_disarm(_Atomic int *reason, int expected_why, int clear_flag);
void hey_unit_fail_reason(int reason, uint32_t site);
HEY_RT_INTERNAL int hey_ascii_strncasecmp(const char *a, const char *b, size_t n);
HEY_RT_INTERNAL char *hey_web_owned_string_key(HeyValue object, const char *key);
HEY_RT_INTERNAL long hey_web_int_key_or(HeyValue object, const char *key, long fallback);
HEY_RT_INTERNAL const HeyValue *hey_web_borrow_key_ref(HeyValue object, const char *key);
HEY_RT_INTERNAL const char *hey_web_borrow_string_key(HeyValue object, const char *key,
                                             char scratch[13], int *valid);
HEY_RT_INTERNAL const char *hey_web_report_string_key(HeyValue object, const char *key,
                                             char scratch[13], int *valid);
HEY_RT_INTERNAL HeyValue hey_json_put_key_sds(HeyValue collection, const char *key, HeyValue value);
HEY_RT_INTERNAL HeyValue hey_json_put_key_owned_static(HeyValue collection, const char *key, HeyValue value);
HEY_RT_INTERNAL HeyValue hey_json_put_owned(HeyValue collection, HeyValue key, HeyValue value);
HEY_RT_INTERNAL void hey_string_cap_require(size_t length);
HEY_RT_INTERNAL HeyStringBacking *hey_string_backing_new_uninit(size_t length);
HEY_RT_INTERNAL HeyStringBacking *hey_string_backing_new_owned(const char *text, size_t length);
HEY_RT_INTERNAL void hey_string_backing_retain(HeyStringBacking *backing);
HEY_RT_INTERNAL void hey_string_backing_release(HeyStringBacking *backing);
HEY_RT_INTERNAL HeyStringBacking *hey_string_backing_grow(HeyStringBacking *backing, size_t need);
HEY_RT_INTERNAL void hey_runtime_owner_recovery_push(HeyRuntimeRecovery *recovery);
HEY_RT_INTERNAL void hey_runtime_owner_recovery_pop(HeyRuntimeRecovery *recovery);
HEY_RT_INTERNAL HeyValue hey_value_copy_isolated(HeyValue value);
HEY_RT_INTERNAL HeyValue hey_string_from_str_owned(HeyStr owned);
HEY_RT_INTERNAL HeyValue hey_string_from_backing(HeyStringBacking *backing, size_t offset, size_t length, int retain);
HEY_RT_INTERNAL void hey_buffer_init_sds(HeyBuffer *buffer);
HEY_RT_INTERNAL char *hey_buffer_finish_sds(HeyBuffer *buffer);
HEY_RT_INTERNAL char *hey_sds_take_string(HeyValue value);
HEY_RT_INTERNAL HeyValue hey_sds_value(const char *data);
HEY_RT_INTERNAL HeyValue hey_string_borrowed_sds(const char *data);
HEY_RT_INTERNAL HeyValue hey_string_take(char *owned, size_t length);
HEY_RT_INTERNAL HeyBytesBacking *hey_bytes_backing_new_uninit(size_t length);
HEY_RT_INTERNAL HeyBytesBacking *hey_bytes_backing_new_owned(const unsigned char *data, size_t length);
HEY_RT_INTERNAL HeyBytesBacking *hey_bytes_backing_new_mapped(unsigned char *base, size_t length);
HEY_RT_INTERNAL void hey_bytes_backing_release(HeyBytesBacking *backing);
HEY_RT_INTERNAL HeyValue hey_bytes_from_backing(HeyBytesBacking *backing, size_t offset, size_t length, int retain);
HEY_RT_INTERNAL long hey_find_bytes(const unsigned char *haystack, size_t hay_len, const unsigned char *needle, size_t needle_len);
HEY_RT_INTERNAL long hey_text_to_i64_strict(const char *data, size_t length, int base);
HEY_RT_INTERNAL HeyValue hey_text_to_int_strict(const char *data, size_t length, int base);
HEY_RT_INTERNAL const pthread_attr_t *hey_default_worker_thread_attr(int is_actor);
HEY_RT_INTERNAL int hey_int_index_size_borrowed(const HeyValue *value, size_t *index);
HEY_RT_INTERNAL HeyValue hey_big_make(const uint64_t *d, size_t n, int neg);
HEY_RT_INTERNAL HeyValue hey_owned_binary_take(HeyValue *slot);
HEY_RT_INTERNAL HeyValue hey_owned_binary_finish(HeyFrameCleanup *frame, HeyValue *left,
                                       HeyValue *right, HeyValue result);
HEY_RT_INTERNAL int hey_value_is_string_literal(HeyValue value, const char *literal);
HEY_RT_INTERNAL int hey_io_target_require_cstr(HeyValue target, const char *context);
HEY_RT_INTERNAL char *hey_io_mode_cstr(HeyValue mode, const char *fallback);
HEY_RT_INTERNAL char *hey_json_field_owned_cstr(HeyValue object, const char *key_name);
HEY_RT_INTERNAL int hey_io_target_is_kind(HeyValue target, const char *kind);
HEY_RT_INTERNAL void hey_write_text_to_stream(FILE *stream, const char *text, size_t length, int newline, pthread_mutex_t *mutex);
HEY_RT_INTERNAL uint32_t hey_empty_object_shape_id(void);
HEY_RT_INTERNAL void hey_shape_registry_shutdown(void);
HEY_RT_INTERNAL void hey_json_object_reserve_exact(HeyJsonObject *object, size_t needed);
HEY_RT_INTERNAL HeyJsonPair *hey_json_find_pair_range(HeyJsonObject *object, const char *key, size_t length);
HEY_RT_INTERNAL void hey_json_object_set_take(HeyJsonObject *object, const char *key, HeyValue value);
HEY_RT_INTERNAL void hey_json_object_set_take_static(HeyJsonObject *object, const char *key, HeyValue value);
HEY_RT_INTERNAL void hey_json_object_set_take_sds(HeyJsonObject *object, const char *key, HeyValue value);
HEY_RT_INTERNAL void hey_json_object_release(HeyJsonObject *object);
HEY_RT_INTERNAL HeyJsonObject *hey_json_object_clone(HeyJsonObject *object);
HEY_RT_INTERNAL HeyValue hey_json_value_take(HeyJsonObject *object);
HEY_RT_INTERNAL HeyValue hey_json_array_value_take(HeyJsonArray *array);
HEY_RT_INTERNAL void hey_json_array_resize_storage(HeyJsonArray *array, size_t next, HeyArrayRepr repr);
HEY_RT_INTERNAL HeyJsonArray *hey_json_array_new(void);
HEY_RT_INTERNAL void hey_json_array_append_take(HeyJsonArray *array, HeyValue value);
HEY_RT_INTERNAL void hey_json_array_set_take(HeyJsonArray *array, size_t index, HeyValue value);
HEY_RT_INTERNAL void hey_json_array_release(HeyJsonArray *array);
HEY_RT_INTERNAL HeyJsonArray *hey_json_array_clone(HeyJsonArray *array);
HEY_RT_INTERNAL int hey_rc_write_decision(int reuse);
HEY_RT_INTERNAL HeyValue hey_rc_cow_unshare_object(HeyValue collection);
HEY_RT_INTERNAL HeyValue hey_rc_cow_unshare_array(HeyValue collection);
HEY_RT_INTERNAL void hey_buffer_dispose(HeyBuffer *buffer);
HEY_RT_INTERNAL int hey_i64_to_decimal(char *out, int64_t value);
HEY_RT_INTERNAL void hey_buffer_init(HeyBuffer *buffer);
HEY_RT_INTERNAL void hey_buffer_reserve(HeyBuffer *buffer, size_t extra);
HEY_RT_INTERNAL void hey_buffer_append(HeyBuffer *buffer, const char *text);
HEY_RT_INTERNAL void hey_buffer_append_slice(HeyBuffer *buffer, const char *text, size_t len);
HEY_RT_INTERNAL const char *hey_shape_kind_name(HeyValue value);
HEY_RT_INTERNAL int hey_value_is_child_down(HeyValue value);
#ifdef HEY_RUNTIME_TEST_HOOKS
HEY_RT_INTERNAL HeyValue hey_value_semantics_violation_perturb(HeyValue value);
#endif
HEY_RT_INTERNAL HeyValue hey_json_get_key_borrowed(const HeyValue *object, const char *key);
HEY_RT_INTERNAL HeyValue hey_json_get_borrowed(const HeyValue *collection, const HeyValue *key);
HEY_RT_INTERNAL int hey_json_has_borrowed(const HeyValue *collection, const HeyValue *key);
HEY_RT_INTERNAL const char *hey_type_name_borrowed(const HeyValue *value);
HEY_RT_INTERNAL void hey_rt_fail_arithmetic(const char *message);
HEY_RT_INTERNAL HeyJsonObject *hey_json_shaped_new(const char *const *keys, uint32_t count);
HEY_RT_INTERNAL HeyValue hey_io_target_value(const char *kind, HeyValue a, HeyValue b);
HEY_RT_INTERNAL char *hey_llvm_value_to_string_cstr_raw(HeyValue *value);
HEY_RT_INTERNAL double hey_rt_value_to_f64(HeyValue *value);
HEY_RT_INTERNAL long hey_rt_json_get_index_i64(HeyValue *collection, long index);
HEY_RT_INTERNAL long hey_rt_index_read_index_i64(HeyValue *collection, long index);
HEY_RT_INTERNAL double hey_rt_index_read_index_f64(HeyValue *collection, long index);
HEY_RT_INTERNAL double hey_rt_json_get_index_f64(HeyValue *collection, long index);
HEY_RT_INTERNAL HeyValue hey_callable_make(HeyKind kind, const char *name, long arity, HeyValue environment,
                                  const char *source, const char *source_path, long source_line);
HEY_RT_INTERNAL HeyValue *hey_rt_callable_invoke_owned_argv(HeyValue *callable, HeyValue **argv, long argc);
HEY_RT_INTERNAL void hey_rt_non_callable_error(HeyValue *value);
HEY_RT_INTERNAL int hey_fixed_digit_push(unsigned long *value, unsigned long digit);
HEY_RT_INTERNAL int hey_fixed_compose(unsigned long whole, unsigned long factor, unsigned long fraction, int negative, long *out);
HEY_RT_INTERNAL int hey_cstr_fields_require(HeyValue object,const char *const *fields,size_t count,const char *context);
HEY_RT_INTERNAL char *hey_object_field_cstr_dup(HeyValue object, const char *key);
HEY_RT_INTERNAL HeyValue hey_row_batch_materialize_hrb1(const uint8_t *buf, size_t len, char *error, size_t error_len);
HEY_RT_INTERNAL long hey_object_field_int(HeyValue object, const char *key, long fallback);
HEY_RT_INTERNAL int hey_mkdir_p_cstr(const char *path);
/* hey_io_kind_is_actor_governed is static inline above */
HEY_RT_INTERNAL HeyValue hey_io_handle_commit_transfer(HeyValue value);
HEY_RT_INTERNAL void hey_array_append_cstr_range(HeyJsonArray *array, const char *start, size_t len);
HEY_RT_INTERNAL HeyValue hey_io_handle_value_take(HeyIoHandle *handle);
HEY_RT_INTERNAL HeyIoHandle *hey_io_handle_new(HeyIoKind kind, int fd, FILE *file, const char *label);
HEY_RT_INTERNAL HeyValue hey_io_error(const char *code, const char *message);
HEY_RT_INTERNAL ssize_t hey_io_read_once(HeyIoHandle *handle, unsigned char *buffer, size_t length);
HEY_RT_INTERNAL size_t hey_io_unread(const HeyIoHandle *handle);
HEY_RT_INTERNAL int hey_io_tls_pending(HeyIoHandle *handle);
HEY_RT_INTERNAL ssize_t hey_io_write_once(HeyIoHandle *handle, const unsigned char *buffer, size_t length);
HEY_RT_INTERNAL int hey_io_bytes_view(const HeyValue *value, const unsigned char **data, size_t *length, char **owned);
HEY_RT_INTERNAL HeyIoHandle *hey_io_kind_handle(HeyValue value, HeyIoKind kind, const char *operation);
HEY_RT_INTERNAL int hey_socket_address(const char *host, long port, int socktype, int passive, struct sockaddr_storage *storage, socklen_t *length);
HEY_RT_INTERNAL HeyValue *hey_llvm_box_value(HeyValue value);
HEY_RT_INTERNAL HeyValue *hey_llvm_box_int(int64_t value);
HEY_RT_INTERNAL HeyValue hey_runtime_take_boxed_value(HeyValue *boxed, HeyValue fallback);
HEY_RT_INTERNAL HeyValue hey_read_async(HeyValue source, HeyValue watcher);
HEY_RT_INTERNAL void hey_secure_cleanse(void *data, size_t length);
HEY_RT_INTERNAL int hey_tcp_connect_host_cstr(const char *host, const char *port, char *error, size_t error_len);
HEY_RT_INTERNAL int hey_wait_fd_writable(int fd, long timeout_ms);
HEY_RT_INTERNAL int hey_wait_fd_readable(int fd, long timeout_ms);
HEY_RT_INTERNAL int hey_write_all_fd_cstr(int fd, const char *data, size_t len);
HEY_RT_INTERNAL int hey_net_fd_from_value(HeyValue value);
HEY_RT_INTERNAL void hey_io_reactor_shutdown(void);
typedef struct {
  size_t small_pages_mapped;
  size_t small_pool_pages;
  size_t small_return_calls;
  int has_mimalloc;
  size_t mi_committed_bytes;
  size_t mi_reserved_bytes;
} HeyAllocSelflog;

HEY_RT_INTERNAL void hey_alloc_selflog_snapshot(HeyAllocSelflog *out);
HEY_RT_INTERNAL void hey_thread_idle_collect(void);
HEY_RT_INTERNAL void hey_web_install_fatal_handlers(void);
HEY_RT_INTERNAL void *hey_web_monitor_main(void *arg);
HEY_RT_INTERNAL HeyValue hey_web_borrow_key(HeyValue object, const char *key);
HEY_RT_INTERNAL int hey_socket_cloexec(int domain, int type, int protocol);
HEY_RT_INTERNAL int hey_accept_cloexec(int listen_fd, struct sockaddr *addr, socklen_t *addr_len);
HEY_RT_INTERNAL void hey_native_loader_shutdown(void);
HEY_RT_INTERNAL void hey_message_cache_flush(void);
HEY_RT_INTERNAL void hey_message_spill_flush(void);
HEY_RT_INTERNAL void hey_actor_registry_shutdown(void);
HEY_RT_INTERNAL int hey_actor_enqueue_by_pid(unsigned long pid, HeyValue message);
HEY_RT_INTERNAL void hey_link_propagate_exit(unsigned long pid, const char *reason);
HEY_RT_INTERNAL void hey_actor_names_shutdown(void);
HEY_RT_INTERNAL void hey_actor_link_monitor_shutdown(void);
HEY_RT_INTERNAL void hey_actor_unref(HeyActor *actor);
HEY_RT_INTERNAL void hey_outbox_flush(void);
HEY_RT_INTERNAL int hey_fiber_sleep(unsigned long long duration_ns);
HEY_RT_INTERNAL int hey_fiber_wait_fd(int fd, int want_write, long timeout_ms);
HEY_RT_INTERNAL void hey_netpoller_cancel_fd(int fd);
HEY_RT_INTERNAL int hey_worker_handoff_before_blocking(void);
HEY_RT_INTERNAL void hey_worker_before_blocking(void);
HEY_RT_INTERNAL void *hey_worker_monitor_main(void *arg);
HEY_RT_INTERNAL size_t hey_default_worker_count(void);
HEY_RT_INTERNAL void hey_worker_pool_shutdown(void);
HEY_RT_INTERNAL void hey_send_note_unrun(HeyActor *actor, unsigned int count);
HEY_RT_INTERNAL void hey_turn_flush_sends(void);
HEY_RT_INTERNAL void hey_actor_enqueue_take(HeyActor *actor, HeyValue message);
HEY_RT_INTERNAL void hey_actor_enqueue(HeyActor *actor, HeyValue message);
HEY_RT_INTERNAL long hey_cost_ns(int which);
HEY_RT_INTERNAL void hey_scheduler_env_init(void);
HEY_RT_INTERNAL void hey_scheduler_report_if_enabled(void);
HEY_RT_INTERNAL int hey_object_kind_is(HeyValue object, const char *expected);
HEY_RT_INTERNAL HeyValue hey_actor_spawn_record_owned(const char *name, HeyRecordActorStepFn step, size_t states, size_t parameters, HeyValue *owned);
HEY_RT_INTERNAL HeyValue hey_actor_spawn_pooled_llvm_values_internal(const char *name, int model, void *step, size_t count, HeyValue values[]);
HEY_RT_INTERNAL void hey_actor_release_joined_payload(HeyActor *actor);
HEY_RT_INTERNAL void hey_actor_free_joined(HeyActor *actor);
HEY_RT_INTERNAL HeyValue hey_current_actor_arg_clone(size_t index);
HEY_RT_INTERNAL void hey_stateless_worker_scaler_shutdown(void);
HEY_RT_INTERNAL HeyValue hey_workers_enqueue_internal(HeyValue descriptor, HeyValue message,
                                             HeyWorkerTaskCompletionFn completion,
                                             HeyWorkerTaskCancelFn cancel,
                                             void *completion_context);
HEY_RT_INTERNAL void hey_named_job_retry_shutdown(void);
HEY_RT_INTERNAL HeyValue *hey_rt_jobs_ensure_worker_value(const char *name, const char *worker_name, HeyLlvmWorkerFn fn,
                                            long count, long min_workers, long max_workers,
                                            long latency_target_ns, long capacity, long retries,
                                            long result_capacity, long dead_letter_capacity,
                                            long backoff_ms, long max_backoff_ms,
                                            long idempotency_capacity,
                                            HeyValue *journal_path_value, long journal_compact_after,
                                            const char *partition_name, HeyLlvmWorkerFn partition_fn,
                                            long partition_count, long attempt_timeout_ns);
HEY_RT_INTERNAL long hey_rt_constructor_int_option(HeyValue *value, long minimum, const char *constructor, const char *option);
HEY_RT_INTERNAL void hey_named_jobs_cleanup(void);
HEY_RT_INTERNAL void hey_stateless_worker_pools_prepare_shutdown(void);
HEY_RT_INTERNAL void hey_stateless_worker_pools_cleanup(void);
HEY_RT_INTERNAL void hey_workers_jobs_reset_init_state(void);

/* Shared inline array & managed-int helpers */


/* An array whose header block was carved from a region (runtime REGIONS section) sets capacity's top bit. */
#define HEY_JSON_ARRAY_REGION_FLAG ((size_t)1 << (sizeof(size_t) * 8 - 1))
/* Values kept inline right after the header, in the same carved block (a region array literal or compact parsed
 * array), set the bit below it. It is a flag, not an address test: a separately malloc'd buffer can start exactly
 * where a 32-byte header ends, and taking it for inline storage leaked it and resized it by copying. */
#define HEY_JSON_ARRAY_INLINE_FLAG ((size_t)1 << (sizeof(size_t) * 8 - 2))
/* Three bits below INLINE_FLAG tag the element representation: EMPTY (0), I64 (1), F64 (2), BOXED (3), BOOL (4). */
#define HEY_JSON_ARRAY_REPR_SHIFT  (sizeof(size_t) * 8 - 5)
#define HEY_JSON_ARRAY_REPR_MASK   ((size_t)7 << HEY_JSON_ARRAY_REPR_SHIFT)
/* Grown element storage carved from the owning region slab (never free'd or realloc'd). */
#define HEY_JSON_ARRAY_STORAGE_REGION_FLAG ((size_t)1 << (sizeof(size_t) * 8 - 6))
#define HEY_JSON_ARRAY_META_MASK   (HEY_JSON_ARRAY_REGION_FLAG | HEY_JSON_ARRAY_INLINE_FLAG | HEY_JSON_ARRAY_REPR_MASK | HEY_JSON_ARRAY_STORAGE_REGION_FLAG)
#if SIZE_MAX == UINT64_MAX
_Static_assert(HEY_JSON_ARRAY_REPR_SHIFT == 59 &&
               HEY_ARRAY_REPR_I64 == 1 &&
               HEY_ARRAY_REPR_F64 == 2 &&
               HEY_ARRAY_REPR_BOOL == 4 &&
               HEY_ARRAY_REPR_RECORD == 5,
               "HeyJsonArray capacity repr bits must fit 3-bit repr + 3 flags in 64-bit size_t");
#endif

static inline size_t hey_json_array_capacity(const HeyJsonArray *array) { return array->capacity & ~HEY_JSON_ARRAY_META_MASK; }
static inline int hey_json_array_in_region(const HeyJsonArray *array) { return (array->capacity & HEY_JSON_ARRAY_REGION_FLAG) != 0; }
static inline int hey_json_array_values_inline(const HeyJsonArray *array) { return (array->capacity & HEY_JSON_ARRAY_INLINE_FLAG) != 0; }
static inline int hey_json_array_storage_in_region(const HeyJsonArray *array) { return (array->capacity & HEY_JSON_ARRAY_STORAGE_REGION_FLAG) != 0; }
static inline HeyArrayRepr hey_json_array_repr(const HeyJsonArray *array) {
  return (HeyArrayRepr)((array->capacity & HEY_JSON_ARRAY_REPR_MASK) >> HEY_JSON_ARRAY_REPR_SHIFT);
}
static inline size_t hey_json_array_repr_bits(HeyArrayRepr repr) {
  return ((size_t)repr & (size_t)7) << HEY_JSON_ARRAY_REPR_SHIFT;
}
static inline size_t hey_json_array_elem_size(HeyArrayRepr repr) {
  if (repr == HEY_ARRAY_REPR_I64 || repr == HEY_ARRAY_REPR_F64) return sizeof(int64_t);
  if (repr == HEY_ARRAY_REPR_BOOL) return sizeof(uint8_t);
  return sizeof(HeyValue);
}

static inline HeyValue hey_i64_to_value(int64_t v) {
#if LONG_MAX >= INT64_MAX
  return hey_int((long)v);
#else
  if (v >= (int64_t)LONG_MIN && v <= (int64_t)LONG_MAX) return hey_int((long)v);
  uint64_t mag = v < 0 ? 0ULL - (uint64_t)v : (uint64_t)v;
  return hey_big_make(&mag, 1, v < 0);
#endif
}

static inline HeyValue hey_f64_to_value_unchecked(double d) {
  HeyValue out;
  memset(&out, 0, sizeof(out));
  out.kind = HEY_FLOAT;
  out.as.float_value = d;
  return out;
}

static inline HeyValue hey_json_array_get_elem(const HeyJsonArray *array, size_t index) {
  switch (hey_json_array_repr(array)) {
  case HEY_ARRAY_REPR_I64:
    return hey_i64_to_value(array->storage.i64_items[index]);
  case HEY_ARRAY_REPR_F64:
    return hey_f64_to_value_unchecked(array->storage.f64_items[index]);
  case HEY_ARRAY_REPR_BOOL:
    return hey_bool(array->storage.bool_items[index] != 0);
  case HEY_ARRAY_REPR_BOXED:
    return array->storage.items[index];
  case HEY_ARRAY_REPR_RECORD:
  case HEY_ARRAY_REPR_EMPTY:
  default:
    return hey_nil();
  }
}

static inline HeyValue hey_json_array_clone_elem(const HeyJsonArray *array, size_t index) {
  switch (hey_json_array_repr(array)) {
  case HEY_ARRAY_REPR_I64:
    return hey_i64_to_value(array->storage.i64_items[index]);
  case HEY_ARRAY_REPR_F64:
    return hey_f64_to_value_unchecked(array->storage.f64_items[index]);
  case HEY_ARRAY_REPR_BOOL:
    return hey_bool(array->storage.bool_items[index] != 0);
  case HEY_ARRAY_REPR_BOXED:
    return hey_value_clone(array->storage.items[index]);
  case HEY_ARRAY_REPR_RECORD:
    return hey_json_array_materialize_record_elem(array, index);
  case HEY_ARRAY_REPR_EMPTY:
  default:
    return hey_nil();
  }
}

static inline HeyValue hey_json_array_borrow_elem(const HeyJsonArray *array, size_t index, int *must_release) {
  if (__builtin_expect(hey_json_array_repr(array) == HEY_ARRAY_REPR_RECORD, 0)) {
    *must_release = 1;
    return hey_json_array_materialize_record_elem(array, index);
  }
  *must_release = 0;
  return hey_json_array_get_elem(array, index);
}


#define HEY_MI_MIN (-(INT64_C(1) << 62))
#define HEY_MI_MAX ((INT64_C(1) << 62) - 1)

static inline int hey_mi_is_inline(const HeyValue *p) {
  return ((uintptr_t)p & 1u) != 0u;
}

static inline int64_t hey_mi_decode_inline(const HeyValue *p) {
  return ((int64_t)(uintptr_t)p) >> 1;
}

static inline HeyValue *hey_mi_encode_inline(int64_t v) {
  return (HeyValue *)(uintptr_t)(((uint64_t)v << 1) | 1ULL);
}

static inline int hey_i64_fits_mi(int64_t v) {
  return v >= HEY_MI_MIN && v <= HEY_MI_MAX;
}

static inline void hey_slot_write_payload(HeyValue *slot, HeyValue v) {
  HeyValue stored = hey_value_for_storage(v);
  slot->kind = stored.kind;
  slot->as = stored.as;
}

static inline void hey_slot_clear_nil(HeyValue *slot) {
  slot->kind = HEY_NIL;
  slot->as.int_value = 0;
}

static inline HeyValue *hey_value_to_mi_consume(HeyValue v) {
  if (v.kind == HEY_INT) {
    int64_t iv = (int64_t)v.as.int_value;
    if (hey_i64_fits_mi(iv)) return hey_mi_encode_inline(iv);
    return hey_llvm_box_value(v);
  }
  return hey_llvm_box_value(v);
}

static inline HeyValue hey_mi_peek_value(const HeyValue *p) {
  if (hey_mi_is_inline(p)) return hey_i64_to_value(hey_mi_decode_inline(p));
  return p ? *p : hey_nil();
}

static inline HeyValue hey_mi_clone_value(const HeyValue *p) {
  if (hey_mi_is_inline(p)) return hey_i64_to_value(hey_mi_decode_inline(p));
  return p ? hey_value_clone(*p) : hey_nil();
}

static inline int hey_mi_fits_i64(const HeyValue *p, int64_t *out) {
  if (hey_mi_is_inline(p)) {
    *out = hey_mi_decode_inline(p);
    return 1;
  }
  if (!p) return 0;
  HeyValue viewed = *p;
  if (viewed.kind == HEY_INT) {
    *out = (int64_t)viewed.as.int_value;
    return 1;
  }
#if LONG_MAX < INT64_MAX
  if (viewed.kind == HEY_BIGINT && viewed.as.bigint_value && viewed.as.bigint_value->size == 1) {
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

#define HEY_IMMORTAL_REFS32 ((uint32_t)1u << 30)
#define HEY_IMMORTAL_REFS_SZ ((size_t)1u << 30)
/* Sticky shared-atomic RC flag bit inside HeyJsonArray::refs (strictly below HEY_IMMORTAL_REFS_SZ and HEY_SLAB_OWNED_BIAS). */
#define HEY_RC_SHARED_ATOMIC_BIT_SZ ((size_t)1u << 29)
_Static_assert(HEY_RC_SHARED_ATOMIC_BIT32 < HEY_IMMORTAL_REFS32,
               "HEY_RC_SHARED_ATOMIC_BIT32 must sit strictly below HEY_IMMORTAL_REFS32");
_Static_assert(HEY_RC_SHARED_ATOMIC_BIT_SZ < HEY_IMMORTAL_REFS_SZ,
               "HEY_RC_SHARED_ATOMIC_BIT_SZ must sit strictly below HEY_IMMORTAL_REFS_SZ");
_Static_assert(HEY_STR_SHARED_ATOMIC_BIT == HEY_RC_SHARED_ATOMIC_BIT_SZ,
               "HEY_STR_SHARED_ATOMIC_BIT must match HEY_RC_SHARED_ATOMIC_BIT_SZ");

HEY_RT_INTERNAL void hey_value_prepare_global_share(HeyValue *value);
HEY_RT_INTERNAL void hey_mir_drain_const_aggregates(void);
HEY_RT_INTERNAL void hey_callable_positional_range(HeyValue callable, long *min_out, long *max_out);

static inline int hey_box_is_sole(const HeyValue *box) {
  return box && __atomic_load_n(&box->box_refs, __ATOMIC_ACQUIRE) == 0u;
}

typedef struct HeyDistActorWireRef {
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
} HeyDistActorWireRef;

HEY_RT_INTERNAL uint32_t hey_crc32c_update(uint32_t crc, const unsigned char *data, size_t len);
HEY_RT_INTERNAL int hey_dist_actor_export_wire_ref(HeyActor *actor, HeyDistActorWireRef *out,
                                                   char **owned_name, char **owned_host,
                                                   char **owned_inc, char **owned_actor_name);
HEY_RT_INTERNAL HeyValue hey_dist_actor_import_wire_ref(const HeyDistActorWireRef *ref);

/* ============================================================================
 * Shared Runtime Macros, Types & Modular Subsystem Hooks (M3)
 * ============================================================================ */

#define HEY_STRING_MAX_BYTES ((size_t)UINT32_MAX)
#define HEY_STACK_RESERVE ((uintptr_t)64 * 1024)
#define HEY_SMALL_MAX_BYTES 1024u
#define HEY_VALUE_SEMANTICS_VIOLATION_SITES 23

HEY_RT_INTERNAL void *hey_region_current_ptr(void);
HEY_RT_INTERNAL void hey_unit_deadline_clear_current(void);
HEY_RT_COLD_NOINLINE HEY_RT_INTERNAL HeyBuffer hey_fail_at_message(HeyValue message, const char *file, size_t file_length, long line, long column, const char *hint, size_t hint_length);

HEY_RT_COLD_NOINLINE _Noreturn HEY_RT_INTERNAL void hey_rc_assert_fail(const char *kind, const char *site,
                                                                      const void *header, size_t observed,
                                                                      const char *expected);

#define HEY_RC_ASSERT_LIVE(kind, site, hdr)                                                                    \
  do {                                                                                                         \
    if (hey_rc_assert_enabled && (hdr)) {                                                                      \
      size_t _obs = (size_t)__atomic_load_n(&(hdr)->refs, __ATOMIC_RELAXED);                                   \
      size_t _cnt = (_obs >= HEY_IMMORTAL_REFS_SZ) ? _obs : (_obs & ~HEY_RC_SHARED_ATOMIC_BIT_SZ);             \
      if (_cnt < 1) hey_rc_assert_fail((kind), (site), (const void *)(hdr), _obs, "refs >= 1 (live header)");  \
    }                                                                                                          \
  } while (0)

#define HEY_RC_ASSERT_SOLE(kind, site, hdr)                                                                          \
  do {                                                                                                               \
    if (hey_rc_assert_enabled && (hdr)) {                                                                            \
      size_t _obs = (size_t)__atomic_load_n(&(hdr)->refs, __ATOMIC_RELAXED);                                         \
      if (_obs != 1) hey_rc_assert_fail((kind), (site), (const void *)(hdr), _obs, "refs == 1 (sole owner at free)");\
    }                                                                                                                \
  } while (0)

#ifdef HEY_RUNTIME_TEST_HOOKS
HEY_RT_INTERNAL HeyValue hey_value_semantics_violation_perturb(HeyValue value);
#define HEY_VALUE_SEMANTICS_VIOLATION_SITE(slot)                                  \
  do {                                                                            \
    if (hey_violate_value_semantics_enabled && (slot) &&                          \
        (slot)->box_refs < HEY_IMMORTAL_REFS32)                                   \
      hey_box_store(slot, hey_value_semantics_violation_perturb(*(slot)));        \
  } while (0)
#else
#define HEY_VALUE_SEMANTICS_VIOLATION_SITE(slot) ((void)(slot))
#endif

typedef struct {
  unsigned char data[64];
  size_t datalen;
  uint64_t bitlen;
  uint32_t state[8];
} HeySha256Ctx;

HEY_RT_INTERNAL HeyJsonObject *hey_json_shaped_new_uninit(const char *const *keys, uint32_t count);
HEY_RT_INTERNAL void hey_json_object_set_take_range(HeyJsonObject *object, const char *key, size_t length, HeyValue value);
HEY_RT_INTERNAL void hey_safepoint_stack_switch_for_fiber(void *fiber_stack, size_t stack_bytes);
HEY_RT_INTERNAL int hey_format_double_shortest(char *out, size_t out_size, double value);
HEY_RT_INTERNAL int hey_format_double_display(char *out, size_t out_size, double value);
HEY_RT_INTERNAL void hey_write_text_to_stream(FILE *stream, const char *text, size_t length, int newline, pthread_mutex_t *mutex);
HEY_RT_INTERNAL int hey_display_rendering_active(void);
HEY_RT_INTERNAL HeyValue hey_region_promote_value_suspended(HeyValue value);
HEY_RT_INTERNAL void hey_buffer_append_char(HeyBuffer *buffer, char c);
HEY_RT_INTERNAL void hey_buffer_append_json_string_range(HeyBuffer *buffer, const char *text, size_t length);
HEY_RT_INTERNAL void hey_buffer_append_json_string(HeyBuffer *buffer, const char *text);

#if HEY_RT_IN_CORE
HEY_RT_GLOBAL int hey_regions_ever_opened = 0;
HEY_RT_GLOBAL int hey_zero_rc_ever_opened = 0;
HEY_RT_GLOBAL int hey_region_stats_enabled = 0;
#else
HEY_RT_GLOBAL_DECL int hey_regions_ever_opened;
HEY_RT_GLOBAL_DECL int hey_zero_rc_ever_opened;
HEY_RT_GLOBAL_DECL int hey_region_stats_enabled;
#endif

typedef void (*HeyRtShutdownHookFn)(void);
HEY_RT_INTERNAL void hey_rt_register_shutdown_hook(HeyRtShutdownHookFn fn, int order);

typedef struct HeyRtContainerOps {
  void (*release_object)(HeyJsonObject *object);
  void (*release_array)(HeyJsonArray *array);
  HeyJsonObject *(*clone_object)(HeyJsonObject *object);
  HeyJsonArray *(*clone_array)(HeyJsonArray *array);
  char *(*json_owned_text)(HeyValue value);
  HeyValue (*allocations_value)(void);
  HeyValue (*promote_region_value)(HeyValue value);
  void (*prepare_global_share)(HeyValue *value);
} HeyRtContainerOps;

typedef struct HeyRtBigIntOps {
  void (*retain)(HeyBigInt *value);
  void (*release)(HeyBigInt *value);
  char *(*to_decimal)(const HeyBigInt *value);
} HeyRtBigIntOps;

typedef struct HeyRtActorOps {
  void (*unref)(HeyActor *actor);
  HeyValue (*actor_value)(HeyActor *actor);
  const char *(*actor_name)(HeyActor *actor);
  void (*fiber_preempt_yield)(void);
  int (*dist_export_wire_ref)(HeyActor *actor, HeyDistActorWireRef *out,
                              char **owned_name, char **owned_host,
                              char **owned_inc, char **owned_actor_name);
  HeyValue (*dist_import_wire_ref)(const HeyDistActorWireRef *ref);
  void (*jobs_mark_system_hidden)(HeyValue desc);
  void (*netpoller_cancel_fd)(int fd);
} HeyRtActorOps;

typedef struct HeyRtSecretOps {
  void (*retain)(HeySecret *secret);
  void (*release)(HeySecret *secret);
  int (*equal)(HeyValue left, HeyValue right);
} HeyRtSecretOps;

typedef struct HeyRtTensorOps {
  void (*retain)(HeyTensor *tensor);
  void (*release)(HeyTensor *tensor);
  int (*equal)(HeyValue left, HeyValue right);
  char *(*to_cstr)(HeyTensor *tensor);
  void (*append_json)(HeyBuffer *buffer, HeyTensor *tensor, int canonical);
} HeyRtTensorOps;

typedef struct HeyRtNativeHandleOps {
  void (*retain)(HeyNativeHandleBox *handle);
  void (*release)(HeyNativeHandleBox *handle);
  int (*equal)(HeyValue left, HeyValue right);
  char *(*to_cstr)(HeyNativeHandleBox *handle);
} HeyRtNativeHandleOps;

typedef struct HeyRtOptProfileOps {
  void (*attach_sketch)(void *pool);
  void (*detach_sketch)(void *pool);
  void (*note_box_sample_slow)(HeyOptThreadSketch *sk, int64_t *countdown_ptr, uintptr_t caller_pc);
} HeyRtOptProfileOps;

typedef HeyValue (*HeyRtIoHandleCrossActorFn)(HeyValue value);
HEY_RT_INTERNAL HeyActor *hey_current_pooled_record_actor(void);

HEY_RT_INTERNAL void *hey_box_pool_current_opaque(int create);
HEY_RT_INTERNAL int hey_box_pool_is_ended_opaque(const void *pool);
HEY_RT_INTERNAL HeyOptThreadSketch **hey_box_pool_opt_sketch_slot(void *pool);
HEY_RT_INTERNAL int64_t *hey_box_pool_countdown_slot(void *pool);

#if HEY_RT_IN_CORE
HEY_RT_GLOBAL const HeyRtContainerOps *hey_rt_container_ops = NULL;
HEY_RT_GLOBAL const HeyRtBigIntOps *hey_rt_bigint_ops = NULL;
HEY_RT_GLOBAL const HeyRtActorOps *hey_rt_actor_ops = NULL;
HEY_RT_GLOBAL const HeyRtSecretOps *hey_rt_secret_ops = NULL;
HEY_RT_GLOBAL const HeyRtTensorOps *hey_rt_tensor_ops = NULL;
HEY_RT_GLOBAL const HeyRtNativeHandleOps *hey_rt_native_handle_ops = NULL;
HEY_RT_GLOBAL const HeyRtOptProfileOps *hey_rt_opt_profile_ops = NULL;
HEY_RT_GLOBAL HeyRtIoHandleCrossActorFn hey_rt_io_handle_cross_actor_fn = NULL;
#else
HEY_RT_GLOBAL_DECL const HeyRtContainerOps *hey_rt_container_ops;
HEY_RT_GLOBAL_DECL const HeyRtBigIntOps *hey_rt_bigint_ops;
HEY_RT_GLOBAL_DECL const HeyRtActorOps *hey_rt_actor_ops;
HEY_RT_GLOBAL_DECL const HeyRtSecretOps *hey_rt_secret_ops;
HEY_RT_GLOBAL_DECL const HeyRtTensorOps *hey_rt_tensor_ops;
HEY_RT_GLOBAL_DECL const HeyRtNativeHandleOps *hey_rt_native_handle_ops;
HEY_RT_GLOBAL_DECL const HeyRtOptProfileOps *hey_rt_opt_profile_ops;
HEY_RT_GLOBAL_DECL HeyRtIoHandleCrossActorFn hey_rt_io_handle_cross_actor_fn;
#endif

#endif /* HEY_RT_INTERNAL_H */
