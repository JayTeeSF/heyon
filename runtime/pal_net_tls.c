// SPDX-License-Identifier: Apache-2.0
#include "jyt_rt_internal.h"


JYT_RT_INTERNAL int jyt_wait_fd_writable(int fd, long timeout_ms) {
  jyt_turn_flush_sends();
  struct pollfd pfd;
  pfd.fd = fd;
  pfd.events = POLLOUT;
  pfd.revents = 0;
  int ready;
  do { ready = poll(&pfd, 1, 0); } while (ready < 0 && errno == EINTR);
  if (ready != 0 || timeout_ms == 0) return ready;
  int parked = jyt_fiber_wait_fd(fd, 1, timeout_ms);
  if (parked >= -1) return parked;
  jyt_worker_before_blocking();
  do { ready = poll(&pfd, 1, (int)timeout_ms); } while (ready < 0 && errno == EINTR);
  return ready;
}

JYT_RT_INTERNAL int jyt_wait_fd_readable(int fd, long timeout_ms) {
  jyt_turn_flush_sends();
  struct pollfd pfd;
  pfd.fd = fd;
  pfd.events = POLLIN;
  pfd.revents = 0;
  int ready;
  do { ready = poll(&pfd, 1, 0); } while (ready < 0 && errno == EINTR);
  if (ready != 0 || timeout_ms == 0) return ready;
  int parked = jyt_fiber_wait_fd(fd, 0, timeout_ms);
  if (parked >= -1) return parked;
  jyt_worker_before_blocking();
  do { ready = poll(&pfd, 1, (int)timeout_ms); } while (ready < 0 && errno == EINTR);
  return ready;
}

static int jyt_write_all_fd_timeout_cstr(int fd, const char *data, size_t len, long timeout_ms, size_t *sent_out, int *timed_out) {
  size_t sent = 0;
  if (timed_out) *timed_out = 0;
  while (sent < len) {
    int ready = jyt_wait_fd_writable(fd, timeout_ms < 0 ? 0 : timeout_ms);
    if (ready == 0) { if (timed_out) *timed_out = 1; if (sent_out) *sent_out = sent; return 0; }
    if (ready < 0) { if (sent_out) *sent_out = sent; return 0; }
    ssize_t n = write(fd, data + sent, len - sent);
    if (n < 0 && errno == EINTR) continue;
    if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) continue;
    if (n <= 0) { if (sent_out) *sent_out = sent; return 0; }
    sent += (size_t)n;
  }
  if (sent_out) *sent_out = sent;
  return 1;
}

JYT_RT_INTERNAL int jyt_write_all_fd_cstr(int fd, const char *data, size_t len) {
  size_t sent = 0;
  while (sent < len) {
    ssize_t n = write(fd, data + sent, len - sent);
    if (n < 0 && errno == EINTR) continue;
    if (n <= 0) return 0;
    sent += (size_t)n;
  }
  return 1;
}

static JytValue jyt_net_result_error_errno(const char *code, const char *prefix) {
  char message[256];
  snprintf(message, sizeof(message), "%s: %s", prefix ? prefix : "net error", strerror(errno));
  return jyt_result_error_cstr(code ? code : "net_error", message);
}

static JytValue jyt_net_fd_value(const char *kind, int fd, const char *host, long port, const char *state) {
  JytJsonObject *out = jyt_json_object_new();
  jyt_json_object_set_take(out, "kind", jyt_string(kind ? kind : "net_fd"));
  jyt_json_object_set_take(out, "fd", jyt_int(fd));
  jyt_json_object_set_take(out, "host", jyt_string(host ? host : "127.0.0.1"));
  jyt_json_object_set_take(out, "port", jyt_int(port));
  jyt_json_object_set_take(out, "state", jyt_string(state ? state : "open"));
  return jyt_json_value_take(out);
}

JYT_RT_INTERNAL int jyt_net_fd_from_value(JytValue value) {
  return (int)jyt_object_field_int(value, "fd", -1);
}



static JytValue jyt_socket_address_value(const struct sockaddr *address, socklen_t length) {
  char host[128];
  char service[32];
  int rc = getnameinfo(address, length, host, sizeof(host), service, sizeof(service), NI_NUMERICHOST | NI_NUMERICSERV);
  if (rc != 0) return jyt_nil();
  JytJsonObject *out = jyt_json_object_new();
  jyt_json_object_set_take(out, "host", jyt_string(host));
  jyt_json_object_set_take(out, "port", jyt_int(strtol(service, NULL, 10)));
  return jyt_json_value_take(out);
}

#if !defined(JYT_RUNTIME_NO_TLS_CLIENT)
static int jyt_tcp_connect_fd(const char *host, long port) {
  jyt_turn_flush_sends();
  char port_text[32];
  snprintf(port_text, sizeof(port_text), "%ld", port);
  struct addrinfo hints;
  memset(&hints, 0, sizeof(hints));
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;
  struct addrinfo *results = NULL;
  if (getaddrinfo(host, port_text, &hints, &results) != 0 || !results) return -1;
  int fd = -1;
  for (struct addrinfo *it = results; it; it = it->ai_next) {
    fd = jyt_socket_cloexec(it->ai_family, it->ai_socktype, it->ai_protocol);
    if (fd < 0) continue;
    if (connect(fd, it->ai_addr, it->ai_addrlen) == 0) break;
    close(fd);
    fd = -1;
  }
  freeaddrinfo(results);
  return fd;
}
#endif

#if defined(JYT_RUNTIME_APPLE_NW_TLS) && !defined(JYT_RUNTIME_NO_TLS_CLIENT)
static int jyt_tls_use_apple_nw(void) {
#if defined(JYT_RUNTIME_NO_OPENSSL)
  return 1;
#else
  const char *backend = getenv("JYT_TLS_BACKEND");
  if (backend && (strcmp(backend, "network") == 0 ||
                  strcmp(backend, "network-framework") == 0 ||
                  strcmp(backend, "apple") == 0)) {
    return 1;
  }
  if (backend && strcmp(backend, "openssl") == 0) {
    return 0;
  }
  return !jyt_openssl_available();
#endif
}
#endif

/* Tls.available must answer for the TARGET, not for the source tree. It returned a hardcoded true
 * even on a build with no TLS in it at all, so the one predicate a program could have branched on
 * was the one thing guaranteed not to tell it the truth. */
JytValue jyt_tls_available_builtin(void) {
#if defined(JYT_RUNTIME_NO_TLS_CLIENT) && defined(JYT_RUNTIME_NO_TLS_SERVER)
  return jyt_bool(0);
#elif defined(JYT_RUNTIME_APPLE_NW_TLS) && !defined(JYT_RUNTIME_NO_TLS_CLIENT)
  return jyt_bool(1);
#elif defined(JYT_RUNTIME_PLATFORM_TLS) && !defined(JYT_RUNTIME_NO_TLS_CLIENT)
  return jyt_bool(1);
#elif defined(JYT_RUNTIME_NO_OPENSSL)
  return jyt_bool(0);
#else
  return jyt_bool(jyt_openssl_available());
#endif
}

JytValue jyt_tls_provider_builtin(void) {
#if defined(JYT_RUNTIME_APPLE_NW_TLS) && !defined(JYT_RUNTIME_NO_TLS_CLIENT)
  if (jyt_tls_use_apple_nw()) return jyt_string("network-framework");
  return jyt_string("openssl");
#elif defined(JYT_RUNTIME_PLATFORM_TLS) && !defined(JYT_RUNTIME_NO_TLS_CLIENT)
  return jyt_string(jyt_runtime_platform_tls_provider_name());
#elif defined(JYT_RUNTIME_NO_OPENSSL)
  return jyt_string("none");
#else
  return jyt_string("openssl");
#endif
}

JytValue jyt_tls_provider_version_builtin(void) {
#if defined(JYT_RUNTIME_APPLE_NW_TLS) && !defined(JYT_RUNTIME_NO_TLS_CLIENT)
  if (jyt_tls_use_apple_nw()) return jyt_string("Apple Network.framework");
#if !defined(JYT_RUNTIME_NO_OPENSSL)
  if (jyt_openssl_available()) return jyt_string(OpenSSL_version(OPENSSL_VERSION));
#endif
  return jyt_string("Apple Network.framework");
#elif defined(JYT_RUNTIME_PLATFORM_TLS) && !defined(JYT_RUNTIME_NO_TLS_CLIENT)
  return jyt_string(jyt_runtime_platform_tls_provider_name());
#elif defined(JYT_RUNTIME_NO_OPENSSL)
  return jyt_string("none");
#else
  if (!jyt_openssl_available()) return jyt_string("unavailable");
  return jyt_string(OpenSSL_version(OPENSSL_VERSION));
#endif
}

#if !defined(JYT_RUNTIME_NO_TLS_CLIENT) && !defined(JYT_RUNTIME_NO_OPENSSL)

static int jyt_tls_ctx_use_pem_inline_cstr(SSL_CTX *ctx, const char *cert_pem, const char *key_pem) {
  int ok = 1;
  if (ok && cert_pem && *cert_pem) {
    BIO *bio = BIO_new_mem_buf(cert_pem, -1);
    X509 *cert = bio ? PEM_read_bio_X509(bio, NULL, NULL, NULL) : NULL;
    ok = cert && SSL_CTX_use_certificate(ctx, cert) == 1;
    if (cert) X509_free(cert);
    if (bio) BIO_free(bio);
  }
  if (ok && key_pem && *key_pem) {
    BIO *bio = BIO_new_mem_buf(key_pem, -1);
    EVP_PKEY *pkey = bio ? PEM_read_bio_PrivateKey(bio, NULL, NULL, NULL) : NULL;
    ok = pkey && SSL_CTX_use_PrivateKey(ctx, pkey) == 1;
    if (pkey) EVP_PKEY_free(pkey);
    if (bio) BIO_free(bio);
  }
  return ok;
}

static JytIoHandle *jyt_tls_openssl_connect_handle_ex_cstr(const char *host, long port, const char *server_name_value,
                                                           const char *ca_file, const char *ca_der_file,
                                                           const char *cert_file, const char *key_file,
                                                           const char *cert_pem, const char *key_pem,
                                                           char *error, size_t error_len) {
  if (!host || !*host || port <= 0 || port > 65535) {
    if (error && error_len) snprintf(error, error_len, "invalid TLS host or port");
    return NULL;
  }
  const char *server_name = server_name_value && *server_name_value ? server_name_value : host;
  int fd = jyt_tcp_connect_fd(host, port);
  if (fd < 0) {
    if (error && error_len) snprintf(error, error_len, "connect failed: %s", strerror(errno));
    return NULL;
  }
  JytTlsState *state = (JytTlsState *)jyt_xmalloc(sizeof(JytTlsState));
  memset(state, 0, sizeof(*state));
  state->ops = &jyt_tls_openssl_session_ops;
  state->peer_name = jyt_strdup(server_name);
  int verified = 0;
  state->ctx = SSL_CTX_new(TLS_client_method());
  if (state->ctx) {
    SSL_CTX_set_min_proto_version(state->ctx, TLS1_2_VERSION);
    SSL_CTX_set_verify(state->ctx, SSL_VERIFY_PEER, NULL);
    int custom_trust = (ca_file && *ca_file) || (ca_der_file && *ca_der_file);
    int trust_ok = custom_trust ? 1 : SSL_CTX_set_default_verify_paths(state->ctx);
    if (trust_ok && ca_file && *ca_file) trust_ok = SSL_CTX_load_verify_locations(state->ctx, ca_file, NULL);
    if (trust_ok && ca_der_file && *ca_der_file) {
      FILE *anchor_file = fopen(ca_der_file, "rb");
      X509 *anchor = anchor_file ? d2i_X509_fp(anchor_file, NULL) : NULL;
      if (anchor_file) fclose(anchor_file);
      if (!anchor) trust_ok = 0;
      else {
        X509_STORE *store = SSL_CTX_get_cert_store(state->ctx);
        trust_ok = X509_STORE_add_cert(store, anchor) == 1;
        if (!trust_ok && ERR_GET_REASON(ERR_peek_last_error()) == X509_R_CERT_ALREADY_IN_HASH_TABLE) {
          ERR_clear_error();
          trust_ok = 1;
        }
        X509_free(anchor);
      }
    }
    if (trust_ok && cert_file && *cert_file) trust_ok = SSL_CTX_use_certificate_chain_file(state->ctx, cert_file) == 1;
    if (trust_ok && key_file && *key_file) trust_ok = SSL_CTX_use_PrivateKey_file(state->ctx, key_file, SSL_FILETYPE_PEM) == 1;
    if (trust_ok && ((cert_pem && *cert_pem) || (key_pem && *key_pem))) {
      trust_ok = jyt_tls_ctx_use_pem_inline_cstr(state->ctx, cert_pem, key_pem);
    }
    state->ssl = trust_ok ? SSL_new(state->ctx) : NULL;
    if (state->ssl) {
      SSL_set_fd(state->ssl, fd);
      unsigned char address[sizeof(struct in6_addr)];
      int is_ip = inet_pton(AF_INET, server_name, address) == 1 || inet_pton(AF_INET6, server_name, address) == 1;
      if (!is_ip) SSL_set_tlsext_host_name(state->ssl, server_name);
      X509_VERIFY_PARAM *params = SSL_get0_param(state->ssl);
      X509_VERIFY_PARAM_set_hostflags(params, X509_CHECK_FLAG_NO_PARTIAL_WILDCARDS);
      int name_ok = is_ip ? X509_VERIFY_PARAM_set1_ip_asc(params, server_name) : X509_VERIFY_PARAM_set1_host(params, server_name, 0);
      verified = name_ok == 1 && SSL_connect(state->ssl) == 1 && SSL_get_verify_result(state->ssl) == X509_V_OK;
    }
  }
  if (!verified) {
    unsigned long ssl_error = ERR_peek_last_error();
    if (error && error_len) {
      if (ssl_error) ERR_error_string_n(ssl_error, error, error_len);
      else snprintf(error, error_len, "TLS handshake, certificate trust, or hostname validation failed");
    }
    jyt_tls_state_release(state);
    close(fd);
    return NULL;
  }
  JytIoHandle *connection = jyt_io_handle_new(JYT_IO_TLS, fd, NULL, "tls-connection");
  connection->tls_state = state;
  return connection;
}
#endif /* !JYT_RUNTIME_NO_TLS_CLIENT && !JYT_RUNTIME_NO_OPENSSL */

#if !defined(JYT_RUNTIME_NO_TLS_CLIENT) && defined(JYT_RUNTIME_APPLE_NW_TLS)

#if defined(__APPLE__) && defined(__clang__) && !defined(JYT_RUNTIME_NO_AUTOLINK_FRAMEWORKS)
/* Auto-link Apple system frameworks via Mach-O LC_LINKER_OPTION so monolithic embedders
 * (e.g. jyt_ios_tv / Xcode / Swift packages compiling jyt_runtime_bundle.c) resolve
 * Network.framework, Security.framework, and CoreFoundation without extra linker flags,
 * while modular libjyt_rt.a builds only pull this member when TLS is actually referenced. */
__asm__(".linker_option \"-framework\", \"Network\"");
__asm__(".linker_option \"-framework\", \"Security\"");
__asm__(".linker_option \"-framework\", \"CoreFoundation\"");
#endif

/* Native Apple Network.framework + Security.framework TLS 1.2/1.3 client (macOS, iOS, iPadOS, tvOS, watchOS).
 * Zero OpenSSL headers or symbols; plugs directly into JytTlsSessionOps. */
typedef struct JytNwConnSync {
  dispatch_semaphore_t ready_sem;
  dispatch_semaphore_t cancel_sem;
  atomic_int settled;
  atomic_int ready_ok;
  atomic_int err_code;
} JytNwConnSync;

typedef struct JytNwTlsCtx {
  nw_connection_t conn;
  dispatch_queue_t queue;
  JytNwConnSync *sync;
  CFArrayRef custom_anchors;
  unsigned char *rx_buf;
  size_t rx_len;
  size_t rx_off;
  size_t rx_cap;
  int eof;
  int failed;
} JytNwTlsCtx;

static int jyt_nw_b64_val(unsigned char c) {
  if (c >= 'A' && c <= 'Z') return (int)(c - 'A');
  if (c >= 'a' && c <= 'z') return (int)(c - 'a' + 26);
  if (c >= '0' && c <= '9') return (int)(c - '0' + 52);
  if (c == '+') return 62;
  if (c == '/') return 63;
  return -1;
}

static unsigned char *jyt_nw_read_entire_file(const char *path, size_t *len_out) {
  *len_out = 0;
  FILE *f = fopen(path, "rb");
  if (!f) return NULL;
  if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return NULL; }
  long sz = ftell(f);
  if (sz <= 0 || sz > (16L * 1024L * 1024L)) { fclose(f); return NULL; }
  rewind(f);
  unsigned char *buf = (unsigned char *)malloc((size_t)sz + 1u);
  if (!buf) { fclose(f); return NULL; }
  size_t got = fread(buf, 1, (size_t)sz, f);
  fclose(f);
  if (got != (size_t)sz) { free(buf); return NULL; }
  buf[got] = '\0';
  *len_out = got;
  return buf;
}

static void jyt_nw_append_der_cert(CFMutableArrayRef arr, const unsigned char *der, size_t len) {
  if (!arr || !der || len == 0) return;
  CFDataRef data = CFDataCreate(kCFAllocatorDefault, der, (CFIndex)len);
  if (!data) return;
  SecCertificateRef cert = SecCertificateCreateWithData(kCFAllocatorDefault, data);
  CFRelease(data);
  if (cert) {
    CFArrayAppendValue(arr, cert);
    CFRelease(cert);
  }
}

static CFArrayRef jyt_nw_load_anchors(const char *ca_file, const char *ca_der_file) {
  CFMutableArrayRef arr = CFArrayCreateMutable(kCFAllocatorDefault, 0, &kCFTypeArrayCallBacks);
  if (!arr) return NULL;
  if (ca_der_file && *ca_der_file) {
    size_t len = 0;
    unsigned char *raw = jyt_nw_read_entire_file(ca_der_file, &len);
    if (raw) {
      jyt_nw_append_der_cert(arr, raw, len);
      free(raw);
    }
  }
  if (ca_file && *ca_file) {
    size_t len = 0;
    unsigned char *pem = jyt_nw_read_entire_file(ca_file, &len);
    if (pem) {
      const char *begin_tag = "-----BEGIN CERTIFICATE-----";
      const char *end_tag = "-----END CERTIFICATE-----";
      const char *cur = (const char *)pem;
      for (;;) {
        const char *start = strstr(cur, begin_tag);
        if (!start) break;
        start += strlen(begin_tag);
        const char *stop = strstr(start, end_tag);
        if (!stop) break;
        size_t max_der = (size_t)(stop - start);
        unsigned char *der = (unsigned char *)malloc(max_der + 4u);
        if (der) {
          size_t dlen = 0;
          unsigned int acc = 0;
          int bits = 0;
          for (const char *p = start; p < stop; p++) {
            int v = jyt_nw_b64_val((unsigned char)*p);
            if (v < 0) continue;
            acc = (acc << 6) | (unsigned int)v;
            bits += 6;
            if (bits >= 8) {
              bits -= 8;
              der[dlen++] = (unsigned char)((acc >> bits) & 0xFFu);
            }
          }
          jyt_nw_append_der_cert(arr, der, dlen);
          free(der);
        }
        cur = stop + strlen(end_tag);
      }
      free(pem);
    }
  }
  if (CFArrayGetCount(arr) == 0) {
    CFRelease(arr);
    return NULL;
  }
  return arr;
}

static void jyt_tls_nw_shutdown_conn(nw_connection_t conn, dispatch_queue_t queue, JytNwConnSync *sync) {
  if (conn) {
    nw_connection_cancel(conn);
    if (sync && sync->cancel_sem) {
      dispatch_time_t wait_dl = dispatch_time(DISPATCH_TIME_NOW, (int64_t)(5LL * NSEC_PER_SEC));
      (void)dispatch_semaphore_wait(sync->cancel_sem, wait_dl);
    }
    nw_connection_set_state_changed_handler(conn, NULL);
  }
  if (queue) {
    /* Drain all in-flight state/verify blocks on the serial queue before releasing sync or anchors. */
    dispatch_sync(queue, ^{});
  }
  if (conn) nw_release(conn);
  if (queue) dispatch_release(queue);
  if (sync) {
    if (sync->ready_sem) dispatch_release(sync->ready_sem);
    if (sync->cancel_sem) dispatch_release(sync->cancel_sem);
    free(sync);
  }
}

static void jyt_tls_nw_release(JytTlsState *state) {
  if (!state || !state->platform_ctx) return;
  JytNwTlsCtx *ctx = (JytNwTlsCtx *)state->platform_ctx;
  state->platform_ctx = NULL;
  jyt_tls_nw_shutdown_conn(ctx->conn, ctx->queue, ctx->sync);
  if (ctx->custom_anchors) CFRelease(ctx->custom_anchors);
  free(ctx->rx_buf);
  free(ctx);
}

static ssize_t jyt_tls_nw_read(JytTlsState *state, unsigned char *buffer, size_t length) {
  if (!state || !state->platform_ctx || !buffer || length == 0) return 0;
  JytNwTlsCtx *ctx = (JytNwTlsCtx *)state->platform_ctx;
  if (ctx->rx_off < ctx->rx_len) {
    size_t avail = ctx->rx_len - ctx->rx_off;
    size_t take = avail < length ? avail : length;
    memcpy(buffer, ctx->rx_buf + ctx->rx_off, take);
    ctx->rx_off += take;
    if (ctx->rx_off == ctx->rx_len) { ctx->rx_off = 0; ctx->rx_len = 0; }
    return (ssize_t)take;
  }
  if (ctx->eof) return 0;
  if (ctx->failed || !ctx->conn) { errno = EIO; return -1; }

  dispatch_semaphore_t sem = dispatch_semaphore_create(0);
  __block unsigned char *chunk = NULL;
  __block size_t chunk_len = 0;
  __block int got_eof = 0;
  __block int got_err = 0;
  uint32_t max_ask = length > 65536u ? 65536u : (uint32_t)length;
  if (max_ask < 4096u) max_ask = 4096u;

  nw_connection_receive(ctx->conn, 1u, max_ask,
                        ^(dispatch_data_t content, nw_content_context_t context, bool is_complete, nw_error_t error) {
    (void)context;
    if (content) {
      size_t total = dispatch_data_get_size(content);
      if (total > 0) {
        chunk = (unsigned char *)malloc(total);
        if (chunk) {
          __block size_t off = 0;
          dispatch_data_apply(content, ^bool(dispatch_data_t region, size_t offset, const void *buf, size_t sz) {
            (void)region; (void)offset;
            memcpy(chunk + off, buf, sz);
            off += sz;
            return true;
          });
          chunk_len = off;
        }
      }
    }
    if (error && chunk_len == 0) got_err = 1;
    else if (is_complete) got_eof = 1;
    dispatch_semaphore_signal(sem);
  });
  dispatch_semaphore_wait(sem, DISPATCH_TIME_FOREVER);
  dispatch_release(sem);

  if (got_eof) ctx->eof = 1;
  if (chunk_len > 0 && chunk) {
    size_t take = chunk_len < length ? chunk_len : length;
    memcpy(buffer, chunk, take);
    if (chunk_len > take) {
      size_t rem = chunk_len - take;
      if (rem > ctx->rx_cap) {
        unsigned char *nb = (unsigned char *)realloc(ctx->rx_buf, rem);
        if (nb) { ctx->rx_buf = nb; ctx->rx_cap = rem; }
      }
      if (ctx->rx_buf && rem <= ctx->rx_cap) {
        memcpy(ctx->rx_buf, chunk + take, rem);
        ctx->rx_off = 0;
        ctx->rx_len = rem;
      }
    }
    free(chunk);
    return (ssize_t)take;
  }
  free(chunk);
  if (got_err) { ctx->failed = 1; errno = EIO; return -1; }
  if (got_eof) return 0;
  return 0;
}

static ssize_t jyt_tls_nw_write(JytTlsState *state, const unsigned char *buffer, size_t length) {
  if (!state || !state->platform_ctx || !buffer || length == 0) return 0;
  JytNwTlsCtx *ctx = (JytNwTlsCtx *)state->platform_ctx;
  if (ctx->failed || !ctx->conn) { errno = EPIPE; return -1; }
  dispatch_data_t data = dispatch_data_create(buffer, length, NULL, DISPATCH_DATA_DESTRUCTOR_DEFAULT);
  if (!data) { errno = ENOMEM; return -1; }
  dispatch_semaphore_t sem = dispatch_semaphore_create(0);
  __block int got_err = 0;
  nw_connection_send(ctx->conn, data, NW_CONNECTION_DEFAULT_MESSAGE_CONTEXT, true, ^(nw_error_t error) {
    if (error) got_err = 1;
    dispatch_semaphore_signal(sem);
  });
  dispatch_release(data);
  dispatch_semaphore_wait(sem, DISPATCH_TIME_FOREVER);
  dispatch_release(sem);
  if (got_err) { ctx->failed = 1; errno = EIO; return -1; }
  return (ssize_t)length;
}

static int jyt_tls_nw_pending(JytTlsState *state) {
  if (!state || !state->platform_ctx) return 0;
  JytNwTlsCtx *ctx = (JytNwTlsCtx *)state->platform_ctx;
  return (int)(ctx->rx_len > ctx->rx_off ? (ctx->rx_len - ctx->rx_off) : 0);
}

static const JytTlsSessionOps jyt_tls_nw_session_ops = {
  jyt_tls_nw_release, jyt_tls_nw_read, jyt_tls_nw_write, jyt_tls_nw_pending
};

static JytIoHandle *jyt_tls_nw_connect_handle_ex_cstr(const char *host, long port, const char *server_name_value,
                                                      const char *ca_file, const char *ca_der_file,
                                                      const char *cert_file, const char *key_file,
                                                      const char *cert_pem, const char *key_pem,
                                                      char *error, size_t error_len) {
  if ((cert_file && *cert_file) || (key_file && *key_file) || (cert_pem && *cert_pem) || (key_pem && *key_pem)) {
    if (error && error_len) snprintf(error, error_len, "TLS client certificates (mTLS) are not supported by the Apple Network.framework backend");
    return NULL;
  }
  if (!host || !*host || port <= 0 || port > 65535) {
    if (error && error_len) snprintf(error, error_len, "invalid TLS host or port");
    return NULL;
  }
  const char *sni = (server_name_value && *server_name_value) ? server_name_value : host;
  char port_text[32];
  snprintf(port_text, sizeof(port_text), "%ld", port);

  CFArrayRef custom_anchors = NULL;
  if ((ca_file && *ca_file) || (ca_der_file && *ca_der_file)) {
    custom_anchors = jyt_nw_load_anchors(ca_file, ca_der_file);
    if (!custom_anchors) {
      if (error && error_len) snprintf(error, error_len, "failed to load custom CA certificate");
      return NULL;
    }
  }

  dispatch_queue_t queue = dispatch_queue_create("dev.hey.tls.nw", DISPATCH_QUEUE_SERIAL);
  if (!queue) {
    if (custom_anchors) CFRelease(custom_anchors);
    if (error && error_len) snprintf(error, error_len, "failed to create dispatch queue");
    return NULL;
  }

  struct in_addr v4;
  struct in6_addr v6;
  int is_ip = inet_pton(AF_INET, sni, &v4) == 1 || inet_pton(AF_INET6, sni, &v6) == 1;
  nw_parameters_t params = nw_parameters_create_secure_tcp(^(nw_protocol_options_t tls_options) {
    sec_protocol_options_t sec_opts = nw_tls_copy_sec_protocol_options(tls_options);
    if (sec_opts) {
      sec_protocol_options_set_min_tls_protocol_version(sec_opts, tls_protocol_version_TLSv12);
      if (!is_ip) sec_protocol_options_set_tls_server_name(sec_opts, sni);
      if (custom_anchors) {
        sec_protocol_options_set_verify_block(sec_opts, ^(sec_protocol_metadata_t metadata,
                                                          sec_trust_t trust_ref,
                                                          sec_protocol_verify_complete_t complete) {
          (void)metadata;
          bool trusted = false;
          SecTrustRef trust = sec_trust_copy_ref(trust_ref);
          if (trust) {
            if (SecTrustSetAnchorCertificates(trust, custom_anchors) == errSecSuccess &&
                SecTrustSetAnchorCertificatesOnly(trust, true) == errSecSuccess) {
              trusted = SecTrustEvaluateWithError(trust, NULL);
            }
            CFRelease(trust);
          }
          complete(trusted);
        }, queue);
      }
      nw_release(sec_opts);
    }
  }, NW_PARAMETERS_DEFAULT_CONFIGURATION);

  if (!params) {
    dispatch_release(queue);
    if (custom_anchors) CFRelease(custom_anchors);
    if (error && error_len) snprintf(error, error_len, "failed to create Network.framework TLS parameters");
    return NULL;
  }

  nw_endpoint_t endpoint = nw_endpoint_create_host(host, port_text);
  nw_connection_t conn = endpoint ? nw_connection_create(endpoint, params) : NULL;
  if (endpoint) nw_release(endpoint);
  nw_release(params);
  if (!conn) {
    dispatch_release(queue);
    if (custom_anchors) CFRelease(custom_anchors);
    if (error && error_len) snprintf(error, error_len, "failed to create Network.framework connection");
    return NULL;
  }

  JytNwConnSync *sync = (JytNwConnSync *)jyt_xmalloc(sizeof(JytNwConnSync));
  sync->ready_sem = dispatch_semaphore_create(0);
  sync->cancel_sem = dispatch_semaphore_create(0);
  atomic_init(&sync->settled, 0);
  atomic_init(&sync->ready_ok, 0);
  atomic_init(&sync->err_code, 0);
  nw_connection_set_queue(conn, queue);
  nw_connection_set_state_changed_handler(conn, ^(nw_connection_state_t st, nw_error_t nw_err) {
    if (st == nw_connection_state_cancelled) {
      if (atomic_exchange_explicit(&sync->settled, 1, memory_order_acq_rel) == 0) {
        atomic_store_explicit(&sync->ready_ok, 0, memory_order_release);
        dispatch_semaphore_signal(sync->ready_sem);
      }
      dispatch_semaphore_signal(sync->cancel_sem);
      return;
    }
    if (atomic_load_explicit(&sync->settled, memory_order_acquire) != 0) return;
    if (st == nw_connection_state_ready) {
      if (atomic_exchange_explicit(&sync->settled, 1, memory_order_acq_rel) == 0) {
        atomic_store_explicit(&sync->ready_ok, 1, memory_order_release);
        dispatch_semaphore_signal(sync->ready_sem);
      }
    } else if (st == nw_connection_state_failed || st == nw_connection_state_waiting) {
      if (atomic_exchange_explicit(&sync->settled, 1, memory_order_acq_rel) == 0) {
        atomic_store_explicit(&sync->err_code, nw_err ? nw_error_get_error_code(nw_err) : -1, memory_order_release);
        atomic_store_explicit(&sync->ready_ok, 0, memory_order_release);
        dispatch_semaphore_signal(sync->ready_sem);
      }
    }
  });
  nw_connection_start(conn);
  dispatch_time_t deadline = dispatch_time(DISPATCH_TIME_NOW, (int64_t)(15LL * NSEC_PER_SEC));
  long timed_out = dispatch_semaphore_wait(sync->ready_sem, deadline);
  int ready_ok = atomic_load_explicit(&sync->ready_ok, memory_order_acquire);
  int err_code = atomic_load_explicit(&sync->err_code, memory_order_acquire);

  if (timed_out != 0 || !ready_ok) {
    jyt_tls_nw_shutdown_conn(conn, queue, sync);
    if (custom_anchors) CFRelease(custom_anchors);
    if (error && error_len) {
      if (timed_out != 0) snprintf(error, error_len, "TLS handshake timed out");
      else snprintf(error, error_len, "Network.framework TLS connect failed (code %d)", err_code);
    }
    return NULL;
  }

  JytNwTlsCtx *ctx = (JytNwTlsCtx *)jyt_xmalloc(sizeof(JytNwTlsCtx));
  memset(ctx, 0, sizeof(*ctx));
  ctx->conn = conn;
  ctx->queue = queue;
  ctx->sync = sync;
  ctx->custom_anchors = custom_anchors;

  JytTlsState *state = (JytTlsState *)jyt_xmalloc(sizeof(JytTlsState));
  memset(state, 0, sizeof(*state));
  state->platform_ctx = ctx;
  state->ops = &jyt_tls_nw_session_ops;
  state->peer_name = jyt_strdup(sni);

  JytIoHandle *connection = jyt_io_handle_new(JYT_IO_TLS, -1, NULL, "tls-connection");
  connection->tls_state = state;
  return connection;
}
#endif /* !JYT_RUNTIME_NO_TLS_CLIENT && JYT_RUNTIME_APPLE_NW_TLS */

#if !defined(JYT_RUNTIME_NO_TLS_CLIENT) && defined(JYT_RUNTIME_PLATFORM_TLS)

/* Target-neutral platform TLS client seam (Android Conscrypt/SSLSocket, Windows Schannel, or custom). */
static void jyt_tls_platform_release(JytTlsState *state) {
  if (!state || !state->platform_ctx) return;
  jyt_runtime_platform_tls_release(state->platform_ctx);
  state->platform_ctx = NULL;
}
static ssize_t jyt_tls_platform_read(JytTlsState *state, unsigned char *buffer, size_t length) {
  return (state && state->platform_ctx) ? jyt_runtime_platform_tls_read(state->platform_ctx, buffer, length) : -1;
}
static ssize_t jyt_tls_platform_write(JytTlsState *state, const unsigned char *buffer, size_t length) {
  return (state && state->platform_ctx) ? jyt_runtime_platform_tls_write(state->platform_ctx, buffer, length) : -1;
}
static int jyt_tls_platform_pending(JytTlsState *state) {
  return (state && state->platform_ctx) ? jyt_runtime_platform_tls_pending(state->platform_ctx) : 0;
}
static const JytTlsSessionOps jyt_tls_platform_session_ops = {
  jyt_tls_platform_release, jyt_tls_platform_read, jyt_tls_platform_write, jyt_tls_platform_pending
};

static JytIoHandle *jyt_tls_platform_connect_handle_ex_cstr(const char *host, long port, const char *server_name_value,
                                                            const char *ca_file, const char *ca_der_file,
                                                            const char *cert_file, const char *key_file,
                                                            const char *cert_pem, const char *key_pem,
                                                            char *error, size_t error_len) {
  if ((cert_file && *cert_file) || (key_file && *key_file) || (cert_pem && *cert_pem) || (key_pem && *key_pem)) {
    if (error && error_len) snprintf(error, error_len, "TLS client certificates (mTLS) are not supported by the %s backend", jyt_runtime_platform_tls_provider_name());
    return NULL;
  }
  const char *sni = (server_name_value && *server_name_value) ? server_name_value : host;
  void *pctx = jyt_runtime_platform_tls_connect(host, port, sni, ca_file, ca_der_file, error, error_len);
  if (!pctx) return NULL;
  JytTlsState *state = (JytTlsState *)jyt_xmalloc(sizeof(JytTlsState));
  memset(state, 0, sizeof(*state));
  state->platform_ctx = pctx;
  state->ops = &jyt_tls_platform_session_ops;
  state->peer_name = jyt_strdup(sni ? sni : "");
  JytIoHandle *connection = jyt_io_handle_new(JYT_IO_TLS, -1, NULL, "tls-connection");
  connection->tls_state = state;
  return connection;
}
#endif /* !JYT_RUNTIME_NO_TLS_CLIENT && JYT_RUNTIME_PLATFORM_TLS */

#if !defined(JYT_RUNTIME_NO_TLS_CLIENT) && \
    (!defined(JYT_RUNTIME_NO_OPENSSL) || defined(JYT_RUNTIME_APPLE_NW_TLS) || defined(JYT_RUNTIME_PLATFORM_TLS))

static JytIoHandle *jyt_tls_connect_handle_ex_cstr(const char *host, long port, const char *server_name_value,
                                                   const char *ca_file, const char *ca_der_file,
                                                   const char *cert_file, const char *key_file,
                                                   const char *cert_pem, const char *key_pem,
                                                   char *error, size_t error_len) {
#if defined(JYT_RUNTIME_APPLE_NW_TLS) && !defined(JYT_RUNTIME_NO_OPENSSL)
  int has_client_cert = (cert_file && *cert_file) || (key_file && *key_file) ||
                        (cert_pem && *cert_pem) || (key_pem && *key_pem);
  if (jyt_tls_use_apple_nw() && (!has_client_cert || !jyt_openssl_available())) {
    return jyt_tls_nw_connect_handle_ex_cstr(host, port, server_name_value, ca_file, ca_der_file,
                                             cert_file, key_file, cert_pem, key_pem, error, error_len);
  }
  return jyt_tls_openssl_connect_handle_ex_cstr(host, port, server_name_value, ca_file, ca_der_file,
                                                cert_file, key_file, cert_pem, key_pem, error, error_len);
#elif defined(JYT_RUNTIME_APPLE_NW_TLS)
  return jyt_tls_nw_connect_handle_ex_cstr(host, port, server_name_value, ca_file, ca_der_file,
                                           cert_file, key_file, cert_pem, key_pem, error, error_len);
#elif !defined(JYT_RUNTIME_NO_OPENSSL)
  return jyt_tls_openssl_connect_handle_ex_cstr(host, port, server_name_value, ca_file, ca_der_file,
                                                cert_file, key_file, cert_pem, key_pem, error, error_len);
#else
  return jyt_tls_platform_connect_handle_ex_cstr(host, port, server_name_value, ca_file, ca_der_file,
                                                 cert_file, key_file, cert_pem, key_pem, error, error_len);
#endif
}

JytValue jyt_tls_connect_builtin(JytValue host_value, JytValue port_value, JytValue options_value) {
  /* Owned C entry arguments stay visible to ordinary recovery until moved or retired. */
  void *owned_slots[] = {&host_value, &port_value, &options_value};
  JytFrameCleanup owned_frame;
  jyt_frame_cleanup_push(&owned_frame, owned_slots, "VVV", 3);
  if (!jyt_cstr_value_require(host_value, "tls_connect host_value") ||
      !jyt_cstr_fields_require(options_value, (const char *const[]){"server_name","ca_file","ca_path","ca_der_file","cert_file","cert_path","key_file","key_path","cert_pem","key_pem"}, 10, "TLS client option")) {
    jyt_value_release(host_value); host_value = jyt_nil(); jyt_value_release(port_value); port_value = jyt_nil(); jyt_value_release(options_value); options_value = jyt_nil();
    { JytValue returned = jyt_nil(); jyt_frame_cleanup_pop(&owned_frame); return returned; }
  }
  jyt_turn_flush_sends();
  jyt_browser_capability_require("network access");
  JytCstrLease host_lease;
  const char *host = host_value.kind == JYT_STRING ? jyt_cstr_lease_take(&host_lease, &host_value, "jyt_tls_connect_builtin host") : NULL;
  int host_leased = host != NULL;
  long port = port_value.kind == JYT_INT ? port_value.as.int_value : -1;
  if (!host || !*host || port <= 0 || port > 65535) {
    if (host_leased) { jyt_cstr_lease_close(&host_lease); } jyt_value_release(host_value); host_value = jyt_nil(); jyt_value_release(port_value); port_value = jyt_nil(); jyt_value_release(options_value); options_value = jyt_nil();
    { JytValue returned = jyt_io_error("tls_connect_invalid", "Tls.connect expects host, port, and options"); jyt_frame_cleanup_pop(&owned_frame); return returned; }
  }
  char *server_name = jyt_object_field_cstr_dup(options_value, "server_name");
  char *ca_file = jyt_object_field_cstr_dup(options_value, "ca_file");
  if (!ca_file || !*ca_file) { free(ca_file); ca_file = jyt_object_field_cstr_dup(options_value, "ca_path"); }
  char *ca_der_file = jyt_object_field_cstr_dup(options_value, "ca_der_file");
  char *cert_file = jyt_object_field_cstr_dup(options_value, "cert_file");
  if (!cert_file || !*cert_file) { free(cert_file); cert_file = jyt_object_field_cstr_dup(options_value, "cert_path"); }
  char *key_file = jyt_object_field_cstr_dup(options_value, "key_file");
  if (!key_file || !*key_file) { free(key_file); key_file = jyt_object_field_cstr_dup(options_value, "key_path"); }
  char *cert_pem = jyt_object_field_cstr_dup(options_value, "cert_pem");
  char *key_pem = jyt_object_field_cstr_dup(options_value, "key_pem");
  char error[256] = {0};
  JytIoHandle *connection = jyt_tls_connect_handle_ex_cstr(host, port, server_name, ca_file, ca_der_file,
                                                           cert_file, key_file, cert_pem, key_pem,
                                                           error, sizeof(error));
  free(server_name); free(ca_file); free(ca_der_file);
  free(cert_file); free(key_file); free(cert_pem); free(key_pem);
  if (host_leased) { jyt_cstr_lease_close(&host_lease); } jyt_value_release(host_value); host_value = jyt_nil(); jyt_value_release(port_value); port_value = jyt_nil(); jyt_value_release(options_value); options_value = jyt_nil();
  if (!connection) { JytValue returned = jyt_io_error("tls_verification_failed", error[0] ? error : "TLS connection failed"); jyt_frame_cleanup_pop(&owned_frame); return returned; }
  { JytValue returned = jyt_result_ok_take(jyt_io_handle_value_take(connection)); jyt_frame_cleanup_pop(&owned_frame); return returned; }
}

#else /* JYT_RUNTIME_NO_TLS_CLIENT -- the platform has no TLS client capability */

/* Hey has no target TLS-client implementation here: OpenSSL does not exist for this target, and
 * Network.framework is not wired to Hey's Io handles. So Tls.connect reports itself unavailable
 * exactly as Tls.listen already does. The two states this must never be in, both of which the
 * previous build was in or one edit away from: a fake OpenSSL client that links and abort()s on
 * use, and -- the worse one -- a "TLS unavailable" path that quietly returns a plaintext socket.
 * The transport-mode fix (6d8cc2de6) ruled that out for Distributed Hey; it is ruled out here too. */
JytValue jyt_tls_connect_builtin(JytValue host_value, JytValue port_value, JytValue options_value) {
  jyt_value_release(host_value); jyt_value_release(port_value); jyt_value_release(options_value);
  return jyt_io_error("tls_client_unavailable", "Tls.connect is unavailable for this target: the platform has no TLS client capability");
}

#endif /* JYT_RUNTIME_NO_TLS_CLIENT */

/* --- TLS server-side accept (TLS_server_method / SSL_accept) -------------------
 * Mirrors the client lifecycle (jyt_tls_connect_*), reusing the JYT_IO_TLS handle
 * so accepted connections read/write through the same Io.write_all/Io.read_exact
 * SSL_read/SSL_write path as client TLS. The listening SSL_CTX (server cert/key)
 * rides in the JYT_IO_LISTENER handle's tls_state; each accepted SSL keeps its own
 * OpenSSL reference on that ctx, so the per-connection tls_state->ctx is left NULL. */

#if !defined(JYT_RUNTIME_NO_TLS_SERVER)

static int jyt_object_field_bool(JytValue object, const char *key, int fallback) {
  JytValue field = jyt_json_get_key_borrowed(&object, key);
  int out = fallback;
  if (field.kind == JYT_BOOL) out = field.as.bool_value ? 1 : 0;
  jyt_value_release(field);
  return out;
}

static int jyt_tls_ctx_use_pem_string(SSL_CTX *ctx, const char *cert_pem, const char *key_pem) {
  int ok = 1;
  if (ok && cert_pem && *cert_pem) {
    BIO *bio = BIO_new_mem_buf(cert_pem, -1);
    X509 *cert = bio ? PEM_read_bio_X509(bio, NULL, NULL, NULL) : NULL;
    ok = cert && SSL_CTX_use_certificate(ctx, cert) == 1;
    if (cert) X509_free(cert);
    if (bio) BIO_free(bio);
  }
  if (ok && key_pem && *key_pem) {
    BIO *bio = BIO_new_mem_buf(key_pem, -1);
    EVP_PKEY *pkey = bio ? PEM_read_bio_PrivateKey(bio, NULL, NULL, NULL) : NULL;
    ok = pkey && SSL_CTX_use_PrivateKey(ctx, pkey) == 1;
    if (pkey) EVP_PKEY_free(pkey);
    if (bio) BIO_free(bio);
  }
  return ok;
}

JytValue jyt_tls_listen_builtin(JytValue host_value, JytValue port_value, JytValue options_value) {
  /* Owned C entry arguments stay visible to ordinary recovery until moved or retired. */
  void *owned_slots[] = {&host_value, &port_value, &options_value};
  JytFrameCleanup owned_frame;
  jyt_frame_cleanup_push(&owned_frame, owned_slots, "VVV", 3);
  if (!jyt_cstr_value_require(host_value, "tls_listen host_value") || !jyt_cstr_fields_require(options_value,(const char *const[]){"cert_file","key_file","client_ca_file","cert_pem","key_pem"},5,"TLS server option")) {
    jyt_value_release(host_value); host_value = jyt_nil(); jyt_value_release(port_value); port_value = jyt_nil(); jyt_value_release(options_value); options_value = jyt_nil();
    { JytValue returned = jyt_nil(); jyt_frame_cleanup_pop(&owned_frame); return returned; }
  }

  jyt_browser_capability_require("network access");
  JytCstrLease host_lease;
  const char *host = host_value.kind == JYT_STRING ? jyt_cstr_lease_take(&host_lease, &host_value, "jyt_tls_listen_builtin host") : NULL;
  int host_leased = host != NULL;
  long port = port_value.kind == JYT_INT ? port_value.as.int_value : -1;
  struct sockaddr_storage address; socklen_t address_length = 0;
  if (port < 0 || port > 65535 || !jyt_socket_address(host, port, SOCK_STREAM, 1, &address, &address_length)) {
    if (host_leased) { jyt_cstr_lease_close(&host_lease); } jyt_value_release(host_value); host_value = jyt_nil(); jyt_value_release(port_value); port_value = jyt_nil(); jyt_value_release(options_value); options_value = jyt_nil();
    { JytValue returned = jyt_io_error("tls_listen_invalid", "Tls.listen expects host, port, and options"); jyt_frame_cleanup_pop(&owned_frame); return returned; }
  }
  char *cert_file = jyt_object_field_cstr_dup(options_value, "cert_file");
  char *key_file = jyt_object_field_cstr_dup(options_value, "key_file");
  char *cert_pem = jyt_object_field_cstr_dup(options_value, "cert_pem");
  char *key_pem = jyt_object_field_cstr_dup(options_value, "key_pem");
  char *client_ca_file = jyt_object_field_cstr_dup(options_value, "client_ca_file");
  int verify_client = jyt_object_field_bool(options_value, "verify_client", 0);

  char error[256] = {0};
  SSL_CTX *ctx = SSL_CTX_new(TLS_server_method());
  int ok = ctx != NULL;
  if (ok) {
    SSL_CTX_set_min_proto_version(ctx, TLS1_2_VERSION);
    if (cert_file && *cert_file) ok = SSL_CTX_use_certificate_chain_file(ctx, cert_file) == 1;
    if (ok && key_file && *key_file) ok = SSL_CTX_use_PrivateKey_file(ctx, key_file, SSL_FILETYPE_PEM) == 1;
    if (ok && ((cert_pem && *cert_pem) || (key_pem && *key_pem))) ok = jyt_tls_ctx_use_pem_string(ctx, cert_pem, key_pem);
    if (ok) ok = SSL_CTX_check_private_key(ctx) == 1;
    if (ok && verify_client) {
      SSL_CTX_set_verify(ctx, SSL_VERIFY_PEER | SSL_VERIFY_FAIL_IF_NO_PEER_CERT, NULL);
      if (client_ca_file && *client_ca_file) ok = SSL_CTX_load_verify_locations(ctx, client_ca_file, NULL) == 1;
    }
  }
  free(cert_file); free(key_file); free(cert_pem); free(key_pem); free(client_ca_file);
  if (!ok) {
    unsigned long ssl_error = ERR_peek_last_error();
    if (ssl_error) ERR_error_string_n(ssl_error, error, sizeof(error));
    else snprintf(error, sizeof(error), "TLS server context setup failed (cert/key required)");
    if (ctx) SSL_CTX_free(ctx);
    if (host_leased) { jyt_cstr_lease_close(&host_lease); } jyt_value_release(host_value); host_value = jyt_nil(); jyt_value_release(port_value); port_value = jyt_nil(); jyt_value_release(options_value); options_value = jyt_nil();
    { JytValue returned = jyt_io_error("tls_listen_failed", error); jyt_frame_cleanup_pop(&owned_frame); return returned; }
  }

  int fd = jyt_socket_cloexec(address.ss_family, SOCK_STREAM, 0);
  if (fd < 0) { SSL_CTX_free(ctx); if (host_leased) jyt_cstr_lease_close(&host_lease); jyt_value_release(host_value); host_value = jyt_nil(); jyt_value_release(port_value); port_value = jyt_nil(); jyt_value_release(options_value); options_value = jyt_nil(); { JytValue returned = jyt_io_error("tls_listen_socket_failed", strerror(errno)); jyt_frame_cleanup_pop(&owned_frame); return returned; } }
  int yes = 1; setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
  if (bind(fd, (struct sockaddr *)&address, address_length) != 0 || listen(fd, JYT_LISTEN_BACKLOG) != 0) {
    int saved = errno; close(fd); SSL_CTX_free(ctx); if (host_leased) jyt_cstr_lease_close(&host_lease); jyt_value_release(host_value); host_value = jyt_nil(); jyt_value_release(port_value); port_value = jyt_nil(); jyt_value_release(options_value); options_value = jyt_nil(); { JytValue returned = jyt_io_error("tls_listen_failed", strerror(saved)); jyt_frame_cleanup_pop(&owned_frame); return returned; }
  }
  JytIoHandle *listener = jyt_io_handle_new(JYT_IO_LISTENER, fd, NULL, "tls-listener");
  JytTlsState *state = (JytTlsState *)jyt_xmalloc(sizeof(JytTlsState));
  memset(state, 0, sizeof(*state));
  state->ops = &jyt_tls_openssl_session_ops;
  state->ctx = ctx; /* listener owns the server ctx; released on close/finalize */
  listener->tls_state = state;
  struct sockaddr_storage local; socklen_t local_length = sizeof(local);
  JytValue local_value = getsockname(fd, (struct sockaddr *)&local, &local_length) == 0 ? jyt_socket_address_value((struct sockaddr *)&local, local_length) : jyt_nil();
  JytJsonObject *out = jyt_json_object_new();
  jyt_json_object_set_take(out, "listener", jyt_io_handle_value_take(listener));
  jyt_json_object_set_take(out, "local_address", local_value);
  if (host_leased) { jyt_cstr_lease_close(&host_lease); } jyt_value_release(host_value); host_value = jyt_nil(); jyt_value_release(port_value); port_value = jyt_nil(); jyt_value_release(options_value); options_value = jyt_nil();
  { JytValue returned = jyt_result_ok_take(jyt_json_value_take(out)); jyt_frame_cleanup_pop(&owned_frame); return returned; }
}

JytValue jyt_tls_accept_builtin(JytValue listener_value, JytValue options_value) {
  jyt_turn_flush_sends();
  JytIoHandle *listener = jyt_io_kind_handle(listener_value, JYT_IO_LISTENER, "Tls.accept");
  long timeout = jyt_object_field_int(options_value, "timeout_ms", -1);
  if (!listener || listener->closed || listener->fd < 0 || !listener->tls_state || !listener->tls_state->ctx) {
    jyt_value_release(listener_value); jyt_value_release(options_value);
    return jyt_io_error("tls_accept_invalid", "Tls.accept expects an open TLS listener");
  }
  if (timeout >= 0) {
    struct pollfd pfd = {listener->fd, POLLIN, 0};
    int ready; do { ready = poll(&pfd, 1, (int)timeout); } while (ready < 0 && errno == EINTR);
    if (ready == 0) { jyt_value_release(listener_value); jyt_value_release(options_value); return jyt_io_error("timeout", "TLS accept timed out"); }
    if (ready < 0) { jyt_value_release(listener_value); jyt_value_release(options_value); return jyt_io_error("tls_accept_poll_failed", strerror(errno)); }
  }
  struct sockaddr_storage peer; socklen_t peer_length = sizeof(peer);
  int fd; do { fd = jyt_accept_cloexec(listener->fd, (struct sockaddr *)&peer, &peer_length); } while (fd < 0 && errno == EINTR);
  if (fd < 0) { jyt_value_release(listener_value); jyt_value_release(options_value); return jyt_io_error("tls_accept_failed", strerror(errno)); }

  /* D1: Bound SSL_accept handshake with SO_RCVTIMEO/SO_SNDTIMEO so half-open TCP clients never wedge accept. */
  long hs_timeout = jyt_object_field_int(options_value, "handshake_timeout_ms", timeout > 0 ? timeout : 5000);
  if (hs_timeout > 0) {
    struct timeval tv;
    tv.tv_sec = hs_timeout / 1000;
    tv.tv_usec = (int)((hs_timeout % 1000) * 1000);
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
  }

  JytTlsState *state = (JytTlsState *)jyt_xmalloc(sizeof(JytTlsState));
  memset(state, 0, sizeof(*state));
  state->ops = &jyt_tls_openssl_session_ops;
  state->ctx = NULL; /* shared ctx owned by listener; SSL_new took its own ref */
  int done = 0;
  state->ssl = SSL_new(listener->tls_state->ctx);
  if (state->ssl) {
    SSL_set_fd(state->ssl, fd);
    done = SSL_accept(state->ssl) == 1;
  }
  if (!done) {
    int saved_err = errno;
    char error[256] = {0};
    unsigned long ssl_error = ERR_peek_last_error();
    if (ssl_error) ERR_error_string_n(ssl_error, error, sizeof(error));
    else snprintf(error, sizeof(error), "TLS handshake (SSL_accept) failed");
    jyt_tls_state_release(state);
    close(fd);
    jyt_value_release(listener_value); jyt_value_release(options_value);
    if (!ssl_error && (saved_err == EAGAIN || saved_err == EWOULDBLOCK || saved_err == ETIMEDOUT)) {
      return jyt_io_error("timeout", "TLS handshake timed out");
    }
    return jyt_io_error("tls_accept_handshake_failed", error);
  }
  if (hs_timeout > 0) {
    struct timeval zero_tv = {0, 0};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &zero_tv, sizeof(zero_tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &zero_tv, sizeof(zero_tv));
  }
  JytIoHandle *connection = jyt_io_handle_new(JYT_IO_TLS, fd, NULL, "tls-connection");
  connection->tls_state = state;
  JytJsonObject *out = jyt_json_object_new();
  jyt_json_object_set_take(out, "connection", jyt_io_handle_value_take(connection));
  jyt_json_object_set_take(out, "peer_address", jyt_socket_address_value((struct sockaddr *)&peer, peer_length));
  jyt_value_release(listener_value); jyt_value_release(options_value);
  return jyt_result_ok_take(jyt_json_value_take(out));
}

#else /* JYT_RUNTIME_NO_TLS_SERVER -- the platform has no TLS server capability */

/* The capability is ABSENT, not broken, so say so deterministically and release exactly what the
 * real implementations release. These reference no OpenSSL server API, which is the entire point:
 * the twelve server symbols never enter this object, so a program that does not host a TLS server
 * does not inherit a native dependency on one. A program that DOES call Tls.listen/Tls.accept here
 * gets a named error it can branch on -- never a silent plaintext listener. */
JytValue jyt_tls_listen_builtin(JytValue host_value, JytValue port_value, JytValue options_value) {
  jyt_value_release(host_value); jyt_value_release(port_value); jyt_value_release(options_value);
  return jyt_io_error("tls_server_unavailable", "Tls.listen is unavailable for this target: the platform has no TLS server capability");
}

JytValue jyt_tls_accept_builtin(JytValue listener_value, JytValue options_value) {
  jyt_value_release(listener_value); jyt_value_release(options_value);
  return jyt_io_error("tls_server_unavailable", "Tls.accept is unavailable for this target: the platform has no TLS server capability");
}

#endif /* JYT_RUNTIME_NO_TLS_SERVER */

JytValue jyt_net_listen_builtin(JytValue host_value, JytValue port_value, JytValue options_value) {
  /* Owned C entry arguments stay visible to ordinary recovery until moved or retired. */
  void *owned_slots[] = {&host_value, &port_value, &options_value};
  JytFrameCleanup owned_frame;
  jyt_frame_cleanup_push(&owned_frame, owned_slots, "VVV", 3);
  if (!jyt_cstr_value_require(host_value, "net_listen host_value")) {
    jyt_value_release(host_value); host_value = jyt_nil(); jyt_value_release(port_value); port_value = jyt_nil(); jyt_value_release(options_value); options_value = jyt_nil();
    { JytValue returned = jyt_nil(); jyt_frame_cleanup_pop(&owned_frame); return returned; }
  }

  jyt_browser_capability_require("network access");
  JytCstrLease host_lease;
  const char *host = host_value.kind == JYT_STRING ? jyt_cstr_lease_take(&host_lease, &host_value, "jyt_net_listen_builtin host") : NULL;
  int host_leased = host != NULL;
  long port = port_value.kind == JYT_INT ? port_value.as.int_value : -1;
  struct sockaddr_storage address; socklen_t address_length = 0;
  if (port < 0 || port > 65535 || !jyt_socket_address(host, port, SOCK_STREAM, 1, &address, &address_length)) {
    if (host_leased) { jyt_cstr_lease_close(&host_lease); } jyt_value_release(host_value); host_value = jyt_nil(); jyt_value_release(port_value); port_value = jyt_nil(); jyt_value_release(options_value); options_value = jyt_nil();
    { JytValue returned = jyt_io_error("listen_invalid", "Net.listen expects host, port, and options"); jyt_frame_cleanup_pop(&owned_frame); return returned; }
  }
  int fd = jyt_socket_cloexec(address.ss_family, SOCK_STREAM, 0);
  if (fd < 0) { if (host_leased) jyt_cstr_lease_close(&host_lease); jyt_value_release(host_value); host_value = jyt_nil(); jyt_value_release(port_value); port_value = jyt_nil(); jyt_value_release(options_value); options_value = jyt_nil(); { JytValue returned = jyt_io_error("listen_socket_failed", strerror(errno)); jyt_frame_cleanup_pop(&owned_frame); return returned; } }
  int yes = 1; setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
  if (bind(fd, (struct sockaddr *)&address, address_length) != 0 || listen(fd, JYT_LISTEN_BACKLOG) != 0) {
    int saved = errno; close(fd); if (host_leased) jyt_cstr_lease_close(&host_lease); jyt_value_release(host_value); host_value = jyt_nil(); jyt_value_release(port_value); port_value = jyt_nil(); jyt_value_release(options_value); options_value = jyt_nil(); { JytValue returned = jyt_io_error("listen_failed", strerror(saved)); jyt_frame_cleanup_pop(&owned_frame); return returned; }
  }
  JytIoHandle *listener = jyt_io_handle_new(JYT_IO_LISTENER, fd, NULL, "tcp-listener");
  struct sockaddr_storage local; socklen_t local_length = sizeof(local);
  JytValue local_value = getsockname(fd, (struct sockaddr *)&local, &local_length) == 0 ? jyt_socket_address_value((struct sockaddr *)&local, local_length) : jyt_nil();
  JytJsonObject *out = jyt_json_object_new();
  jyt_json_object_set_take(out, "listener", jyt_io_handle_value_take(listener));
  jyt_json_object_set_take(out, "local_address", local_value);
  if (host_leased) { jyt_cstr_lease_close(&host_lease); } jyt_value_release(host_value); host_value = jyt_nil(); jyt_value_release(port_value); port_value = jyt_nil(); jyt_value_release(options_value); options_value = jyt_nil();
  { JytValue returned = jyt_result_ok_take(jyt_json_value_take(out)); jyt_frame_cleanup_pop(&owned_frame); return returned; }
}

JytValue jyt_net_connect_builtin(JytValue host_value, JytValue port_value, JytValue options_value) {
  /* Owned C entry arguments stay visible to ordinary recovery until moved or retired. */
  void *owned_slots[] = {&host_value, &port_value, &options_value};
  JytFrameCleanup owned_frame;
  jyt_frame_cleanup_push(&owned_frame, owned_slots, "VVV", 3);
  if (!jyt_cstr_value_require(host_value, "net_connect host_value")) {
    jyt_value_release(host_value); host_value = jyt_nil(); jyt_value_release(port_value); port_value = jyt_nil(); jyt_value_release(options_value); options_value = jyt_nil();
    { JytValue returned = jyt_nil(); jyt_frame_cleanup_pop(&owned_frame); return returned; }
  }

  jyt_turn_flush_sends();
  jyt_browser_capability_require("network access");
  JytCstrLease host_lease;
  const char *host = host_value.kind == JYT_STRING ? jyt_cstr_lease_take(&host_lease, &host_value, "jyt_net_connect_builtin host") : NULL;
  int host_leased = host != NULL;
  long port = port_value.kind == JYT_INT ? port_value.as.int_value : -1;
  struct sockaddr_storage address; socklen_t address_length = 0;
  if (!host || port < 0 || port > 65535 || !jyt_socket_address(host, port, SOCK_STREAM, 0, &address, &address_length)) {
    if (host_leased) { jyt_cstr_lease_close(&host_lease); } jyt_value_release(host_value); host_value = jyt_nil(); jyt_value_release(port_value); port_value = jyt_nil(); jyt_value_release(options_value); options_value = jyt_nil();
    { JytValue returned = jyt_io_error("connect_invalid", "Net.connect expects host, port, and options"); jyt_frame_cleanup_pop(&owned_frame); return returned; }
  }
  int fd = jyt_socket_cloexec(address.ss_family, SOCK_STREAM, 0);
  if (fd < 0 || connect(fd, (struct sockaddr *)&address, address_length) != 0) {
    int saved = errno; if (fd >= 0) close(fd); if (host_leased) jyt_cstr_lease_close(&host_lease); jyt_value_release(host_value); host_value = jyt_nil(); jyt_value_release(port_value); port_value = jyt_nil(); jyt_value_release(options_value); options_value = jyt_nil(); { JytValue returned = jyt_io_error("connect_failed", strerror(saved)); jyt_frame_cleanup_pop(&owned_frame); return returned; }
  }
  JytIoHandle *connection = jyt_io_handle_new(JYT_IO_SOCKET, fd, NULL, "tcp-connection");
  if (host_leased) { jyt_cstr_lease_close(&host_lease); } jyt_value_release(host_value); host_value = jyt_nil(); jyt_value_release(port_value); port_value = jyt_nil(); jyt_value_release(options_value); options_value = jyt_nil();
  { JytValue returned = jyt_result_ok_take(jyt_io_handle_value_take(connection)); jyt_frame_cleanup_pop(&owned_frame); return returned; }
}

JytValue jyt_listener_accept_builtin(JytValue listener_value, JytValue timeout_value) {
  jyt_turn_flush_sends();
  JytIoHandle *listener = jyt_io_kind_handle(listener_value, JYT_IO_LISTENER, "listener.accept");
  long timeout = timeout_value.kind == JYT_INT ? timeout_value.as.int_value : -1;
  if (!listener || listener->closed || listener->fd < 0) { jyt_value_release(listener_value); jyt_value_release(timeout_value); return jyt_io_error("accept_invalid", "accept expects an open listener"); }
  {
    int ready = jyt_wait_fd_readable(listener->fd, timeout);
    if (ready == 0) { jyt_value_release(listener_value); jyt_value_release(timeout_value); return jyt_io_error("timeout", "listener accept timed out"); }
    if (ready < 0) { jyt_value_release(listener_value); jyt_value_release(timeout_value); return jyt_io_error("accept_poll_failed", strerror(errno)); }
  }
  struct sockaddr_storage peer; socklen_t peer_length = sizeof(peer);
  int fd; do { fd = jyt_accept_cloexec(listener->fd, (struct sockaddr *)&peer, &peer_length); } while (fd < 0 && errno == EINTR);
  if (fd < 0) { jyt_value_release(listener_value); jyt_value_release(timeout_value); return jyt_io_error("accept_failed", strerror(errno)); }
  JytIoHandle *connection = jyt_io_handle_new(JYT_IO_SOCKET, fd, NULL, "tcp-connection");
  JytJsonObject *out = jyt_json_object_new();
  jyt_json_object_set_take(out, "connection", jyt_io_handle_value_take(connection));
  jyt_json_object_set_take(out, "peer_address", jyt_socket_address_value((struct sockaddr *)&peer, peer_length));
  jyt_value_release(listener_value); jyt_value_release(timeout_value);
  return jyt_result_ok_take(jyt_json_value_take(out));
}

JytValue jyt_connection_shutdown_builtin(JytValue connection_value, JytValue direction_value) {
  if (!jyt_cstr_value_require(direction_value, "connection_shutdown direction_value")) {
    jyt_value_release(connection_value); jyt_value_release(direction_value);
    return jyt_nil();
  }

  JytIoHandle *connection = jyt_io_kind_handle(connection_value, JYT_IO_SOCKET, "connection.shutdown");
  int how = direction_value.kind == JYT_STRING && jyt_string_value_compare_cstr(&direction_value, "read") == 0 ? SHUT_RD : direction_value.kind == JYT_STRING && jyt_string_value_compare_cstr(&direction_value, "write") == 0 ? SHUT_WR : SHUT_RDWR;
  int ok = connection && !connection->closed && shutdown(connection->fd, how) == 0;
  jyt_value_release(connection_value); jyt_value_release(direction_value);
  return ok ? jyt_result_ok_take(jyt_bool(1)) : jyt_io_error("shutdown_failed", strerror(errno));
}

JytValue jyt_connection_address_builtin(JytValue connection_value, JytValue which_value) {
  if (!jyt_cstr_value_require(which_value, "connection_address which_value")) {
    jyt_value_release(connection_value); jyt_value_release(which_value);
    return jyt_nil();
  }

  JytIoHandle *connection = jyt_io_kind_handle(connection_value, JYT_IO_SOCKET, "connection.address");
  int local = which_value.kind == JYT_STRING && jyt_string_value_compare_cstr(&which_value, "local") == 0;
  struct sockaddr_storage address; socklen_t length = sizeof(address);
  int rc = -1;
  if (connection && !connection->closed) rc = local ? getsockname(connection->fd, (struct sockaddr *)&address, &length) : getpeername(connection->fd, (struct sockaddr *)&address, &length);
  jyt_value_release(connection_value); jyt_value_release(which_value);
  return rc == 0 ? jyt_result_ok_take(jyt_socket_address_value((struct sockaddr *)&address, length)) : jyt_io_error("address_failed", strerror(errno));
}

JytValue jyt_connection_set_nodelay_builtin(JytValue connection_value, JytValue enabled_value) {
  JytIoHandle *connection = jyt_io_kind_handle(connection_value, JYT_IO_SOCKET, "connection.set_nodelay");
  int enabled = enabled_value.kind == JYT_BOOL ? enabled_value.as.bool_value : 0;
  int ok = connection && !connection->closed && setsockopt(connection->fd, IPPROTO_TCP, TCP_NODELAY, &enabled, sizeof(enabled)) == 0;
  jyt_value_release(connection_value); jyt_value_release(enabled_value);
  return ok ? jyt_result_ok_take(jyt_bool(1)) : jyt_io_error("nodelay_failed", strerror(errno));
}

JytValue jyt_udp_bind_builtin(JytValue host_value, JytValue port_value) {
  /* Owned C entry arguments stay visible to ordinary recovery until moved or retired. */
  void *owned_slots[] = {&host_value, &port_value};
  JytFrameCleanup owned_frame;
  jyt_frame_cleanup_push(&owned_frame, owned_slots, "VV", 2);
  if (!jyt_cstr_value_require(host_value, "udp_bind host_value")) {
    jyt_value_release(host_value); host_value = jyt_nil(); jyt_value_release(port_value); port_value = jyt_nil();
    { JytValue returned = jyt_nil(); jyt_frame_cleanup_pop(&owned_frame); return returned; }
  }

  JytCstrLease host_lease;
  const char *host = host_value.kind == JYT_STRING ? jyt_cstr_lease_take(&host_lease, &host_value, "jyt_udp_bind_builtin host") : NULL;
  int host_leased = host != NULL;
  long port = port_value.kind == JYT_INT ? port_value.as.int_value : -1;
  struct sockaddr_storage address; socklen_t address_length = 0;
  if (port < 0 || port > 65535 || !jyt_socket_address(host, port, SOCK_DGRAM, 1, &address, &address_length)) { if (host_leased) jyt_cstr_lease_close(&host_lease); jyt_value_release(host_value); host_value = jyt_nil(); jyt_value_release(port_value); port_value = jyt_nil(); { JytValue returned = jyt_io_error("udp_bind_invalid", "Net.bind_udp expects host and port"); jyt_frame_cleanup_pop(&owned_frame); return returned; } }
  int fd = jyt_socket_cloexec(address.ss_family, SOCK_DGRAM, 0);
  if (fd < 0 || bind(fd, (struct sockaddr *)&address, address_length) != 0) { int saved = errno; if (fd >= 0) close(fd); if (host_leased) jyt_cstr_lease_close(&host_lease); jyt_value_release(host_value); host_value = jyt_nil(); jyt_value_release(port_value); port_value = jyt_nil(); { JytValue returned = jyt_io_error("udp_bind_failed", strerror(saved)); jyt_frame_cleanup_pop(&owned_frame); return returned; } }
  JytIoHandle *socket_handle = jyt_io_handle_new(JYT_IO_UDP, fd, NULL, "udp-socket");
  struct sockaddr_storage local; socklen_t local_length = sizeof(local);
  JytJsonObject *out = jyt_json_object_new();
  jyt_json_object_set_take(out, "socket", jyt_io_handle_value_take(socket_handle));
  jyt_json_object_set_take(out, "local_address", getsockname(fd, (struct sockaddr *)&local, &local_length) == 0 ? jyt_socket_address_value((struct sockaddr *)&local, local_length) : jyt_nil());
  if (host_leased) { jyt_cstr_lease_close(&host_lease); } jyt_value_release(host_value); host_value = jyt_nil(); jyt_value_release(port_value); port_value = jyt_nil();
  { JytValue returned = jyt_result_ok_take(jyt_json_value_take(out)); jyt_frame_cleanup_pop(&owned_frame); return returned; }
}

JytValue jyt_udp_send_to_builtin(JytValue socket_value, JytValue data_value, JytValue host_value, JytValue port_value) {
  /* Owned C entry arguments stay visible to ordinary recovery until moved or retired. */
  void *owned_slots[] = {&socket_value, &data_value, &host_value, &port_value};
  JytFrameCleanup owned_frame;
  jyt_frame_cleanup_push(&owned_frame, owned_slots, "VVVV", 4);
  if (!jyt_cstr_value_require(host_value, "udp_send_to host_value")) {
    jyt_value_release(socket_value); socket_value = jyt_nil(); jyt_value_release(data_value); data_value = jyt_nil(); jyt_value_release(host_value); host_value = jyt_nil(); jyt_value_release(port_value); port_value = jyt_nil();
    { JytValue returned = jyt_nil(); jyt_frame_cleanup_pop(&owned_frame); return returned; }
  }

  jyt_browser_capability_require("network access");
  JytIoHandle *socket_handle = jyt_io_kind_handle(socket_value, JYT_IO_UDP, "udp.send_to");
  const unsigned char *data = NULL; size_t length = 0; char *owned = NULL;
  JytCstrLease host_lease;
  const char *host = host_value.kind == JYT_STRING ? jyt_cstr_lease_take(&host_lease, &host_value, "jyt_udp_send_to_builtin host") : NULL;
  int host_leased = host != NULL;
  long port = port_value.kind == JYT_INT ? port_value.as.int_value : -1;
  struct sockaddr_storage address; socklen_t address_length = 0;
  int valid = socket_handle && !socket_handle->closed && jyt_io_bytes_view(&data_value, &data, &length, &owned) && host && port >= 0 && port <= 65535 && jyt_socket_address(host, port, SOCK_DGRAM, 0, &address, &address_length);
  ssize_t sent = valid ? sendto(socket_handle->fd, data, length, 0, (struct sockaddr *)&address, address_length) : -1;
  jyt_value_release(socket_value); socket_value = jyt_nil(); jyt_value_release(data_value); data_value = jyt_nil(); if (host_leased) jyt_cstr_lease_close(&host_lease); jyt_value_release(host_value); host_value = jyt_nil(); jyt_value_release(port_value); port_value = jyt_nil(); free(owned);
  { JytValue returned = sent >= 0 ? jyt_result_ok_take(jyt_int((long)sent)) : jyt_io_error("udp_send_failed", valid ? strerror(errno) : "invalid UDP send arguments"); jyt_frame_cleanup_pop(&owned_frame); return returned; }
}

JytValue jyt_udp_recv_from_builtin(JytValue socket_value, JytValue max_value, JytValue timeout_value) {
  jyt_turn_flush_sends();
  jyt_browser_capability_require("network access");
  JytIoHandle *socket_handle = jyt_io_kind_handle(socket_value, JYT_IO_UDP, "udp.recv_from");
  long maximum = max_value.kind == JYT_INT ? max_value.as.int_value : -1;
  long timeout = timeout_value.kind == JYT_INT ? timeout_value.as.int_value : -1;
  if (!socket_handle || socket_handle->closed || maximum < 0) { jyt_value_release(socket_value); jyt_value_release(max_value); jyt_value_release(timeout_value); return jyt_io_error("udp_recv_invalid", "recv_from expects open UDP socket and maximum bytes"); }
  if (timeout >= 0) { struct pollfd pfd = {socket_handle->fd, POLLIN, 0}; int ready; do { ready = poll(&pfd, 1, (int)timeout); } while (ready < 0 && errno == EINTR); if (ready == 0) { jyt_value_release(socket_value); jyt_value_release(max_value); jyt_value_release(timeout_value); return jyt_io_error("timeout", "UDP receive timed out"); } if (ready < 0) { jyt_value_release(socket_value); jyt_value_release(max_value); jyt_value_release(timeout_value); return jyt_io_error("udp_poll_failed", strerror(errno)); } }
  size_t cap = (size_t)maximum > 65536u ? 65536u : (size_t)maximum;
  JytBytesBacking *backing = jyt_bytes_backing_new_uninit(cap);
  unsigned char dummy = 0;
  struct sockaddr_storage peer; socklen_t peer_length = sizeof(peer);
  ssize_t received; do { received = recvfrom(socket_handle->fd, cap ? backing->base : &dummy, cap, 0, (struct sockaddr *)&peer, &peer_length); } while (received < 0 && errno == EINTR);
  jyt_value_release(socket_value); jyt_value_release(max_value); jyt_value_release(timeout_value);
  if (received < 0) {
    int saved_errno = errno;
    jyt_bytes_backing_release(backing);
    return jyt_io_error("udp_recv_failed", strerror(saved_errno));
  }
  size_t got = (size_t)received;
  if (got == 0 && backing->base) {
    free(backing->base);
    backing->base = NULL;
  } else if (got > 0 && got < cap / 2) {
    unsigned char *shrunk = (unsigned char *)realloc(backing->base, got);
    if (shrunk) backing->base = shrunk;
  }
  backing->length = got;
  JytJsonObject *out = jyt_json_object_new();
  jyt_json_object_set_take(out, "data", jyt_bytes_from_backing(backing, 0, got, 0));
  jyt_json_object_set_take(out, "count", jyt_int((long)got));
  jyt_json_object_set_take(out, "address", jyt_socket_address_value((struct sockaddr *)&peer, peer_length));
  return jyt_result_ok_take(jyt_json_value_take(out));
}

JytValue jyt_cancel_token_builtin(void) {
  int fds[2];
  if (pipe(fds) != 0) return jyt_io_error("cancel_token_failed", strerror(errno));
  JytIoHandle *reader = jyt_io_handle_new(JYT_IO_CANCEL, fds[0], NULL, "cancel-token");
  reader->pid = (pid_t)fds[1];
  return jyt_result_ok_take(jyt_io_handle_value_take(reader));
}

JytValue jyt_cancel_builtin(JytValue token_value) {
  JytIoHandle *token = jyt_io_kind_handle(token_value, JYT_IO_CANCEL, "Io.cancel");
  int ok = token && !token->closed && token->pid >= 0 && write((int)token->pid, "x", 1) == 1;
  jyt_value_release(token_value);
  return ok ? jyt_result_ok_take(jyt_bool(1)) : jyt_io_error("cancel_failed", "could not signal cancellation token");
}

#if !defined(_WIN32)
#define JYT_IO_SIGNAL_CANCEL_SLOTS 16
enum {
  JYT_IO_SIGBIT_INT  = 1 << 0,
  JYT_IO_SIGBIT_TERM = 1 << 1,
  JYT_IO_SIGBIT_HUP  = 1 << 2,
  JYT_IO_SIGBIT_USR1 = 1 << 3,
  JYT_IO_SIGBIT_USR2 = 1 << 4
};

typedef struct {
  _Atomic int write_fd;
  _Atomic int sig_mask;
} JytIoSignalCancelSlot;

static JytIoSignalCancelSlot jyt_io_signal_cancel_slots[JYT_IO_SIGNAL_CANCEL_SLOTS];
static pthread_once_t jyt_io_signal_cancel_once = PTHREAD_ONCE_INIT;
static pthread_mutex_t jyt_io_signal_cancel_mutex = PTHREAD_MUTEX_INITIALIZER;

static void jyt_io_signal_cancel_init(void) {
  for (int i = 0; i < JYT_IO_SIGNAL_CANCEL_SLOTS; i++) {
    atomic_init(&jyt_io_signal_cancel_slots[i].write_fd, -1);
    atomic_init(&jyt_io_signal_cancel_slots[i].sig_mask, 0);
  }
}

static int jyt_io_signal_bit_for_signum(int sig) {
  if (sig == SIGINT) return JYT_IO_SIGBIT_INT;
  if (sig == SIGTERM) return JYT_IO_SIGBIT_TERM;
#if defined(SIGHUP)
  if (sig == SIGHUP) return JYT_IO_SIGBIT_HUP;
#endif
#if defined(SIGUSR1)
  if (sig == SIGUSR1) return JYT_IO_SIGBIT_USR1;
#endif
#if defined(SIGUSR2)
  if (sig == SIGUSR2) return JYT_IO_SIGBIT_USR2;
#endif
  return 0;
}

static int jyt_io_parse_cancel_signal_item(JytValue item) {
  if (item.kind == JYT_INT) return jyt_io_signal_bit_for_signum((int)item.as.int_value);
  if (item.kind == JYT_STRING) {
    if (jyt_string_value_compare_cstr(&item, "INT") == 0 || jyt_string_value_compare_cstr(&item, "SIGINT") == 0) return JYT_IO_SIGBIT_INT;
    if (jyt_string_value_compare_cstr(&item, "TERM") == 0 || jyt_string_value_compare_cstr(&item, "SIGTERM") == 0) return JYT_IO_SIGBIT_TERM;
    if (jyt_string_value_compare_cstr(&item, "HUP") == 0 || jyt_string_value_compare_cstr(&item, "SIGHUP") == 0) return JYT_IO_SIGBIT_HUP;
    if (jyt_string_value_compare_cstr(&item, "USR1") == 0 || jyt_string_value_compare_cstr(&item, "SIGUSR1") == 0) return JYT_IO_SIGBIT_USR1;
    if (jyt_string_value_compare_cstr(&item, "USR2") == 0 || jyt_string_value_compare_cstr(&item, "SIGUSR2") == 0) return JYT_IO_SIGBIT_USR2;
  }
  return 0;
}

static void jyt_io_signal_cancel_handler(int sig) {
  int saved_errno = errno;
  int bit = jyt_io_signal_bit_for_signum(sig);
  if (bit != 0) {
    for (int i = 0; i < JYT_IO_SIGNAL_CANCEL_SLOTS; i++) {
      int mask = atomic_load_explicit(&jyt_io_signal_cancel_slots[i].sig_mask, memory_order_acquire);
      if ((mask & bit) != 0) {
        int fd = atomic_load_explicit(&jyt_io_signal_cancel_slots[i].write_fd, memory_order_relaxed);
        if (fd >= 0) {
          ssize_t wrote = write(fd, "x", 1);
          (void)wrote;
        }
      }
    }
  }
  errno = saved_errno;
}
#endif /* !_WIN32 */

JytValue jyt_io_cancel_on_signals_builtin(JytValue token_value, JytValue signals_value) {
  JytFrameCleanup owned_frame;
  void *owned_slots[] = {&token_value, &signals_value};
  jyt_frame_cleanup_push(&owned_frame, owned_slots, "VV", 2);
#if defined(_WIN32)
  jyt_owned_values_close(&owned_frame);
  return jyt_io_error("cancel_signals_unavailable", "Io.cancel_on_signals is unavailable on Windows");
#else
  JytIoHandle *token = jyt_io_kind_handle(token_value, JYT_IO_CANCEL, "Io.cancel_on_signals");
  if (!token) {
    jyt_owned_values_close(&owned_frame);
    return jyt_io_error("cancel_signals_invalid", "Io.cancel_on_signals expects a cancel token");
  }
  if (signals_value.kind != JYT_ARRAY || !signals_value.as.array_value || signals_value.as.array_value->count == 0) {
    jyt_owned_values_close(&owned_frame);
    return jyt_io_error("cancel_signals_invalid", "Io.cancel_on_signals expects a non-empty array of signals");
  }
  int req_mask = 0;
  for (size_t i = 0; i < signals_value.as.array_value->count; i++) {
    JytValue elem = jyt_json_array_get_elem(signals_value.as.array_value, i);
    int bit = jyt_io_parse_cancel_signal_item(elem);
    if (bit == 0) {
      jyt_owned_values_close(&owned_frame);
      return jyt_io_error("cancel_signals_invalid", "Io.cancel_on_signals supports INT, TERM, HUP, USR1, and USR2");
    }
    req_mask |= bit;
  }

  pthread_mutex_lock(&token->mutex);
  int dup_fd = (!token->closed && token->pid >= 0) ? dup((int)token->pid) : -1;
  pthread_mutex_unlock(&token->mutex);
  jyt_owned_values_close(&owned_frame);
  if (dup_fd < 0) {
    return jyt_io_error("cancel_signals_invalid", "Io.cancel_on_signals expects an open cancel token");
  }
  (void)fcntl(dup_fd, F_SETFD, FD_CLOEXEC);
  int fl = fcntl(dup_fd, F_GETFL, 0);
  if (fl >= 0) (void)fcntl(dup_fd, F_SETFL, fl | O_NONBLOCK);
#if defined(F_SETNOSIGPIPE)
  (void)fcntl(dup_fd, F_SETNOSIGPIPE, 1);
#endif

  pthread_once(&jyt_io_signal_cancel_once, jyt_io_signal_cancel_init);
  pthread_mutex_lock(&jyt_io_signal_cancel_mutex);
#if defined(SIGPIPE)
  struct sigaction pipe_old;
  if (sigaction(SIGPIPE, NULL, &pipe_old) == 0 && pipe_old.sa_handler == SIG_DFL) {
    struct sigaction pipe_sa;
    memset(&pipe_sa, 0, sizeof(pipe_sa));
    pipe_sa.sa_handler = SIG_IGN;
    sigemptyset(&pipe_sa.sa_mask);
    (void)sigaction(SIGPIPE, &pipe_sa, NULL);
  }
#endif
  int slot_idx = -1;
  for (int i = 0; i < JYT_IO_SIGNAL_CANCEL_SLOTS; i++) {
    int cur_mask = atomic_load_explicit(&jyt_io_signal_cancel_slots[i].sig_mask, memory_order_relaxed);
    int cur_fd = atomic_load_explicit(&jyt_io_signal_cancel_slots[i].write_fd, memory_order_relaxed);
    if (cur_mask != 0 && cur_fd >= 0) {
      struct pollfd pfd = {cur_fd, POLLOUT, 0};
      if (poll(&pfd, 1, 0) > 0 && (pfd.revents & (POLLERR | POLLNVAL)) != 0) {
        atomic_store_explicit(&jyt_io_signal_cancel_slots[i].sig_mask, 0, memory_order_release);
        atomic_store_explicit(&jyt_io_signal_cancel_slots[i].write_fd, -1, memory_order_relaxed);
        close(cur_fd);
        cur_mask = 0;
      }
    }
    if (cur_mask == 0 && slot_idx < 0) slot_idx = i;
  }
  if (slot_idx < 0) {
    pthread_mutex_unlock(&jyt_io_signal_cancel_mutex);
    close(dup_fd);
    return jyt_io_error("cancel_signals_exhausted", "maximum signal cancel token registrations reached");
  }
  atomic_store_explicit(&jyt_io_signal_cancel_slots[slot_idx].write_fd, dup_fd, memory_order_relaxed);
  atomic_store_explicit(&jyt_io_signal_cancel_slots[slot_idx].sig_mask, req_mask, memory_order_release);

  struct sigaction sa;
  memset(&sa, 0, sizeof(sa));
  sa.sa_handler = jyt_io_signal_cancel_handler;
  sigemptyset(&sa.sa_mask);
  sa.sa_flags = SA_RESTART;
  if (req_mask & JYT_IO_SIGBIT_INT) (void)sigaction(SIGINT, &sa, NULL);
  if (req_mask & JYT_IO_SIGBIT_TERM) (void)sigaction(SIGTERM, &sa, NULL);
#if defined(SIGHUP)
  if (req_mask & JYT_IO_SIGBIT_HUP) (void)sigaction(SIGHUP, &sa, NULL);
#endif
#if defined(SIGUSR1)
  if (req_mask & JYT_IO_SIGBIT_USR1) (void)sigaction(SIGUSR1, &sa, NULL);
#endif
#if defined(SIGUSR2)
  if (req_mask & JYT_IO_SIGBIT_USR2) (void)sigaction(SIGUSR2, &sa, NULL);
#endif
  pthread_mutex_unlock(&jyt_io_signal_cancel_mutex);
  return jyt_result_ok_take(jyt_bool(1));
#endif /* _WIN32 */
}

static int jyt_io_reactor_available = 0;

static void jyt_io_async_request_free(JytIoAsyncRequest *request) {
  if (!request) return;
  for (size_t i = 0; i < request->entry_count; i++) {
    if (request->entries[i].fd >= 0) close(request->entries[i].fd);
    jyt_value_release(request->entries[i].handle);
  }
  free(request->entries);
  if (request->cancel_fd >= 0) close(request->cancel_fd);
  jyt_value_release(request->watcher);
  jyt_value_release(request->tag);
  free(request);
}

static JytValue jyt_io_async_result(JytIoAsyncRequest *request, int timed_out, int cancelled) {
  if (cancelled) return jyt_result_error_cstr("cancelled", "asynchronous readiness wait was cancelled");
  JytJsonArray *items = jyt_json_array_new();
  long ready_count = 0;
  for (size_t i = 0; i < request->entry_count; i++) {
    short revents = request->entries[i].revents;
    if (!revents) continue;
    JytJsonObject *entry = jyt_json_object_new();
    jyt_json_object_set_take(entry, "index", jyt_int(request->entries[i].source_index));
    jyt_json_object_set_take(entry, "handle", jyt_value_clone(request->entries[i].handle));
    jyt_json_object_set_take(entry, "readable", jyt_bool((revents & (POLLIN | POLLHUP)) != 0));
    jyt_json_object_set_take(entry, "writable", jyt_bool((revents & POLLOUT) != 0));
    jyt_json_object_set_take(entry, "error", jyt_bool((revents & (POLLERR | POLLNVAL)) != 0));
    jyt_json_array_append_take(items, jyt_json_value_take(entry));
    ready_count++;
  }
  JytJsonObject *out = jyt_json_object_new();
  jyt_json_object_set_take(out, "ready", jyt_json_array_value_take(items));
  jyt_json_object_set_take(out, "count", jyt_int(ready_count));
  jyt_json_object_set_take(out, "timed_out", jyt_bool(timed_out));
  return jyt_result_ok_take(jyt_json_value_take(out));
}

static void jyt_io_async_deliver(JytIoAsyncRequest *request, int timed_out, int cancelled) {
  JytJsonObject *completion = jyt_json_object_new();
  jyt_json_object_set_take(completion, "kind", jyt_string("io_completion"));
  jyt_json_object_set_take(completion, "request_id", jyt_int((long)request->id));
  jyt_json_object_set_take(completion, "tag", jyt_value_clone(request->tag));
  jyt_json_object_set_take(completion, "result", jyt_io_async_result(request, timed_out, cancelled));
  jyt_actor_send_move_value(request->watcher, jyt_json_value_take(completion));
}

static JytIoAsyncRequest *jyt_io_reactor_take_pending(void) {
  pthread_mutex_lock(&jyt_io_reactor_mutex);
  JytIoAsyncRequest *pending = jyt_io_reactor_pending_head;
  jyt_io_reactor_pending_head = NULL;
  jyt_io_reactor_pending_tail = NULL;
  pthread_mutex_unlock(&jyt_io_reactor_mutex);
  return pending;
}

static const char *jyt_io_native_reactor_name(void) {
#if defined(__linux__)
  return "epoll";
#elif defined(__APPLE__) || defined(__FreeBSD__) || defined(__OpenBSD__) || defined(__NetBSD__)
  return "kqueue";
#elif defined(_WIN32)
  return "iocp";
#else
  return "poll";
#endif
}

#if defined(_WIN32)
static JytWinRuntimeLifecycle jyt_io_win_iocp_runtime;
#endif

#if defined(__linux__)
static uint32_t jyt_io_epoll_events(short events) {
  uint32_t out = EPOLLERR | EPOLLHUP;
  if (events & POLLIN) out |= EPOLLIN | EPOLLRDHUP;
  if (events & POLLOUT) out |= EPOLLOUT;
  return out;
}

static short jyt_io_poll_events_from_epoll(uint32_t flags) {
  short out = 0;
  if (flags & (EPOLLIN | EPOLLRDHUP)) out |= POLLIN;
  if (flags & EPOLLOUT) out |= POLLOUT;
  if (flags & EPOLLHUP) out |= POLLHUP;
  if (flags & EPOLLERR) out |= POLLERR;
  return out;
}

#endif

static int jyt_io_reactor_register_one(JytIoReactorRegistration *registration, int fd, short events, JytIoAsyncRequest *request, size_t entry_index, int cancel) {
  memset(registration, 0, sizeof(*registration));
  registration->request = request;
  registration->fd = fd;
  registration->entry_index = entry_index;
  registration->cancel = cancel;
#if defined(__linux__)
  struct epoll_event event;
  memset(&event, 0, sizeof(event));
  event.events = jyt_io_epoll_events(events);
  event.data.ptr = registration;
  if (epoll_ctl(jyt_io_reactor_queue, EPOLL_CTL_ADD, fd, &event) != 0) return 0;
#elif defined(__APPLE__) || defined(__FreeBSD__) || defined(__OpenBSD__) || defined(__NetBSD__)
  struct kevent changes[2];
  int count = 0;
  if (events & POLLIN) EV_SET(&changes[count++], (uintptr_t)fd, EVFILT_READ, EV_ADD | EV_ENABLE, 0, 0, registration);
  if (events & POLLOUT) EV_SET(&changes[count++], (uintptr_t)fd, EVFILT_WRITE, EV_ADD | EV_ENABLE, 0, 0, registration);
  if (count > 0 && kevent(jyt_io_reactor_queue, changes, count, NULL, 0, NULL) != 0) return 0;
#else
  (void)events;
#endif
  registration->active = 1;
  jyt_io_reactor_registration_count++;
  if (jyt_io_reactor_registration_count > jyt_io_reactor_peak_registrations) jyt_io_reactor_peak_registrations = jyt_io_reactor_registration_count;
  jyt_io_reactor_register_calls++;
  return 1;
}

static void jyt_io_reactor_unregister_one(JytIoReactorRegistration *registration, short events) {
  (void)events;
  if (!registration || !registration->active) return;
#if defined(__linux__)
  (void)epoll_ctl(jyt_io_reactor_queue, EPOLL_CTL_DEL, registration->fd, NULL);
#elif defined(__APPLE__) || defined(__FreeBSD__) || defined(__OpenBSD__) || defined(__NetBSD__)
  struct kevent changes[2];
  int count = 0;
  if (events & POLLIN) EV_SET(&changes[count++], (uintptr_t)registration->fd, EVFILT_READ, EV_DELETE, 0, 0, NULL);
  if (events & POLLOUT) EV_SET(&changes[count++], (uintptr_t)registration->fd, EVFILT_WRITE, EV_DELETE, 0, 0, NULL);
  if (count > 0) (void)kevent(jyt_io_reactor_queue, changes, count, NULL, 0, NULL);
#else
  (void)events;
#endif
  registration->active = 0;
  if (jyt_io_reactor_registration_count > 0) jyt_io_reactor_registration_count--;
  jyt_io_reactor_unregister_calls++;
}

static int jyt_io_reactor_register_request(JytIoAsyncRequest *request) {
  for (size_t i = 0; i < request->entry_count; i++) {
    request->entries[i].revents = 0;
    if (!jyt_io_reactor_register_one(&request->entries[i].registration, request->entries[i].fd, request->entries[i].events, request, i, 0)) {
      for (size_t j = 0; j < i; j++) jyt_io_reactor_unregister_one(&request->entries[j].registration, request->entries[j].events);
      return 0;
    }
  }
  request->cancel_revents = 0;
  if (!jyt_io_reactor_register_one(&request->cancel_registration, request->cancel_fd, POLLIN, request, request->entry_count, 1)) {
    for (size_t i = 0; i < request->entry_count; i++) jyt_io_reactor_unregister_one(&request->entries[i].registration, request->entries[i].events);
    return 0;
  }
  request->registered = 1;
  return 1;
}

static void jyt_io_reactor_unregister_request(JytIoAsyncRequest *request) {
  if (!request || !request->registered) return;
  for (size_t i = 0; i < request->entry_count; i++) jyt_io_reactor_unregister_one(&request->entries[i].registration, request->entries[i].events);
  jyt_io_reactor_unregister_one(&request->cancel_registration, POLLIN);
  request->registered = 0;
}

static void jyt_io_reactor_reset_events(JytIoAsyncRequest *active, int *tls_buffered_ready) {
  *tls_buffered_ready = 0;
  for (JytIoAsyncRequest *request = active; request; request = request->next) {
    request->cancel_revents = 0;
    for (size_t i = 0; i < request->entry_count; i++) {
      request->entries[i].revents = 0;
      JytValue handle_value = request->entries[i].handle;
      if (handle_value.kind == JYT_IO_HANDLE && jyt_io_tls_pending(handle_value.as.io_handle_value)) {
        request->entries[i].revents |= POLLIN;
        *tls_buffered_ready = 1;
      }
    }
  }
}

static int jyt_io_reactor_wait_persistent(JytIoAsyncRequest *active, int timeout_ms, int *wake_ready) {
  jyt_turn_flush_sends();
  (void)active;
  *wake_ready = 0;
  jyt_io_reactor_wait_calls++;
#if defined(__linux__)
  size_t capacity = jyt_io_reactor_registration_count + 1;
  struct epoll_event *events = (struct epoll_event *)jyt_xmalloc(sizeof(struct epoll_event) * capacity);
  int ready;
  do { ready = epoll_wait(jyt_io_reactor_queue, events, (int)capacity, timeout_ms); } while (ready < 0 && errno == EINTR);
  if (ready >= 0) {
    for (int i = 0; i < ready; i++) {
      JytIoReactorRegistration *registration = (JytIoReactorRegistration *)events[i].data.ptr;
      if (!registration) { *wake_ready = 1; continue; }
      if (!registration->active || !registration->request) continue;
      short revents = jyt_io_poll_events_from_epoll(events[i].events);
      if (registration->cancel) registration->request->cancel_revents |= revents;
      else if (registration->entry_index < registration->request->entry_count) registration->request->entries[registration->entry_index].revents |= revents;
    }
  }
  free(events);
  return ready;
#elif defined(__APPLE__) || defined(__FreeBSD__) || defined(__OpenBSD__) || defined(__NetBSD__)
  size_t capacity = (jyt_io_reactor_registration_count * 2) + 1;
  struct kevent *events = (struct kevent *)jyt_xmalloc(sizeof(struct kevent) * capacity);
  struct timespec timeout;
  struct timespec *timeout_ptr = NULL;
  if (timeout_ms >= 0) { timeout.tv_sec = timeout_ms / 1000; timeout.tv_nsec = (timeout_ms % 1000) * 1000000L; timeout_ptr = &timeout; }
  int ready;
  do { ready = kevent(jyt_io_reactor_queue, NULL, 0, events, (int)capacity, timeout_ptr); } while (ready < 0 && errno == EINTR);
  if (ready >= 0) {
    for (int i = 0; i < ready; i++) {
      JytIoReactorRegistration *registration = (JytIoReactorRegistration *)events[i].udata;
      if (!registration) { *wake_ready = 1; continue; }
      if (!registration->active || !registration->request) continue;
      short revents = 0;
      if (events[i].filter == EVFILT_READ) revents |= POLLIN;
      if (events[i].filter == EVFILT_WRITE) revents |= POLLOUT;
      if (events[i].flags & EV_EOF) revents |= POLLHUP;
      if (events[i].flags & EV_ERROR) revents |= POLLERR;
      if (registration->cancel) registration->request->cancel_revents |= revents;
      else if (registration->entry_index < registration->request->entry_count) registration->request->entries[registration->entry_index].revents |= revents;
    }
  }
  free(events);
  return ready;
#else
  size_t count = jyt_io_reactor_registration_count + 1;
  struct pollfd *fds = (struct pollfd *)jyt_xmalloc(sizeof(struct pollfd) * count);
  JytIoReactorRegistration **registrations = (JytIoReactorRegistration **)jyt_xmalloc(sizeof(JytIoReactorRegistration *) * count);
  size_t index = 0;
  fds[index].fd = jyt_io_reactor_wake[0]; fds[index].events = POLLIN; fds[index].revents = 0; registrations[index++] = NULL;
  for (JytIoAsyncRequest *request = active; request; request = request->next) {
    for (size_t i = 0; i < request->entry_count; i++) {
      fds[index].fd = request->entries[i].fd; fds[index].events = request->entries[i].events; fds[index].revents = 0; registrations[index++] = &request->entries[i].registration;
    }
    fds[index].fd = request->cancel_fd; fds[index].events = POLLIN; fds[index].revents = 0; registrations[index++] = &request->cancel_registration;
  }
  int ready;
  do { ready = poll(fds, index, timeout_ms); } while (ready < 0 && errno == EINTR);
  if (ready >= 0) {
    for (size_t i = 0; i < index; i++) {
      if (!fds[i].revents) continue;
      JytIoReactorRegistration *registration = registrations[i];
      if (!registration) { *wake_ready = 1; continue; }
      if (registration->cancel) registration->request->cancel_revents |= fds[i].revents;
      else registration->request->entries[registration->entry_index].revents |= fds[i].revents;
    }
  }
  free(registrations); free(fds); return ready;
#endif
}

static void jyt_io_reactor_append_active(JytIoAsyncRequest **active, JytIoAsyncRequest *request) {
  request->next = NULL;
  if (!*active) { *active = request; return; }
  JytIoAsyncRequest *tail = *active;
  while (tail->next) tail = tail->next;
  tail->next = request;
}

static void jyt_io_reactor_fail_request(JytIoAsyncRequest *request, const char *code, const char *message) {
  JytJsonObject *completion = jyt_json_object_new();
  jyt_json_object_set_take(completion, "kind", jyt_string("io_completion"));
  jyt_json_object_set_take(completion, "request_id", jyt_int((long)request->id));
  jyt_json_object_set_take(completion, "tag", jyt_value_clone(request->tag));
  jyt_json_object_set_take(completion, "result", jyt_result_error_cstr(code, message));
  jyt_actor_send_move_value(request->watcher, jyt_json_value_take(completion));
}

static void *jyt_io_reactor_main(void *unused) {
  (void)unused;
  JytIoAsyncRequest *active = NULL;
  for (;;) {
    JytIoAsyncRequest *pending = jyt_io_reactor_take_pending();
    while (pending) {
      JytIoAsyncRequest *next = pending->next;
      pending->next = NULL;
      if (jyt_io_reactor_register_request(pending)) jyt_io_reactor_append_active(&active, pending);
      else { jyt_io_reactor_fail_request(pending, "reactor_register_failed", strerror(errno)); jyt_io_async_request_free(pending); }
      pending = next;
    }

    pthread_mutex_lock(&jyt_io_reactor_mutex);
    int shutting_down = jyt_io_reactor_shutting_down;
    pthread_mutex_unlock(&jyt_io_reactor_mutex);
    if (shutting_down) {
      while (active) {
        JytIoAsyncRequest *next = active->next;
        jyt_io_reactor_unregister_request(active);
        jyt_io_async_deliver(active, 0, 1);
        jyt_io_reactor_completions++;
        jyt_io_async_request_free(active);
        active = next;
      }
      break;
    }

    int timeout = -1;
    unsigned long long now = jyt_now_ns();
    for (JytIoAsyncRequest *request = active; request; request = request->next) {
      if (request->timeout_ms >= 0) {
        long remaining = request->deadline_ns <= now ? 0 : (long)((request->deadline_ns - now + 999999ULL) / 1000000ULL);
        if (timeout < 0 || remaining < timeout) timeout = (int)remaining;
      }
    }
    int tls_buffered_ready = 0;
    jyt_io_reactor_reset_events(active, &tls_buffered_ready);
    int wake_ready = 0;
    int ready = jyt_io_reactor_wait_persistent(active, tls_buffered_ready ? 0 : timeout, &wake_ready);
    if (wake_ready) {
      char buffer[128];
      while (read(jyt_io_reactor_wake[0], buffer, sizeof(buffer)) > 0) {}
    }

    now = jyt_now_ns();
    JytIoAsyncRequest **link = &active;
    while (*link) {
      JytIoAsyncRequest *request = *link;
      int cancelled = (request->cancel_revents & (POLLIN | POLLHUP | POLLERR | POLLNVAL)) != 0;
      int has_ready = 0;
      for (size_t i = 0; i < request->entry_count; i++) if (request->entries[i].revents) { has_ready = 1; break; }
      int timed_out = request->timeout_ms >= 0 && now >= request->deadline_ns;
      if (cancelled || has_ready || timed_out || ready < 0) {
        *link = request->next;
        request->next = NULL;
        jyt_io_reactor_unregister_request(request);
        if (ready < 0) jyt_io_reactor_fail_request(request, "reactor_wait_failed", strerror(errno));
        else jyt_io_async_deliver(request, timed_out && !has_ready && !cancelled, cancelled);
        jyt_io_reactor_completions++;
        jyt_io_async_request_free(request);
      } else link = &request->next;
    }
  }
  return NULL;
}

static int jyt_io_reactor_backend_initialize(void) {
#if defined(__linux__)
  jyt_io_reactor_queue = epoll_create1(EPOLL_CLOEXEC);
  if (jyt_io_reactor_queue < 0) return 0;
  struct epoll_event event; memset(&event, 0, sizeof(event));
  event.events = EPOLLIN | EPOLLERR | EPOLLHUP;
  event.data.ptr = NULL;
  if (epoll_ctl(jyt_io_reactor_queue, EPOLL_CTL_ADD, jyt_io_reactor_wake[0], &event) != 0) return 0;
#elif defined(__APPLE__) || defined(__FreeBSD__) || defined(__OpenBSD__) || defined(__NetBSD__)
  jyt_io_reactor_queue = kqueue();
  if (jyt_io_reactor_queue < 0) return 0;
  struct kevent change;
  EV_SET(&change, (uintptr_t)jyt_io_reactor_wake[0], EVFILT_READ, EV_ADD | EV_ENABLE, 0, 0, NULL);
  if (kevent(jyt_io_reactor_queue, &change, 1, NULL, 0, NULL) != 0) return 0;
#elif defined(_WIN32)
  if (!jyt_win_runtime_start(&jyt_io_win_iocp_runtime, 0UL)) return 0;
  jyt_io_reactor_queue = 1;
#else
  jyt_io_reactor_queue = -1;
#endif
  return 1;
}

static void jyt_io_reactor_initialize(void) {
  if (pipe(jyt_io_reactor_wake) != 0) return;
  int flags = fcntl(jyt_io_reactor_wake[0], F_GETFL, 0);
  if (flags >= 0) fcntl(jyt_io_reactor_wake[0], F_SETFL, flags | O_NONBLOCK);
  flags = fcntl(jyt_io_reactor_wake[1], F_GETFL, 0);
  if (flags >= 0) fcntl(jyt_io_reactor_wake[1], F_SETFL, flags | O_NONBLOCK);
  if (!jyt_io_reactor_backend_initialize()) {
    if (jyt_io_reactor_queue >= 0) close(jyt_io_reactor_queue);
    close(jyt_io_reactor_wake[0]); close(jyt_io_reactor_wake[1]);
    jyt_io_reactor_queue = -1; jyt_io_reactor_wake[0] = -1; jyt_io_reactor_wake[1] = -1;
    return;
  }
  if (pthread_create(&jyt_io_reactor_thread, NULL, jyt_io_reactor_main, NULL) != 0) {
    if (jyt_io_reactor_queue >= 0) close(jyt_io_reactor_queue);
    close(jyt_io_reactor_wake[0]); close(jyt_io_reactor_wake[1]);
    jyt_io_reactor_queue = -1; jyt_io_reactor_wake[0] = -1; jyt_io_reactor_wake[1] = -1;
    return;
  }
  jyt_io_reactor_thread_started = 1;
  jyt_io_reactor_available = 1;
}

/* ---- HTTP/1.1 client keep-alive connection pool (bounded, thread-safe, idle-TTL + poll-health checked) ---- */
#define JYT_HTTP_POOL_MAX_TOTAL 32
#define JYT_HTTP_POOL_MAX_PER_KEY 4
#define JYT_HTTP_POOL_IDLE_NS (30ULL * 1000000000ULL)

typedef struct {
  int used;
  int is_tls;
  int fd;
  long port;
  char *key;
  char *host;
  JytIoHandle *io_handle;
  unsigned long long stored_ns;
} JytHttpPoolEntry;

static pthread_mutex_t jyt_http_pool_mutex = PTHREAD_MUTEX_INITIALIZER;
static JytHttpPoolEntry jyt_http_pool_entries[JYT_HTTP_POOL_MAX_TOTAL];

static void jyt_http_pool_entry_close_locked(JytHttpPoolEntry *e) {
  if (!e->used) return;
  if (e->is_tls && e->io_handle) {
    JytIoHandle *h = e->io_handle;
    e->io_handle = NULL;
    jyt_value_release(jyt_io_handle_value_take(h));
  } else if (!e->is_tls && e->fd >= 0) {
    close(e->fd);
    e->fd = -1;
  }
  free(e->key);
  free(e->host);
  e->key = NULL;
  e->host = NULL;
  e->port = 0;
  e->is_tls = 0;
  e->stored_ns = 0;
  e->used = 0;
}

static int jyt_http_pool_entry_alive_locked(const JytHttpPoolEntry *e, unsigned long long now_ns) {
  if (!e->used) return 0;
  if (now_ns >= e->stored_ns && (now_ns - e->stored_ns) > JYT_HTTP_POOL_IDLE_NS) return 0;
  int check_fd = -1;
  if (e->is_tls) {
    if (!e->io_handle || e->io_handle->closed) return 0;
    if (jyt_io_unread(e->io_handle) != 0 || jyt_io_tls_pending(e->io_handle) != 0) return 0;
    check_fd = e->io_handle->fd;
  } else {
    if (e->fd < 0) return 0;
    check_fd = e->fd;
  }
  if (check_fd >= 0) {
    struct pollfd pfd;
    pfd.fd = check_fd;
    pfd.events = POLLIN | POLLERR | POLLHUP;
    pfd.revents = 0;
    int pr = poll(&pfd, 1, 0);
    /* An idle keep-alive socket must have zero unread bytes, zero EOF, and zero error flags. */
    if (pr != 0) return 0;
  }
  return 1;
}

static void jyt_http_pool_shutdown(void) {
  pthread_mutex_lock(&jyt_http_pool_mutex);
  for (int i = 0; i < JYT_HTTP_POOL_MAX_TOTAL; i++) {
    jyt_http_pool_entry_close_locked(&jyt_http_pool_entries[i]);
  }
  pthread_mutex_unlock(&jyt_http_pool_mutex);
}

JytValue *jyt_llvm_http_pool_take_value(JytValue *key_val) {
  if (!key_val || key_val->kind != JYT_STRING) return jyt_llvm_box_value(jyt_nil());
  const char *key = jyt_string_value_data(key_val);
  size_t klen = jyt_string_value_length(key_val);
  if (!key || klen == 0) return jyt_llvm_box_value(jyt_nil());
  unsigned long long now_ns = jyt_now_ns();
  JytValue result = jyt_nil();
  pthread_mutex_lock(&jyt_http_pool_mutex);
  int best = -1;
  for (int i = 0; i < JYT_HTTP_POOL_MAX_TOTAL; i++) {
    JytHttpPoolEntry *e = &jyt_http_pool_entries[i];
    if (!e->used) continue;
    if (!jyt_http_pool_entry_alive_locked(e, now_ns)) {
      jyt_http_pool_entry_close_locked(e);
      continue;
    }
    if (strlen(e->key) == klen && memcmp(e->key, key, klen) == 0) {
      if (best < 0 || e->stored_ns > jyt_http_pool_entries[best].stored_ns) best = i;
    }
  }
  if (best >= 0) {
    JytHttpPoolEntry *e = &jyt_http_pool_entries[best];
    if (e->is_tls && e->io_handle) {
      result = jyt_io_handle_value_take(e->io_handle);
      e->io_handle = NULL;
    } else if (!e->is_tls && e->fd >= 0) {
      result = jyt_net_fd_value("net_connection_fd", e->fd, e->host ? e->host : "", e->port, "connected");
      e->fd = -1;
    }
    free(e->key);
    free(e->host);
    e->key = NULL;
    e->host = NULL;
    e->port = 0;
    e->is_tls = 0;
    e->stored_ns = 0;
    e->used = 0;
  }
  pthread_mutex_unlock(&jyt_http_pool_mutex);
  return jyt_llvm_box_value(result);
}

int64_t jyt_llvm_http_pool_put_value(JytValue *key_val, JytValue *conn_val, int64_t is_tls) {
  if (!key_val || key_val->kind != JYT_STRING || !conn_val) return 0;
  const char *key = jyt_string_value_data(key_val);
  size_t klen = jyt_string_value_length(key_val);
  if (!key || klen == 0) return 0;
  int fd = -1;
  long port = 0;
  char *host_dup = NULL;
  JytIoHandle *io_h = NULL;
  if (is_tls) {
    if (conn_val->kind != JYT_IO_HANDLE || !conn_val->as.io_handle_value) return 0;
    io_h = conn_val->as.io_handle_value;
    if (io_h->closed || jyt_io_unread(io_h) != 0 || jyt_io_tls_pending(io_h) != 0) return 0;
    if (io_h->fd >= 0) {
      struct pollfd pfd = { .fd = io_h->fd, .events = POLLIN | POLLERR | POLLHUP, .revents = 0 };
      if (poll(&pfd, 1, 0) != 0) return 0;
    }
  } else {
    fd = jyt_net_fd_from_value(*conn_val);
    if (fd < 0) return 0;
    struct pollfd pfd = { .fd = fd, .events = POLLIN | POLLERR | POLLHUP, .revents = 0 };
    if (poll(&pfd, 1, 0) != 0) return 0;
    host_dup = jyt_object_field_cstr_dup(*conn_val, "host");
    port = jyt_object_field_int(*conn_val, "port", 0);
  }
  unsigned long long now_ns = jyt_now_ns();
  char *key_dup = (char *)malloc(klen + 1u);
  if (!key_dup) { free(host_dup); return 0; }
  memcpy(key_dup, key, klen);
  key_dup[klen] = '\0';

  pthread_mutex_lock(&jyt_http_pool_mutex);
  int same_key_count = 0;
  int oldest_same_key = -1;
  int free_slot = -1;
  int oldest_any = -1;
  for (int i = 0; i < JYT_HTTP_POOL_MAX_TOTAL; i++) {
    JytHttpPoolEntry *e = &jyt_http_pool_entries[i];
    if (e->used && !jyt_http_pool_entry_alive_locked(e, now_ns)) {
      jyt_http_pool_entry_close_locked(e);
    }
    if (!e->used) {
      if (free_slot < 0) free_slot = i;
      continue;
    }
    if (oldest_any < 0 || e->stored_ns < jyt_http_pool_entries[oldest_any].stored_ns) oldest_any = i;
    if (strlen(e->key) == klen && memcmp(e->key, key, klen) == 0) {
      same_key_count++;
      if (oldest_same_key < 0 || e->stored_ns < jyt_http_pool_entries[oldest_same_key].stored_ns) oldest_same_key = i;
    }
  }
  int slot = -1;
  if (same_key_count >= JYT_HTTP_POOL_MAX_PER_KEY && oldest_same_key >= 0) {
    jyt_http_pool_entry_close_locked(&jyt_http_pool_entries[oldest_same_key]);
    slot = oldest_same_key;
  } else if (free_slot >= 0) {
    slot = free_slot;
  } else if (oldest_any >= 0) {
    jyt_http_pool_entry_close_locked(&jyt_http_pool_entries[oldest_any]);
    slot = oldest_any;
  }
  if (slot < 0) {
    pthread_mutex_unlock(&jyt_http_pool_mutex);
    free(key_dup);
    free(host_dup);
    return 0;
  }
  JytHttpPoolEntry *dst = &jyt_http_pool_entries[slot];
  dst->used = 1;
  dst->is_tls = is_tls ? 1 : 0;
  dst->key = key_dup;
  dst->host = host_dup;
  dst->port = port;
  dst->stored_ns = now_ns;
  if (is_tls) {
    atomic_fetch_add_explicit(&io_h->refs, 1, memory_order_relaxed);
    dst->io_handle = io_h;
    dst->fd = -1;
  } else {
    dst->fd = fd;
    dst->io_handle = NULL;
  }
  pthread_mutex_unlock(&jyt_http_pool_mutex);
  jyt_rt_register_shutdown_hook(jyt_io_reactor_shutdown, 20);
  return 1;
}

JYT_RT_INTERNAL void jyt_io_reactor_shutdown(void) {
  jyt_http_pool_shutdown();
  pthread_mutex_lock(&jyt_io_reactor_mutex);
  if (!jyt_io_reactor_thread_started) { pthread_mutex_unlock(&jyt_io_reactor_mutex); return; }
  jyt_io_reactor_shutting_down = 1;
  pthread_mutex_unlock(&jyt_io_reactor_mutex);
  if (jyt_io_reactor_wake[1] >= 0) { ssize_t _w = write(jyt_io_reactor_wake[1], "s", 1); (void)_w; }
  pthread_join(jyt_io_reactor_thread, NULL);
  jyt_io_reactor_thread_started = 0;
  jyt_io_reactor_available = 0;
  if (jyt_io_reactor_queue >= 0) close(jyt_io_reactor_queue);
  if (jyt_io_reactor_wake[0] >= 0) close(jyt_io_reactor_wake[0]);
  if (jyt_io_reactor_wake[1] >= 0) close(jyt_io_reactor_wake[1]);
  jyt_io_reactor_queue = -1; jyt_io_reactor_wake[0] = -1; jyt_io_reactor_wake[1] = -1;
  const char *stats = getenv("JYT_REACTOR_STATS");
  if (stats && *stats && strcmp(stats, "0") != 0) {
    fprintf(stderr, "JYT_REACTOR_STATS {\"backend\":\"%s\",\"active_registrations\":%zu,\"peak_registrations\":%zu,\"register_calls\":%llu,\"unregister_calls\":%llu,\"wait_calls\":%llu,\"completions\":%llu}\n",
      jyt_io_native_reactor_name(), jyt_io_reactor_registration_count, jyt_io_reactor_peak_registrations,
      jyt_io_reactor_register_calls, jyt_io_reactor_unregister_calls, jyt_io_reactor_wait_calls, jyt_io_reactor_completions);
  }
}

JytValue jyt_io_reactor_backend_builtin(void) {
  jyt_rt_register_shutdown_hook(jyt_io_reactor_shutdown, 20);
  pthread_once(&jyt_io_reactor_once, jyt_io_reactor_initialize);
  return jyt_string(jyt_io_reactor_available ? jyt_io_native_reactor_name() : "unavailable");
}

JytValue jyt_io_select_async_builtin(JytValue handles_value, JytValue timeout_value, JytValue watcher_value, JytValue tag_value) {
  long timeout = timeout_value.kind == JYT_INT ? timeout_value.as.int_value : -1;
  if (handles_value.kind != JYT_ARRAY || !handles_value.as.array_value) {
    jyt_value_release(handles_value); jyt_value_release(timeout_value); jyt_value_release(watcher_value); jyt_value_release(tag_value);
    return jyt_io_error("select_async_invalid", "Io.select_async expects an array of handles");
  }
  if (watcher_value.kind != JYT_ACTOR || !watcher_value.as.actor_value) {
    jyt_value_release(handles_value); jyt_value_release(timeout_value); jyt_value_release(watcher_value); jyt_value_release(tag_value);
    return jyt_io_error("select_async_invalid", "Io.select_async expects an actor watcher");
  }
  jyt_rt_register_shutdown_hook(jyt_io_reactor_shutdown, 20);
  pthread_once(&jyt_io_reactor_once, jyt_io_reactor_initialize);
  pthread_mutex_lock(&jyt_io_reactor_mutex);
  int unavailable = !jyt_io_reactor_available || jyt_io_reactor_shutting_down;
  pthread_mutex_unlock(&jyt_io_reactor_mutex);
  if (unavailable) {
    jyt_value_release(handles_value); jyt_value_release(timeout_value); jyt_value_release(watcher_value); jyt_value_release(tag_value);
    return jyt_io_error("reactor_unavailable", "could not start the readiness reactor");
  }
  size_t input_count = handles_value.as.array_value->count;
  JytIoAsyncEntry *entries = input_count ? (JytIoAsyncEntry *)jyt_xmalloc(sizeof(JytIoAsyncEntry) * input_count) : NULL;
  size_t entry_count = 0;
  for (size_t i = 0; i < input_count; i++) {
    JytValue item = jyt_json_array_get_elem(handles_value.as.array_value, i);
    JytValue handle_value = jyt_nil();
    short interests = POLLIN;
    if (item.kind == JYT_IO_HANDLE) handle_value = jyt_value_clone(item);
    else if (item.kind == JYT_JSON) {
      handle_value = jyt_json_get_key_borrowed(&item, "handle");
      JytValue readable = jyt_json_get_key_borrowed(&item, "readable");
      JytValue writable = jyt_json_get_key_borrowed(&item, "writable");
      int has_readable = readable.kind == JYT_BOOL;
      int has_writable = writable.kind == JYT_BOOL;
      if (has_readable || has_writable) {
        interests = 0;
        if (has_readable && readable.as.bool_value) interests |= POLLIN;
        if (has_writable && writable.as.bool_value) interests |= POLLOUT;
      }
      jyt_value_release(readable); jyt_value_release(writable);
    }
    if (handle_value.kind != JYT_IO_HANDLE || !handle_value.as.io_handle_value || interests == 0) { jyt_value_release(handle_value); continue; }
    JytIoHandle *handle = handle_value.as.io_handle_value;
    pthread_mutex_lock(&handle->mutex);
    int duplicated = (!handle->closed && handle->fd >= 0) ? dup(handle->fd) : -1;
    pthread_mutex_unlock(&handle->mutex);
    if (duplicated < 0) { jyt_value_release(handle_value); continue; }
    entries[entry_count].fd = duplicated;
    entries[entry_count].source_index = (long)i;
    entries[entry_count].events = interests;
    entries[entry_count].revents = 0;
    entries[entry_count].handle = handle_value;
    memset(&entries[entry_count].registration, 0, sizeof(entries[entry_count].registration));
    entry_count++;
  }
  int cancel_pipe[2];
  if (pipe(cancel_pipe) != 0) {
    for (size_t i = 0; i < entry_count; i++) { close(entries[i].fd); jyt_value_release(entries[i].handle); }
    free(entries); jyt_value_release(handles_value); jyt_value_release(timeout_value); jyt_value_release(watcher_value); jyt_value_release(tag_value);
    return jyt_io_error("select_async_failed", strerror(errno));
  }
  int cancel_duplicate = dup(cancel_pipe[0]);
  if (cancel_duplicate < 0) {
    close(cancel_pipe[0]); close(cancel_pipe[1]);
    for (size_t i = 0; i < entry_count; i++) { close(entries[i].fd); jyt_value_release(entries[i].handle); }
    free(entries); jyt_value_release(handles_value); jyt_value_release(timeout_value); jyt_value_release(watcher_value); jyt_value_release(tag_value);
    return jyt_io_error("select_async_failed", strerror(errno));
  }
  JytIoHandle *cancel_handle = jyt_io_handle_new(JYT_IO_CANCEL, cancel_pipe[0], NULL, "async-select-cancel");
  cancel_handle->pid = (pid_t)cancel_pipe[1];
  JytIoAsyncRequest *request = (JytIoAsyncRequest *)jyt_xmalloc(sizeof(JytIoAsyncRequest));
  memset(request, 0, sizeof(*request));
  pthread_mutex_lock(&jyt_io_reactor_mutex);
  request->id = jyt_io_reactor_next_id++;
  pthread_mutex_unlock(&jyt_io_reactor_mutex);
  request->entries = entries;
  request->entry_count = entry_count;
  request->cancel_fd = cancel_duplicate;
  request->timeout_ms = timeout;
  request->deadline_ns = timeout >= 0 ? jyt_now_ns() + (unsigned long long)timeout * 1000000ULL : 0;
  request->watcher = jyt_value_clone(watcher_value);
  request->tag = jyt_value_clone(tag_value);
  request->registered = 0;
  request->next = NULL;
  pthread_mutex_lock(&jyt_io_reactor_mutex);
  if (jyt_io_reactor_shutting_down) {
    pthread_mutex_unlock(&jyt_io_reactor_mutex);
    jyt_io_async_request_free(request);
    jyt_value_release(handles_value); jyt_value_release(timeout_value); jyt_value_release(watcher_value); jyt_value_release(tag_value);
    jyt_value_release(jyt_io_handle_value_take(cancel_handle));
    return jyt_io_error("reactor_unavailable", "readiness reactor is shutting down");
  }
  if (jyt_io_reactor_pending_tail) jyt_io_reactor_pending_tail->next = request;
  else jyt_io_reactor_pending_head = request;
  jyt_io_reactor_pending_tail = request;
  pthread_mutex_unlock(&jyt_io_reactor_mutex);
  if (jyt_io_reactor_wake[1] >= 0) { ssize_t _w = write(jyt_io_reactor_wake[1], "w", 1); (void)_w; }
  JytJsonObject *out = jyt_json_object_new();
  jyt_json_object_set_take(out, "id", jyt_int((long)request->id));
  jyt_json_object_set_take(out, "cancel_token", jyt_io_handle_value_take(cancel_handle));
  jyt_value_release(handles_value); jyt_value_release(timeout_value); jyt_value_release(watcher_value); jyt_value_release(tag_value);
  return jyt_result_ok_take(jyt_json_value_take(out));
}

JytValue jyt_io_select_builtin(JytValue handles_value, JytValue timeout_value) {
  jyt_turn_flush_sends();
  long timeout = timeout_value.kind == JYT_INT ? timeout_value.as.int_value : -1;
  if (handles_value.kind != JYT_ARRAY || !handles_value.as.array_value) { jyt_value_release(handles_value); jyt_value_release(timeout_value); return jyt_io_error("select_invalid", "Io.select expects an array of handles"); }
  size_t count = handles_value.as.array_value->count;
  struct pollfd *fds = count ? (struct pollfd *)jyt_xmalloc(sizeof(struct pollfd) * count) : NULL;
  long *source_indices = count ? (long *)jyt_xmalloc(sizeof(long) * count) : NULL;
  size_t valid_count = 0;
  int tls_buffered_ready = 0;
  for (size_t i = 0; i < count; i++) {
    JytValue item = jyt_json_array_get_elem(handles_value.as.array_value, i);
    if (jyt_value_is_string_literal(item, "stdin")) {
      fds[valid_count].fd = STDIN_FILENO;
      fds[valid_count].events = POLLIN;
      fds[valid_count].revents = 0;
      source_indices[valid_count] = (long)i;
      valid_count++;
    } else if (item.kind == JYT_IO_HANDLE && item.as.io_handle_value && !item.as.io_handle_value->closed && item.as.io_handle_value->fd >= 0) {
      fds[valid_count].fd = item.as.io_handle_value->fd;
      fds[valid_count].events = POLLIN;
      fds[valid_count].revents = 0;
      source_indices[valid_count] = (long)i;
      if (jyt_io_tls_pending(item.as.io_handle_value) || jyt_io_unread(item.as.io_handle_value) > 0) {
        fds[valid_count].revents |= POLLIN;
        tls_buffered_ready = 1;
      }
      valid_count++;
    }
  }
  int ready; do { ready = poll(fds, valid_count, tls_buffered_ready ? 0 : (int)timeout); } while (ready < 0 && errno == EINTR);
  if (ready >= 0 && tls_buffered_ready) {
    for (size_t j = 0; j < valid_count; j++) {
      JytValue item = jyt_json_array_get_elem(handles_value.as.array_value, (size_t)source_indices[j]);
      if (item.kind == JYT_IO_HANDLE && (jyt_io_tls_pending(item.as.io_handle_value) || jyt_io_unread(item.as.io_handle_value) > 0)) fds[j].revents |= POLLIN;
    }
  }
  JytJsonArray *items = jyt_json_array_new();
  long ready_count = 0;
  if (ready >= 0) {
    for (size_t j = 0; j < valid_count; j++) {
      if (fds[j].revents) {
        JytValue item = jyt_json_array_get_elem(handles_value.as.array_value, (size_t)source_indices[j]);
        JytJsonObject *entry = jyt_json_object_new();
        jyt_json_object_set_take(entry, "index", jyt_int(source_indices[j]));
        jyt_json_object_set_take(entry, "handle", jyt_value_clone(item));
        jyt_json_object_set_take(entry, "readable", jyt_bool((fds[j].revents & (POLLIN | POLLHUP)) != 0));
        jyt_json_object_set_take(entry, "writable", jyt_bool((fds[j].revents & POLLOUT) != 0));
        jyt_json_object_set_take(entry, "error", jyt_bool((fds[j].revents & (POLLERR | POLLNVAL)) != 0));
        jyt_json_array_append_take(items, jyt_json_value_take(entry));
        ready_count++;
      }
    }
  }
  free(source_indices); free(fds); jyt_value_release(handles_value); jyt_value_release(timeout_value);
  if (ready < 0) { JytValue v = jyt_json_array_value_take(items); jyt_value_release(v); return jyt_io_error("select_failed", strerror(errno)); }
  JytJsonObject *out = jyt_json_object_new();
  jyt_json_object_set_take(out, "ready", jyt_json_array_value_take(items));
  jyt_json_object_set_take(out, "count", jyt_int(ready_count));
  jyt_json_object_set_take(out, "timed_out", jyt_bool(ready_count == 0));
  return jyt_result_ok_take(jyt_json_value_take(out));
}

JytValue jyt_net_listen_loopback_builtin(void) {
  jyt_browser_capability_require("network access");
  int fd = jyt_socket_cloexec(AF_INET, SOCK_STREAM, 0);
  if (fd < 0) return jyt_net_result_error_errno("net_listen_failed", "socket failed");
  int yes = 1;
  setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
  struct sockaddr_in addr;
  memset(&addr, 0, sizeof(addr));
  addr.sin_family = AF_INET;
  addr.sin_addr.s_addr = htonl(0x7f000001u);
  addr.sin_port = htons(0);
  if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) { JytValue e = jyt_net_result_error_errno("net_listen_failed", "bind failed"); close(fd); return e; }
  if (listen(fd, JYT_LISTEN_BACKLOG) != 0) { JytValue e = jyt_net_result_error_errno("net_listen_failed", "listen failed"); close(fd); return e; }
  socklen_t len = sizeof(addr);
  if (getsockname(fd, (struct sockaddr *)&addr, &len) != 0) { JytValue e = jyt_net_result_error_errno("net_listen_failed", "getsockname failed"); close(fd); return e; }
  return jyt_result_ok_take(jyt_net_fd_value("net_listener_fd", fd, "127.0.0.1", ntohs(addr.sin_port), "listening"));
}

JytValue jyt_net_connect_loopback_builtin(JytValue listener) {
  jyt_browser_capability_require("network access");
  long port = jyt_object_field_int(listener, "port", 0);
  int fd = jyt_socket_cloexec(AF_INET, SOCK_STREAM, 0);
  if (fd < 0) { jyt_value_release(listener); return jyt_net_result_error_errno("net_connect_failed", "socket failed"); }
  struct sockaddr_in addr;
  memset(&addr, 0, sizeof(addr));
  addr.sin_family = AF_INET;
  addr.sin_addr.s_addr = htonl(0x7f000001u);
  addr.sin_port = htons((uint16_t)port);
  if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) { JytValue e = jyt_net_result_error_errno("net_connect_failed", "connect failed"); close(fd); jyt_value_release(listener); return e; }
  jyt_value_release(listener);
  return jyt_result_ok_take(jyt_net_fd_value("net_connection_fd", fd, "127.0.0.1", port, "connected"));
}

JytValue jyt_net_connect_host_builtin(JytValue host_value, JytValue port_value) {
  /* Owned C entry arguments stay visible to ordinary recovery until moved or retired. */
  void *owned_slots[] = {&host_value, &port_value};
  JytFrameCleanup owned_frame;
  jyt_frame_cleanup_push(&owned_frame, owned_slots, "VV", 2);
  if (!jyt_cstr_value_require(host_value, "net_connect_host host_value")) {
    jyt_value_release(host_value); host_value = jyt_nil(); jyt_value_release(port_value); port_value = jyt_nil();
    { JytValue returned = jyt_nil(); jyt_frame_cleanup_pop(&owned_frame); return returned; }
  }

  jyt_browser_capability_require("network access");
  JytCstrLease host_lease;
  const char *host = host_value.kind == JYT_STRING ? jyt_cstr_lease_take(&host_lease, &host_value, "jyt_net_connect_host_builtin host") : NULL;
  int host_leased = host != NULL;
  long port = port_value.kind == JYT_INT ? port_value.as.int_value : 0;
  if (!host || port <= 0 || port > 65535) {
    if (host_leased) { jyt_cstr_lease_close(&host_lease); } jyt_value_release(host_value); host_value = jyt_nil(); jyt_value_release(port_value); port_value = jyt_nil();
    { JytValue returned = jyt_result_error_cstr("net_connect_failed", "Net.connect_host expects host string and TCP port"); jyt_frame_cleanup_pop(&owned_frame); return returned; }
  }
  char port_text[32];
  char error[256];
  snprintf(port_text, sizeof(port_text), "%ld", port);
  int fd = jyt_tcp_connect_host_cstr(host, port_text, error, sizeof(error));
  if (fd < 0) {
    if (host_leased) { jyt_cstr_lease_close(&host_lease); } jyt_value_release(host_value); host_value = jyt_nil(); jyt_value_release(port_value); port_value = jyt_nil();
    { JytValue returned = jyt_result_error_cstr("net_connect_failed", error); jyt_frame_cleanup_pop(&owned_frame); return returned; }
  }
  JytValue out = jyt_result_ok_take(jyt_net_fd_value("net_connection_fd", fd, host, port, "connected"));
  if (host_leased) { jyt_cstr_lease_close(&host_lease); } jyt_value_release(host_value); host_value = jyt_nil(); jyt_value_release(port_value); port_value = jyt_nil();
  { JytValue returned = out; jyt_frame_cleanup_pop(&owned_frame); return returned; }
}

JytValue jyt_net_accept_one_builtin(JytValue listener) {
  jyt_browser_capability_require("network access");
  int lfd = jyt_net_fd_from_value(listener);
  struct sockaddr_in addr;
  socklen_t len = sizeof(addr);
  int fd = jyt_accept_cloexec(lfd, (struct sockaddr *)&addr, &len);
  if (fd < 0) { jyt_value_release(listener); return jyt_net_result_error_errno("net_accept_failed", "accept failed"); }
  long port = ntohs(addr.sin_port);
  jyt_value_release(listener);
  return jyt_result_ok_take(jyt_net_fd_value("net_connection_fd", fd, "127.0.0.1", port, "accepted"));
}

JytValue jyt_net_accept_one_timeout_builtin(JytValue listener, JytValue timeout_ms) {
  jyt_turn_flush_sends();
  jyt_browser_capability_require("network access");
  int lfd = jyt_net_fd_from_value(listener);
  long timeout = timeout_ms.kind == JYT_INT ? timeout_ms.as.int_value : 0;
  if (timeout < 0) timeout = 0;
  struct pollfd pfd;
  pfd.fd = lfd;
  pfd.events = POLLIN;
  pfd.revents = 0;
  int ready;
  do { ready = poll(&pfd, 1, (int)timeout); } while (ready < 0 && errno == EINTR);
  if (ready == 0) { jyt_value_release(listener); jyt_value_release(timeout_ms); return jyt_result_error_cstr("net_timeout", "accept timed out"); }
  if (ready < 0) { jyt_value_release(listener); jyt_value_release(timeout_ms); return jyt_net_result_error_errno("net_accept_failed", "poll failed"); }
  jyt_value_release(timeout_ms);
  return jyt_net_accept_one_builtin(listener);
}

static JytValue jyt_net_write_result_value(const char *kind, size_t sent, long chunks, const char *backpressure) {
  JytJsonObject *out = jyt_json_object_new();
  jyt_json_object_set_take(out, "kind", jyt_string(kind ? kind : "net_write"));
  jyt_json_object_set_take(out, "bytes", jyt_int((long)sent));
  if (chunks >= 0) jyt_json_object_set_take(out, "chunks", jyt_int(chunks));
  if (backpressure) jyt_json_object_set_take(out, "backpressure", jyt_string(backpressure));
  return jyt_result_ok_take(jyt_json_value_take(out));
}

JytValue jyt_net_write_all_builtin(JytValue connection, JytValue text) {
  int fd = jyt_net_fd_from_value(connection);
  const char *src = text.kind == JYT_STRING ? jyt_string_value_data(&text) : "";
  size_t len = text.kind == JYT_STRING ? jyt_string_length(&text) : 0;
  if (!jyt_write_all_fd_cstr(fd, src, len)) { jyt_value_release(connection); jyt_value_release(text); return jyt_net_result_error_errno("net_write_failed", "write failed"); }
  jyt_value_release(connection); jyt_value_release(text);
  return jyt_net_write_result_value("net_write", len, -1, NULL);
}

JytValue jyt_net_write_all_timeout_builtin(JytValue connection, JytValue text, JytValue timeout_ms) {
  int fd = jyt_net_fd_from_value(connection);
  const char *src = text.kind == JYT_STRING ? jyt_string_value_data(&text) : "";
  size_t len = text.kind == JYT_STRING ? jyt_string_length(&text) : 0;
  long timeout = timeout_ms.kind == JYT_INT ? timeout_ms.as.int_value : 0;
  size_t sent = 0;
  int timed_out = 0;
  int ok = jyt_write_all_fd_timeout_cstr(fd, src, len, timeout, &sent, &timed_out);
  jyt_value_release(connection); jyt_value_release(text); jyt_value_release(timeout_ms);
  if (!ok) {
    if (timed_out) return jyt_result_error_cstr("net_timeout", "write timed out");
    return jyt_net_result_error_errno("net_write_failed", "write failed");
  }
  return jyt_net_write_result_value("net_write", sent, -1, "pollout");
}

static const char *jyt_chunk_data_bytes(JytValue chunk, char **owned, size_t *length) {
  JytValue data = jyt_json_get_key_borrowed(&chunk, "data");
  JytTextView view = jyt_text_view(&data);
  if (view.length == SIZE_MAX) abort();
  char *out = (char *)jyt_xmalloc(view.length + 1);
  if (view.length) memcpy(out, view.data, view.length);
  out[view.length] = '\0';
  *length = view.length;
  free(view.owned);
  jyt_value_release(data);
  *owned = out;
  return out;
}

JytValue jyt_net_write_stream_builtin(JytValue connection, JytValue stream, JytValue timeout_ms) {
  int fd = jyt_net_fd_from_value(connection);
  long timeout = timeout_ms.kind == JYT_INT ? timeout_ms.as.int_value : 0;
  JytValue chunks = jyt_json_get_key_borrowed(&stream, "chunks");
  if (chunks.kind != JYT_ARRAY || !chunks.as.array_value) {
    jyt_value_release(connection); jyt_value_release(stream); jyt_value_release(timeout_ms); jyt_value_release(chunks);
    return jyt_result_error_cstr("net_stream_failed", "Net.write_stream expects an http body_stream value");
  }
  size_t sent = 0;
  long chunk_count = 0;
  for (size_t i = 0; i < chunks.as.array_value->count; i++) {
    JytValue chunk = jyt_json_array_get_elem(chunks.as.array_value, i);
    char *owned = NULL;
    size_t data_len = 0;
    const char *data = jyt_chunk_data_bytes(chunk, &owned, &data_len);
    char header[64];
    int header_len = snprintf(header, sizeof(header), "%zx\r\n", data_len);
    size_t part_sent = 0;
    int timed_out = 0;
    if (header_len < 0 || !jyt_write_all_fd_timeout_cstr(fd, header, (size_t)header_len, timeout, &part_sent, &timed_out)) {
      free(owned); jyt_value_release(connection); jyt_value_release(stream); jyt_value_release(timeout_ms); jyt_value_release(chunks);
      if (timed_out) return jyt_result_error_cstr("net_timeout", "stream write timed out");
      return jyt_net_result_error_errno("net_stream_failed", "write failed");
    }
    sent += part_sent;
    if (!jyt_write_all_fd_timeout_cstr(fd, data ? data : "", data_len, timeout, &part_sent, &timed_out)) {
      free(owned); jyt_value_release(connection); jyt_value_release(stream); jyt_value_release(timeout_ms); jyt_value_release(chunks);
      if (timed_out) return jyt_result_error_cstr("net_timeout", "stream write timed out");
      return jyt_net_result_error_errno("net_stream_failed", "write failed");
    }
    sent += part_sent;
    if (!jyt_write_all_fd_timeout_cstr(fd, "\r\n", 2, timeout, &part_sent, &timed_out)) {
      free(owned); jyt_value_release(connection); jyt_value_release(stream); jyt_value_release(timeout_ms); jyt_value_release(chunks);
      if (timed_out) return jyt_result_error_cstr("net_timeout", "stream write timed out");
      return jyt_net_result_error_errno("net_stream_failed", "write failed");
    }
    sent += part_sent;
    chunk_count++;
    free(owned);
  }
  size_t part_sent = 0;
  int timed_out = 0;
  if (!jyt_write_all_fd_timeout_cstr(fd, "0\r\n\r\n", 5, timeout, &part_sent, &timed_out)) {
    jyt_value_release(connection); jyt_value_release(stream); jyt_value_release(timeout_ms); jyt_value_release(chunks);
    if (timed_out) return jyt_result_error_cstr("net_timeout", "stream write timed out");
    return jyt_net_result_error_errno("net_stream_failed", "write failed");
  }
  sent += part_sent;
  jyt_value_release(connection); jyt_value_release(stream); jyt_value_release(timeout_ms); jyt_value_release(chunks);
  return jyt_net_write_result_value("net_stream_write", sent, chunk_count, "pollout");
}

static JytValue jyt_net_read_some_impl(JytValue connection, JytValue max_bytes) {
  jyt_turn_flush_sends();
  int fd = jyt_net_fd_from_value(connection);
  long requested = max_bytes.kind == JYT_INT ? max_bytes.as.int_value : 4096;
  if (requested <= 0) requested = 4096;
  if (requested > 65536) requested = 65536;
  char stack_buf[16384];
  size_t req_size = (size_t)requested;
  size_t first_want = req_size < sizeof(stack_buf) ? req_size : sizeof(stack_buf);
  ssize_t n;
  do { n = read(fd, stack_buf, first_want); } while (n < 0 && errno == EINTR);
  if (n < 0) {
    jyt_value_release(connection); jyt_value_release(max_bytes);
    return jyt_net_result_error_errno("net_read_failed", "read failed");
  }
  size_t total = (size_t)n;
  JytValue data_val;
  if (total == sizeof(stack_buf) && req_size > sizeof(stack_buf)) {
    struct pollfd pfd = { fd, POLLIN, 0 };
    if (poll(&pfd, 1, 0) > 0 && (pfd.revents & POLLIN)) {
      char *heap_buf = (char *)jyt_xmalloc(req_size);
      memcpy(heap_buf, stack_buf, total);
      ssize_t more;
      do { more = read(fd, heap_buf + total, req_size - total); } while (more < 0 && errno == EINTR);
      if (more > 0) total += (size_t)more;
      data_val = jyt_string_from_range(heap_buf, total);
      free(heap_buf);
    } else {
      data_val = jyt_string_from_range(stack_buf, total);
    }
  } else {
    data_val = jyt_string_from_range(stack_buf, total);
  }
  JytJsonObject *out = jyt_json_object_new();
  jyt_json_object_set_take(out, "kind", jyt_string("net_read"));
  jyt_json_object_set_take(out, "bytes", jyt_int((long)total));
  jyt_json_object_set_take(out, "data", data_val);
  jyt_value_release(connection); jyt_value_release(max_bytes);
  return jyt_result_ok_take(jyt_json_value_take(out));
}

JytValue jyt_net_read_some_builtin(JytValue connection, JytValue max_bytes) {
  return jyt_net_read_some_impl(connection, max_bytes);
}

JytValue jyt_net_read_some_timeout_builtin(JytValue connection, JytValue max_bytes, JytValue timeout_ms) {
  int fd = jyt_net_fd_from_value(connection);
  long timeout = timeout_ms.kind == JYT_INT ? timeout_ms.as.int_value : 0;
  if (timeout < 0) timeout = 0;
  int ready = jyt_wait_fd_readable(fd, timeout);
  if (ready == 0) { jyt_value_release(connection); jyt_value_release(max_bytes); jyt_value_release(timeout_ms); return jyt_result_error_cstr("net_timeout", "read timed out"); }
  if (ready < 0) { jyt_value_release(connection); jyt_value_release(max_bytes); jyt_value_release(timeout_ms); return jyt_net_result_error_errno("net_read_failed", "poll failed"); }
  jyt_value_release(timeout_ms);
  return jyt_net_read_some_impl(connection, max_bytes);
}

JytValue jyt_net_read_exact_timeout_builtin(JytValue connection, JytValue byte_count, JytValue timeout_ms) {
  jyt_turn_flush_sends();
  int fd = jyt_net_fd_from_value(connection);
  long requested = byte_count.kind == JYT_INT ? byte_count.as.int_value : 0;
  long timeout = timeout_ms.kind == JYT_INT ? timeout_ms.as.int_value : 0;
  if (requested < 0) requested = 0;
  if (timeout < 0) timeout = 0;
  size_t req_size = (size_t)requested;
  char stack_buf[16384];
  char *heap_buf = NULL;
  size_t cap = sizeof(stack_buf);
  if (req_size > sizeof(stack_buf)) {
    cap = req_size < 65536u ? req_size : 65536u;
    heap_buf = (char *)jyt_xmalloc(cap);
  }
  char *buf = heap_buf ? heap_buf : stack_buf;
  size_t total = 0;
  while (total < req_size) {
    int ready = jyt_wait_fd_readable(fd, timeout);
    if (ready == 0) {
      free(heap_buf);
      jyt_value_release(connection); jyt_value_release(byte_count); jyt_value_release(timeout_ms);
      return jyt_result_error_cstr("net_timeout", "read exact timed out");
    }
    if (ready < 0) {
      free(heap_buf);
      jyt_value_release(connection); jyt_value_release(byte_count); jyt_value_release(timeout_ms);
      return jyt_net_result_error_errno("net_read_failed", "poll failed");
    }
    if (heap_buf && total == cap) {
      size_t next_cap = cap <= req_size / 4 ? cap * 4 : req_size;
      heap_buf = (char *)jyt_xrealloc(heap_buf, next_cap);
      buf = heap_buf;
      cap = next_cap;
    }
    size_t want = req_size - total;
    if (want > cap - total) want = cap - total;
    ssize_t n = read(fd, buf + total, want);
    if (n < 0 && errno == EINTR) continue;
    if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) continue;
    if (n < 0) {
      free(heap_buf);
      jyt_value_release(connection); jyt_value_release(byte_count); jyt_value_release(timeout_ms);
      return jyt_net_result_error_errno("net_read_failed", "read failed");
    }
    if (n == 0) {
      free(heap_buf);
      jyt_value_release(connection); jyt_value_release(byte_count); jyt_value_release(timeout_ms);
      return jyt_result_error_cstr("net_eof", "read exact reached eof before requested bytes");
    }
    total += (size_t)n;
  }
  JytJsonObject *out = jyt_json_object_new();
  jyt_json_object_set_take(out, "kind", jyt_string("net_read_exact"));
  jyt_json_object_set_take(out, "bytes", jyt_int((long)total));
  jyt_json_object_set_take(out, "data", jyt_string_from_range(buf, total));
  free(heap_buf);
  jyt_value_release(connection); jyt_value_release(byte_count); jyt_value_release(timeout_ms);
  return jyt_result_ok_take(jyt_json_value_take(out));
}

JytValue jyt_net_close_fd_builtin(JytValue connection) {
  int fd = jyt_net_fd_from_value(connection);
  if (fd >= 0 && jyt_rt_actor_ops && jyt_rt_actor_ops->netpoller_cancel_fd) {
    jyt_rt_actor_ops->netpoller_cancel_fd(fd);
  }
  int ok = fd >= 0 && close(fd) == 0;
  jyt_value_release(connection);
  if (!ok) return jyt_net_result_error_errno("net_close_failed", "close failed");
  return jyt_result_ok_take(jyt_bool(1));
}

JytValue jyt_path_is_dir_builtin(JytValue path_value) {
  /* Owned C entry arguments stay visible to ordinary recovery until moved or retired. */
  void *owned_slots[] = {&path_value};
  JytFrameCleanup owned_frame;
  jyt_frame_cleanup_push(&owned_frame, owned_slots, "V", 1);
  if (!jyt_cstr_value_require(path_value, "path_is_dir path_value")) {
    jyt_value_release(path_value); path_value = jyt_nil();
    { JytValue returned = jyt_nil(); jyt_frame_cleanup_pop(&owned_frame); return returned; }
  }

  jyt_browser_capability_require("filesystem access");
  int is_dir = 0;
  if (path_value.kind == JYT_STRING) {
    JytCstrLease lease;
    const char *path = jyt_cstr_lease_take(&lease, &path_value, "jyt_path_is_dir_builtin");
    struct stat st;
    is_dir = path && stat(path, &st) == 0 && S_ISDIR(st.st_mode);
    if (path) jyt_cstr_lease_close(&lease);
  } else {
    jyt_runtime_error("is_dir expects a path string");
  }
  jyt_value_release(path_value); path_value = jyt_nil();
  { JytValue returned = jyt_bool(is_dir); jyt_frame_cleanup_pop(&owned_frame); return returned; }
}

JytValue jyt_path_is_file_builtin(JytValue path_value) {
  /* Owned C entry arguments stay visible to ordinary recovery until moved or retired. */
  void *owned_slots[] = {&path_value};
  JytFrameCleanup owned_frame;
  jyt_frame_cleanup_push(&owned_frame, owned_slots, "V", 1);
  if (!jyt_cstr_value_require(path_value, "path_is_file path_value")) {
    jyt_value_release(path_value); path_value = jyt_nil();
    { JytValue returned = jyt_nil(); jyt_frame_cleanup_pop(&owned_frame); return returned; }
  }

  jyt_browser_capability_require("filesystem access");
  int is_file = 0;
  if (path_value.kind == JYT_STRING) {
    JytCstrLease lease;
    const char *path = jyt_cstr_lease_take(&lease, &path_value, "jyt_path_is_file_builtin");
    struct stat st;
    is_file = path && stat(path, &st) == 0 && S_ISREG(st.st_mode);
    if (path) jyt_cstr_lease_close(&lease);
  } else {
    jyt_runtime_error("is_file expects a path string");
  }
  jyt_value_release(path_value); path_value = jyt_nil();
  { JytValue returned = jyt_bool(is_file); jyt_frame_cleanup_pop(&owned_frame); return returned; }
}

JytValue jyt_path_metadata_builtin(JytValue path_value) {
  /* Owned C entry arguments stay visible to ordinary recovery until moved or retired. */
  JytValue out_owner = jyt_nil();
  void *owned_slots[] = {&path_value, &out_owner};
  JytFrameCleanup owned_frame;
  jyt_frame_cleanup_push(&owned_frame, owned_slots, "VV", 2);
  if (!jyt_cstr_value_require(path_value, "path_metadata path_value")) {
    jyt_value_release(path_value); path_value = jyt_nil();
    { JytValue returned = jyt_nil(); jyt_owned_values_close(&owned_frame); return returned; }
  }

  jyt_browser_capability_require("filesystem access");
  JytJsonObject *out = jyt_json_object_new();
  out_owner = jyt_json_value_take(out);
  jyt_json_object_set_take(out, "kind", jyt_string("path_metadata"));
  if (path_value.kind != JYT_STRING) {
    jyt_runtime_error("path_metadata expects a path string");
    jyt_json_object_set_take(out, "path", jyt_string(""));
    jyt_json_object_set_take(out, "exists", jyt_bool(0));
    jyt_json_object_set_take(out, "type", jyt_string("missing"));
    jyt_json_object_set_take(out, "device", jyt_int(0));
    jyt_json_object_set_take(out, "inode", jyt_int(0));
    jyt_json_object_set_take(out, "uid", jyt_int(-1));
    jyt_json_object_set_take(out, "effective_uid", jyt_int(0));
    jyt_json_object_set_take(out, "size", jyt_int(0));
    jyt_json_object_set_take(out, "mode", jyt_int(0));
    jyt_json_object_set_take(out, "modified_ns", jyt_int(0));
    jyt_json_object_set_take(out, "modified_sec", jyt_int(0));
    jyt_json_object_set_take(out, "modified_sub_ns", jyt_int(0));
    jyt_json_object_set_take(out, "changed_sec", jyt_int(0));
    jyt_json_object_set_take(out, "changed_sub_ns", jyt_int(0));
    jyt_json_object_set_take(out, "executable", jyt_bool(0));
    jyt_json_object_set_take(out, "symlink", jyt_bool(0));
    jyt_json_object_set_take(out, "link_target", jyt_string(""));
    jyt_json_object_set_take(out, "real_path", jyt_string(""));
    jyt_value_release(path_value); path_value = jyt_nil();
    { JytValue returned = out_owner; out_owner = jyt_nil(); jyt_owned_values_close(&owned_frame); return returned; }
  }
  JytCstrLease path_lease;
  const char *path = jyt_cstr_lease_take(&path_lease, &path_value, "jyt_path_metadata_builtin");
  if (!path) { jyt_value_release(path_value); path_value = jyt_nil(); { JytValue returned = jyt_nil(); jyt_owned_values_close(&owned_frame); return returned; } }
  struct stat st;
  int exists = lstat(path, &st) == 0;
  const char *type = "missing";
  if (exists) {
    if (S_ISREG(st.st_mode)) type = "file";
    else if (S_ISDIR(st.st_mode)) type = "directory";
    else if (S_ISLNK(st.st_mode)) type = "symlink";
    else type = "other";
  }
  jyt_json_object_set_take(out, "path", jyt_string(path));
  jyt_json_object_set_take(out, "exists", jyt_bool(exists));
  jyt_json_object_set_take(out, "type", jyt_string(type));
  jyt_json_object_set_take(out, "size", jyt_int(exists ? (long)st.st_size : 0));
  long modified_ns = 0;
  long changed_sec = 0;
  long changed_sub_ns = 0;
  if (exists) {
#if defined(__APPLE__)
    modified_ns = (long)(st.st_mtimespec.tv_sec * 1000000000LL + st.st_mtimespec.tv_nsec);
    changed_sec = (long)st.st_ctimespec.tv_sec;
    changed_sub_ns = (long)st.st_ctimespec.tv_nsec;
#elif defined(_WIN32)
    modified_ns = (long)(st.st_mtime * 1000000000LL);
    changed_sec = (long)st.st_ctime;
    changed_sub_ns = 0;
#else
    modified_ns = (long)(st.st_mtim.tv_sec * 1000000000LL + st.st_mtim.tv_nsec);
    changed_sec = (long)st.st_ctim.tv_sec;
    changed_sub_ns = (long)st.st_ctim.tv_nsec;
#endif
  }
#if defined(_WIN32)
  long file_uid = exists ? 0 : -1;
  long eff_uid = 0;
#else
  long file_uid = exists ? (long)st.st_uid : -1;
  long eff_uid = (long)geteuid();
#endif
  jyt_json_object_set_take(out, "device", jyt_int(exists ? (long)st.st_dev : 0));
  jyt_json_object_set_take(out, "inode", jyt_int(exists ? (long)st.st_ino : 0));
  jyt_json_object_set_take(out, "uid", jyt_int(file_uid));
  jyt_json_object_set_take(out, "effective_uid", jyt_int(eff_uid));
  jyt_json_object_set_take(out, "mode", jyt_int(exists ? (long)(st.st_mode & 07777) : 0));
  jyt_json_object_set_take(out, "modified_ns", jyt_int(modified_ns));
  jyt_json_object_set_take(out, "modified_sec", jyt_int(exists ? modified_ns / 1000000000L : 0));
  jyt_json_object_set_take(out, "modified_sub_ns", jyt_int(exists ? modified_ns % 1000000000L : 0));
  jyt_json_object_set_take(out, "changed_sec", jyt_int(changed_sec));
  jyt_json_object_set_take(out, "changed_sub_ns", jyt_int(changed_sub_ns));
  jyt_json_object_set_take(out, "executable", jyt_bool(exists && (st.st_mode & 0111) != 0));
  jyt_json_object_set_take(out, "symlink", jyt_bool(exists && S_ISLNK(st.st_mode)));
#if defined(_WIN32)
  jyt_json_object_set_take(out, "link_target", jyt_string(""));
#else
  if (exists && S_ISLNK(st.st_mode)) {
    size_t lcap = st.st_size > 0 ? (size_t)st.st_size + 1 : (size_t)PATH_MAX + 1;
    char *lbuf = (char *)jyt_xmalloc(lcap + 1);
    ssize_t lcount = readlink(path, lbuf, lcap);
    if (lcount >= 0 && (size_t)lcount < lcap) {
      jyt_json_object_set_take(out, "link_target", jyt_string_from_range(lbuf, (size_t)lcount));
    } else {
      jyt_json_object_set_take(out, "link_target", jyt_nil());
    }
    free(lbuf);
  } else {
    jyt_json_object_set_take(out, "link_target", jyt_string(""));
  }
#endif
  /* Where the path really is, every link resolved ("" when it cannot be resolved): the one real-path fact, for
   * decisions that must not be satisfiable through a link (the toolchain boundary). It is not an identity. */
  char real[PATH_MAX];
  jyt_json_object_set_take(out, "real_path", jyt_string(realpath(path, real) ? real : ""));
  jyt_cstr_lease_close(&path_lease); jyt_value_release(path_value); path_value = jyt_nil();
  { JytValue returned = out_owner; out_owner = jyt_nil(); jyt_owned_values_close(&owned_frame); return returned; }
}

JytValue jyt_path_entries_builtin(JytValue path_value) {
  /* Owned C entry arguments stay visible to ordinary recovery until moved or retired. */
  void *owned_slots[] = {&path_value};
  JytFrameCleanup owned_frame;
  jyt_frame_cleanup_push(&owned_frame, owned_slots, "V", 1);
  if (!jyt_cstr_value_require(path_value, "path_entries path_value")) {
    jyt_value_release(path_value); path_value = jyt_nil();
    { JytValue returned = jyt_nil(); jyt_frame_cleanup_pop(&owned_frame); return returned; }
  }

  jyt_browser_capability_require("filesystem access");
  JytJsonArray *array = jyt_json_array_new();
  if (path_value.kind != JYT_STRING) {
    jyt_runtime_error("path_entries expects a path string");
    jyt_value_release(path_value); path_value = jyt_nil();
    { JytValue returned = jyt_json_array_value_take(array); jyt_frame_cleanup_pop(&owned_frame); return returned; }
  }
  JytCstrLease root_lease;
  const char *root = jyt_cstr_lease_take(&root_lease, &path_value, "jyt_path_entries_builtin");
  if (!root) { jyt_value_release(path_value); path_value = jyt_nil(); { JytValue returned = jyt_nil(); jyt_frame_cleanup_pop(&owned_frame); return returned; } }
  DIR *dir = opendir(root);
  if (!dir) {
    jyt_cstr_lease_close(&root_lease); jyt_value_release(path_value); path_value = jyt_nil();
    { JytValue returned = jyt_json_array_value_take(array); jyt_frame_cleanup_pop(&owned_frame); return returned; }
  }
  struct dirent *entry = NULL;
  while ((entry = readdir(dir)) != NULL) {
    const char *name = entry->d_name;
    if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0) continue;
    size_t rlen = strlen(root);
    size_t nlen = strlen(name);
    int needs_slash = rlen > 0 && root[rlen - 1] != '/';
    char *joined = (char *)jyt_xmalloc(rlen + (needs_slash ? 1 : 0) + nlen + 1);
    memcpy(joined, root, rlen);
    size_t off = rlen;
    if (needs_slash) joined[off++] = '/';
    memcpy(joined + off, name, nlen);
    joined[off + nlen] = '\0';
    jyt_json_array_append_take(array, jyt_string(joined));
    free(joined);
  }
  closedir(dir);
  jyt_cstr_lease_close(&root_lease); jyt_value_release(path_value); path_value = jyt_nil();
  { JytValue returned = jyt_json_array_value_take(array); jyt_frame_cleanup_pop(&owned_frame); return returned; }
}

JYT_RT_INTERNAL long jyt_find_bytes(const unsigned char *haystack, size_t hay_len, const unsigned char *needle, size_t needle_len);

JytValue *jyt_llvm_io_cancel_on_signals_value(JytValue *token, JytValue *signals) {
  return jyt_llvm_box_value(jyt_io_cancel_on_signals_builtin(token ? jyt_value_clone(*token) : jyt_nil(),
                                                             signals ? jyt_value_clone(*signals) : jyt_nil()));
}

enum {
  JYT_HTTP_BATCH_PENDING = 0,
  JYT_HTTP_BATCH_CONNECTING = 1,
  JYT_HTTP_BATCH_TLS_HANDSHAKE = 2,
  JYT_HTTP_BATCH_WRITING = 3,
  JYT_HTTP_BATCH_READING = 4,
  JYT_HTTP_BATCH_DONE = 5
};

static int jyt_http_ascii_strncaseeq(const char *a, const char *b, size_t n) {
  for (size_t i = 0; i < n; i++) {
    unsigned char ca = (unsigned char)a[i];
    unsigned char cb = (unsigned char)b[i];
    if (ca >= 'A' && ca <= 'Z') ca = (unsigned char)(ca + ('a' - 'A'));
    if (cb >= 'A' && cb <= 'Z') cb = (unsigned char)(cb + ('a' - 'A'));
    if (ca != cb) return 0;
  }
  return 1;
}

#if !defined(_WIN32)
typedef struct {
  int state;
  int fd;
  short want_events;
  int secure;
  int head_only;
  int status_code;
  long timeout_ms;
  long max_response_bytes;
  unsigned long long deadline_ns;
  char *host;
  long port;
  char *server_name;
  char *ca_file;
  char *ca_der_file;
  char *tx_buf;
  size_t tx_len;
  size_t tx_sent;
  char *rx_buf;
  size_t rx_len;
  size_t rx_cap;
  int head_parsed;
  size_t body_offset;
  int chunked;
  long content_length;
  size_t chunk_scan_pos;
  int dns_failed;
  struct addrinfo *ai_head;
  struct addrinfo *ai_cur;
#if !defined(JYT_RUNTIME_NO_TLS_CLIENT) && !defined(JYT_RUNTIME_NO_OPENSSL)
  SSL_CTX *ssl_ctx;
  SSL *ssl;
#endif
  JytValue outcome;
} JytHttpBatchSlot;

static void jyt_http_batch_close_transport(JytHttpBatchSlot *slot) {
#if !defined(JYT_RUNTIME_NO_TLS_CLIENT) && !defined(JYT_RUNTIME_NO_OPENSSL)
  if (slot->ssl) { SSL_free(slot->ssl); slot->ssl = NULL; }
  if (slot->ssl_ctx) { SSL_CTX_free(slot->ssl_ctx); slot->ssl_ctx = NULL; }
#endif
  if (slot->fd >= 0) { close(slot->fd); slot->fd = -1; }
  if (slot->ai_head) { freeaddrinfo(slot->ai_head); slot->ai_head = NULL; slot->ai_cur = NULL; }
}

static void jyt_http_batch_fail_slot(JytHttpBatchSlot *slot, const char *code, const char *msg) {
  jyt_http_batch_close_transport(slot);
  free(slot->rx_buf);
  slot->rx_buf = NULL;
  slot->rx_len = 0;
  slot->rx_cap = 0;
  slot->outcome = jyt_result_error_cstr(code ? code : "http_error", msg ? msg : "HTTP request failed");
  slot->state = JYT_HTTP_BATCH_DONE;
}

static void jyt_http_batch_finish_ok(JytHttpBatchSlot *slot) {
  jyt_http_batch_close_transport(slot);
  slot->outcome = jyt_result_ok_take(jyt_string_from_range(slot->rx_buf ? slot->rx_buf : "", slot->rx_len));
  free(slot->rx_buf);
  slot->rx_buf = NULL;
  slot->rx_len = 0;
  slot->rx_cap = 0;
  slot->state = JYT_HTTP_BATCH_DONE;
}

/* Returns 1 when chunked body is complete, 0 when more bytes are needed, -1 when invalid/overflowed (slot already failed). */
static int jyt_http_batch_chunked_complete(JytHttpBatchSlot *slot) {
  size_t pos = slot->chunk_scan_pos;
  while (pos < slot->rx_len) {
    const char *base = slot->rx_buf + pos;
    size_t rem = slot->rx_len - pos;
    const char *eol = NULL;
    for (size_t i = 0; i + 1 < rem; i++) {
      if (base[i] == '\r' && base[i + 1] == '\n') { eol = base + i; break; }
    }
    if (!eol) return 0;
    size_t line_len = (size_t)(eol - base);
    size_t hex_end = line_len;
    for (size_t i = 0; i < line_len; i++) {
      if (base[i] == ';') { hex_end = i; break; }
    }
    while (hex_end > 0 && (base[hex_end - 1] == ' ' || base[hex_end - 1] == '\t')) hex_end--;
    size_t hstart = 0;
    while (hstart < hex_end && (base[hstart] == ' ' || base[hstart] == '\t')) hstart++;
    if (hstart >= hex_end) {
      jyt_http_batch_fail_slot(slot, "http_response_invalid", "invalid empty chunk size");
      return -1;
    }
    size_t chunk_sz = 0;
    for (size_t i = hstart; i < hex_end; i++) {
      char ch = base[i];
      int d = (ch >= '0' && ch <= '9') ? (ch - '0')
            : (ch >= 'a' && ch <= 'f') ? (ch - 'a' + 10)
            : (ch >= 'A' && ch <= 'F') ? (ch - 'A' + 10) : -1;
      if (d < 0) {
        jyt_http_batch_fail_slot(slot, "http_response_invalid", "invalid hex digit in chunk size");
        return -1;
      }
      if (chunk_sz > (SIZE_MAX - 16u) / 16u) {
        jyt_http_batch_fail_slot(slot, "http_response_invalid", "chunk size overflow");
        return -1;
      }
      chunk_sz = chunk_sz * 16u + (size_t)d;
    }
    if (line_len > SIZE_MAX - pos - 2u) return 0;
    size_t after_hdr = pos + line_len + 2u;
    if (after_hdr > slot->rx_len) return 0;
    size_t tail_rem = slot->rx_len - after_hdr;
    if (chunk_sz == 0) {
      if (tail_rem >= 2 && slot->rx_buf[after_hdr] == '\r' && slot->rx_buf[after_hdr + 1] == '\n') return 1;
      for (size_t i = 0; i + 3 < tail_rem; i++) {
        const char *p = slot->rx_buf + after_hdr + i;
        if (p[0] == '\r' && p[1] == '\n' && p[2] == '\r' && p[3] == '\n') return 1;
      }
      return 0;
    }
    if (chunk_sz > SIZE_MAX - 2u || tail_rem < chunk_sz + 2u) {
      slot->chunk_scan_pos = pos;
      return 0;
    }
    pos = after_hdr + chunk_sz + 2u;
    slot->chunk_scan_pos = pos;
  }
  return 0;
}

static int jyt_http_batch_parse_status_code(const char *buf, size_t limit) {
  size_t le = 0;
  while (le < limit && buf[le] != '\n' && buf[le] != '\r') le++;
  size_t sp = 0;
  while (sp < le && buf[sp] != ' ') sp++;
  while (sp < le && buf[sp] == ' ') sp++;
  if (sp + 3 > le) return 0;
  if (buf[sp] < '0' || buf[sp] > '9' || buf[sp + 1] < '0' || buf[sp + 1] > '9' || buf[sp + 2] < '0' || buf[sp + 2] > '9') return 0;
  return (buf[sp] - '0') * 100 + (buf[sp + 1] - '0') * 10 + (buf[sp + 2] - '0');
}

static int jyt_http_batch_inspect_rx(JytHttpBatchSlot *slot) {
  while (!slot->head_parsed) {
    size_t sep_at = SIZE_MAX, sep_len = 0;
    for (size_t i = 0; i + 1 < slot->rx_len; i++) {
      if (i + 3 < slot->rx_len && slot->rx_buf[i] == '\r' && slot->rx_buf[i + 1] == '\n' &&
          slot->rx_buf[i + 2] == '\r' && slot->rx_buf[i + 3] == '\n') {
        sep_at = i; sep_len = 4; break;
      }
      if (slot->rx_buf[i] == '\n' && slot->rx_buf[i + 1] == '\n') {
        sep_at = i; sep_len = 2; break;
      }
    }
    if (sep_at == SIZE_MAX) return 0;
    int sc = jyt_http_batch_parse_status_code(slot->rx_buf, sep_at);
    size_t body_off = sep_at + sep_len;
    if (sc >= 100 && sc < 200 && sc != 101) {
      size_t rem = slot->rx_len - body_off;
      if (rem > 0) memmove(slot->rx_buf, slot->rx_buf + body_off, rem);
      slot->rx_len = rem;
      if (slot->rx_buf) slot->rx_buf[slot->rx_len] = '\0';
      continue;
    }
    slot->status_code = sc;
    slot->head_parsed = 1;
    slot->body_offset = body_off;
    slot->chunk_scan_pos = body_off;
    slot->content_length = -1;
    slot->chunked = 0;
    size_t pos = 0;
    while (pos < sep_at) {
      size_t le = pos;
      while (le < sep_at && slot->rx_buf[le] != '\n') le++;
      size_t llen = le - pos;
      if (llen > 0 && slot->rx_buf[pos + llen - 1] == '\r') llen--;
      const char *line = slot->rx_buf + pos;
      const char *colon = memchr(line, ':', llen);
      if (colon) {
        size_t klen = (size_t)(colon - line);
        const char *vptr = colon + 1;
        size_t vlen = llen - klen - 1;
        while (vlen > 0 && (*vptr == ' ' || *vptr == '\t')) { vptr++; vlen--; }
        while (vlen > 0 && (vptr[vlen - 1] == ' ' || vptr[vlen - 1] == '\t')) vlen--;
        if (klen == 14 && jyt_http_ascii_strncaseeq(line, "content-length", 14) && vlen > 0) {
          long cl = 0; int ok = 1;
          for (size_t k = 0; k < vlen; k++) {
            if (vptr[k] < '0' || vptr[k] > '9') { ok = 0; break; }
            long digit = (long)(vptr[k] - '0');
            if (cl > (LONG_MAX - digit) / 10L) { ok = 0; break; }
            cl = cl * 10L + digit;
          }
          if (ok) slot->content_length = cl;
        } else if (klen == 17 && jyt_http_ascii_strncaseeq(line, "transfer-encoding", 17)) {
          for (size_t k = 0; k + 7 <= vlen; k++) {
            if (jyt_http_ascii_strncaseeq(vptr + k, "chunked", 7)) { slot->chunked = 1; break; }
          }
        }
      }
      pos = le + 1;
    }
  }
  size_t body_bytes = slot->rx_len >= slot->body_offset ? (slot->rx_len - slot->body_offset) : 0;
  if (slot->max_response_bytes > 0 && body_bytes > (size_t)slot->max_response_bytes) {
    jyt_http_batch_fail_slot(slot, "http_response_too_large", "HTTP response exceeded max_response_bytes");
    return 1;
  }
  if (slot->head_only || slot->status_code == 204 || slot->status_code == 304) {
    jyt_http_batch_finish_ok(slot);
    return 1;
  }
  if (slot->chunked) {
    int cr = jyt_http_batch_chunked_complete(slot);
    if (cr < 0) return 1;
    if (cr > 0) {
      jyt_http_batch_finish_ok(slot);
      return 1;
    }
    return 0;
  }
  if (slot->content_length >= 0 && body_bytes >= (size_t)slot->content_length) {
    jyt_http_batch_finish_ok(slot);
    return 1;
  }
  return 0;
}

#if !defined(JYT_RUNTIME_NO_TLS_CLIENT) && !defined(JYT_RUNTIME_NO_OPENSSL)
static int jyt_http_batch_begin_tls(JytHttpBatchSlot *slot) {
  if (!jyt_openssl_available()) {
    jyt_http_batch_fail_slot(slot, "tls_client_unavailable", "OpenSSL is unavailable");
    return 0;
  }
  const char *sname = (slot->server_name && *slot->server_name) ? slot->server_name : slot->host;
  slot->ssl_ctx = SSL_CTX_new(TLS_client_method());
  if (!slot->ssl_ctx) {
    jyt_http_batch_fail_slot(slot, "tls_verification_failed", "SSL_CTX_new failed");
    return 0;
  }
  SSL_CTX_set_min_proto_version(slot->ssl_ctx, TLS1_2_VERSION);
  SSL_CTX_set_verify(slot->ssl_ctx, SSL_VERIFY_PEER, NULL);
  int custom_trust = (slot->ca_file && *slot->ca_file) || (slot->ca_der_file && *slot->ca_der_file);
  int trust_ok = custom_trust ? 1 : SSL_CTX_set_default_verify_paths(slot->ssl_ctx);
  if (trust_ok && slot->ca_file && *slot->ca_file)
    trust_ok = SSL_CTX_load_verify_locations(slot->ssl_ctx, slot->ca_file, NULL);
  if (trust_ok && slot->ca_der_file && *slot->ca_der_file) {
    FILE *af = fopen(slot->ca_der_file, "rb");
    X509 *anchor = af ? d2i_X509_fp(af, NULL) : NULL;
    if (af) fclose(af);
    if (!anchor) trust_ok = 0;
    else {
      X509_STORE *store = SSL_CTX_get_cert_store(slot->ssl_ctx);
      trust_ok = X509_STORE_add_cert(store, anchor) == 1;
      if (!trust_ok && ERR_GET_REASON(ERR_peek_last_error()) == X509_R_CERT_ALREADY_IN_HASH_TABLE) {
        ERR_clear_error();
        trust_ok = 1;
      }
      X509_free(anchor);
    }
  }
  slot->ssl = trust_ok ? SSL_new(slot->ssl_ctx) : NULL;
  if (!slot->ssl) {
    jyt_http_batch_fail_slot(slot, "tls_verification_failed", "TLS certificate trust setup failed");
    return 0;
  }
  SSL_set_fd(slot->ssl, slot->fd);
  unsigned char addr_buf[sizeof(struct in6_addr)];
  int is_ip = inet_pton(AF_INET, sname, addr_buf) == 1 || inet_pton(AF_INET6, sname, addr_buf) == 1;
  if (!is_ip) SSL_set_tlsext_host_name(slot->ssl, sname);
  X509_VERIFY_PARAM *params = SSL_get0_param(slot->ssl);
  X509_VERIFY_PARAM_set_hostflags(params, X509_CHECK_FLAG_NO_PARTIAL_WILDCARDS);
  int name_ok = is_ip ? X509_VERIFY_PARAM_set1_ip_asc(params, sname) : X509_VERIFY_PARAM_set1_host(params, sname, 0);
  if (name_ok != 1) {
    jyt_http_batch_fail_slot(slot, "tls_verification_failed", "TLS hostname parameter setup failed");
    return 0;
  }
  slot->state = JYT_HTTP_BATCH_TLS_HANDSHAKE;
  slot->want_events = POLLOUT;
  return 1;
}
#endif

static void jyt_http_batch_step_slot(JytHttpBatchSlot *slot);

static void jyt_http_batch_try_next_addr(JytHttpBatchSlot *slot, int last_err) {
  if (slot->fd >= 0) { close(slot->fd); slot->fd = -1; }
  while (slot->ai_cur) {
    struct addrinfo *it = slot->ai_cur;
    slot->ai_cur = it->ai_next;
    int fd = jyt_socket_cloexec(it->ai_family, it->ai_socktype, it->ai_protocol);
    if (fd < 0) { last_err = errno; continue; }
    int fl = fcntl(fd, F_GETFL, 0);
    if (fl >= 0) (void)fcntl(fd, F_SETFL, fl | O_NONBLOCK);
    int yes = 1;
    (void)setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &yes, sizeof(yes));
    int rc = connect(fd, it->ai_addr, it->ai_addrlen);
    if (rc == 0) {
      slot->fd = fd;
      freeaddrinfo(slot->ai_head);
      slot->ai_head = NULL;
      slot->ai_cur = NULL;
      if (slot->secure) {
#if !defined(JYT_RUNTIME_NO_TLS_CLIENT) && !defined(JYT_RUNTIME_NO_OPENSSL)
        if (jyt_http_batch_begin_tls(slot)) jyt_http_batch_step_slot(slot);
#else
        jyt_http_batch_fail_slot(slot, "tls_client_unavailable", "TLS client is unavailable on this platform");
#endif
      } else {
        slot->state = JYT_HTTP_BATCH_WRITING;
        slot->want_events = POLLOUT;
        jyt_http_batch_step_slot(slot);
      }
      return;
    }
    if (errno == EINPROGRESS || errno == EWOULDBLOCK || errno == EINTR) {
      slot->fd = fd;
      slot->state = JYT_HTTP_BATCH_CONNECTING;
      slot->want_events = POLLOUT;
      return;
    }
    last_err = errno;
    close(fd);
  }
  char msg[256];
  snprintf(msg, sizeof(msg), "http connect: %s", strerror(last_err ? last_err : ECONNREFUSED));
  jyt_http_batch_fail_slot(slot, "connect_failed", msg);
}

static struct addrinfo *jyt_http_batch_resolve_addrinfo(const char *host, long port) {
  char port_text[32];
  snprintf(port_text, sizeof(port_text), "%ld", port);
  struct addrinfo hints;
  memset(&hints, 0, sizeof(hints));
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;
#if defined(AI_NUMERICHOST)
  hints.ai_flags = AI_NUMERICHOST;
  struct addrinfo *num_res = NULL;
  if (getaddrinfo(host, port_text, &hints, &num_res) == 0 && num_res) return num_res;
  hints.ai_flags = 0;
#endif
  struct addrinfo *res = NULL;
  if (getaddrinfo(host, port_text, &hints, &res) == 0 && res) return res;
  return NULL;
}

static void jyt_http_batch_preresolve_slots(JytHttpBatchSlot *slots, size_t count) {
  for (size_t i = 0; i < count; i++) {
    if (!slots[i].host || !*slots[i].host || slots[i].port <= 0 || slots[i].port > 65535) continue;
    slots[i].ai_head = jyt_http_batch_resolve_addrinfo(slots[i].host, slots[i].port);
    if (!slots[i].ai_head) slots[i].dns_failed = 1;
    else slots[i].ai_cur = slots[i].ai_head;
  }
}

static void jyt_http_batch_start_slot(JytHttpBatchSlot *slot, unsigned long long now_ns) {
  long tms = slot->timeout_ms > 0 ? slot->timeout_ms : 5000;
  slot->deadline_ns = now_ns + (unsigned long long)tms * 1000000ULL;
  if (!slot->host || !*slot->host || slot->port <= 0 || slot->port > 65535) {
    jyt_http_batch_fail_slot(slot, "connect_invalid", "invalid HTTP host or port");
    return;
  }
  if (slot->dns_failed || !slot->ai_cur) {
    jyt_http_batch_fail_slot(slot, "connect_failed", "DNS resolution failed");
    return;
  }
  jyt_http_batch_try_next_addr(slot, ECONNREFUSED);
}

static int jyt_http_batch_append_rx(JytHttpBatchSlot *slot, const char *chunk, size_t n) {
  if (slot->rx_len + n + 1 > slot->rx_cap) {
    size_t next_cap = slot->rx_cap ? slot->rx_cap * 2u : 8192u;
    while (next_cap < slot->rx_len + n + 1) next_cap *= 2u;
    char *grown = (char *)realloc(slot->rx_buf, next_cap);
    if (!grown) {
      jyt_http_batch_fail_slot(slot, "http_oom", "out of memory reading HTTP response");
      return 0;
    }
    slot->rx_buf = grown;
    slot->rx_cap = next_cap;
  }
  memcpy(slot->rx_buf + slot->rx_len, chunk, n);
  slot->rx_len += n;
  slot->rx_buf[slot->rx_len] = '\0';
  return 1;
}

static void jyt_http_batch_step_slot(JytHttpBatchSlot *slot) {
  if (slot->state == JYT_HTTP_BATCH_CONNECTING) {
    int so_err = 0;
    socklen_t slen = sizeof(so_err);
    if (getsockopt(slot->fd, SOL_SOCKET, SO_ERROR, &so_err, &slen) != 0) so_err = errno;
    if (so_err != 0) {
      jyt_http_batch_try_next_addr(slot, so_err);
      return;
    }
    if (slot->ai_head) { freeaddrinfo(slot->ai_head); slot->ai_head = NULL; slot->ai_cur = NULL; }
    if (slot->secure) {
#if !defined(JYT_RUNTIME_NO_TLS_CLIENT) && !defined(JYT_RUNTIME_NO_OPENSSL)
      if (!jyt_http_batch_begin_tls(slot)) return;
#else
      jyt_http_batch_fail_slot(slot, "tls_client_unavailable", "TLS client is unavailable");
      return;
#endif
    } else {
      slot->state = JYT_HTTP_BATCH_WRITING;
      slot->want_events = POLLOUT;
    }
  }
#if !defined(JYT_RUNTIME_NO_TLS_CLIENT) && !defined(JYT_RUNTIME_NO_OPENSSL)
  if (slot->state == JYT_HTTP_BATCH_TLS_HANDSHAKE) {
    ERR_clear_error();
    int rc = SSL_connect(slot->ssl);
    if (rc == 1) {
      if (SSL_get_verify_result(slot->ssl) != X509_V_OK) {
        jyt_http_batch_fail_slot(slot, "tls_verification_failed", "TLS certificate verification failed");
        return;
      }
      slot->state = JYT_HTTP_BATCH_WRITING;
      slot->want_events = POLLOUT;
    } else {
      int serr = SSL_get_error(slot->ssl, rc);
      if (serr == SSL_ERROR_WANT_READ) { slot->want_events = POLLIN; return; }
      if (serr == SSL_ERROR_WANT_WRITE) { slot->want_events = POLLOUT; return; }
      char err_buf[256] = {0};
      unsigned long ecode = ERR_peek_last_error();
      if (ecode) ERR_error_string_n(ecode, err_buf, sizeof(err_buf));
      jyt_http_batch_fail_slot(slot, "tls_verification_failed", err_buf[0] ? err_buf : "TLS handshake failed");
      return;
    }
  }
#endif
  if (slot->state == JYT_HTTP_BATCH_WRITING) {
    while (slot->tx_sent < slot->tx_len) {
#if !defined(JYT_RUNTIME_NO_TLS_CLIENT) && !defined(JYT_RUNTIME_NO_OPENSSL)
      if (slot->secure) {
        ERR_clear_error();
        int n = SSL_write(slot->ssl, slot->tx_buf + slot->tx_sent, (int)(slot->tx_len - slot->tx_sent));
        if (n > 0) { slot->tx_sent += (size_t)n; continue; }
        int serr = SSL_get_error(slot->ssl, n);
        if (serr == SSL_ERROR_WANT_READ) { slot->want_events = POLLIN; return; }
        if (serr == SSL_ERROR_WANT_WRITE) { slot->want_events = POLLOUT; return; }
        jyt_http_batch_fail_slot(slot, "write_failed", "TLS write failed");
        return;
      }
#endif
      ssize_t n = write(slot->fd, slot->tx_buf + slot->tx_sent, slot->tx_len - slot->tx_sent);
      if (n > 0) { slot->tx_sent += (size_t)n; continue; }
      if (n < 0 && errno == EINTR) continue;
      if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) { slot->want_events = POLLOUT; return; }
      jyt_http_batch_fail_slot(slot, "write_failed", "HTTP socket write failed");
      return;
    }
    slot->state = JYT_HTTP_BATCH_READING;
    slot->want_events = POLLIN;
  }
  if (slot->state == JYT_HTTP_BATCH_READING) {
    char buf[32768];
    for (;;) {
#if !defined(JYT_RUNTIME_NO_TLS_CLIENT) && !defined(JYT_RUNTIME_NO_OPENSSL)
      if (slot->secure) {
        ERR_clear_error();
        int n = SSL_read(slot->ssl, buf, sizeof(buf));
        if (n > 0) {
          if (!jyt_http_batch_append_rx(slot, buf, (size_t)n)) return;
          if (jyt_http_batch_inspect_rx(slot)) return;
          continue;
        }
        int serr = SSL_get_error(slot->ssl, n);
        if (serr == SSL_ERROR_WANT_READ) { slot->want_events = POLLIN; return; }
        if (serr == SSL_ERROR_WANT_WRITE) { slot->want_events = POLLOUT; return; }
        if (serr == SSL_ERROR_ZERO_RETURN || (serr == SSL_ERROR_SYSCALL && errno == 0)) {
          jyt_http_batch_finish_ok(slot);
          return;
        }
        jyt_http_batch_fail_slot(slot, "read_failed", "TLS read failed");
        return;
      }
#endif
      ssize_t n = read(slot->fd, buf, sizeof(buf));
      if (n > 0) {
        if (!jyt_http_batch_append_rx(slot, buf, (size_t)n)) return;
        if (jyt_http_batch_inspect_rx(slot)) return;
        continue;
      }
      if (n == 0) {
        jyt_http_batch_finish_ok(slot);
        return;
      }
      if (errno == EINTR) continue;
      if (errno == EAGAIN || errno == EWOULDBLOCK) { slot->want_events = POLLIN; return; }
      jyt_http_batch_fail_slot(slot, "read_failed", strerror(errno));
      return;
    }
  }
}
#endif /* !_WIN32 */

JytValue *jyt_llvm_http_batch_raw_value(JytValue *specs_box, long concurrency) {
  jyt_turn_flush_sends();
  jyt_browser_capability_require("network access");
  JytValue specs_val = specs_box ? *specs_box : jyt_nil();
  if (specs_val.kind != JYT_ARRAY || !specs_val.as.array_value) {
    jyt_runtime_error("Http.batch internal specs must be an Array");
    return jyt_llvm_nil_value();
  }
  JytJsonArray *arr = specs_val.as.array_value;
  size_t count = arr->count;
  if (count == 0) return jyt_llvm_box_value(jyt_json_empty_array());
#if defined(_WIN32)
  (void)concurrency;
  JytJsonArray *win_out = jyt_json_array_new();
  for (size_t i = 0; i < count; i++) {
    jyt_json_array_append_take(win_out, jyt_result_error_cstr("http_batch_unavailable", "Http.batch requires POSIX poll"));
  }
  return jyt_llvm_box_value(jyt_json_array_value_take(win_out));
#else
  size_t cap = concurrency > 0 ? (size_t)concurrency : 16u;
  if (cap > count) cap = count;
  if (cap > 256u) cap = 256u;

  JytHttpBatchSlot *slots = (JytHttpBatchSlot *)calloc(count, sizeof(JytHttpBatchSlot));
  struct pollfd *pfds = (struct pollfd *)calloc(cap, sizeof(struct pollfd));
  size_t *pfd_slot = (size_t *)calloc(cap, sizeof(size_t));
  if (!slots || !pfds || !pfd_slot) {
    free(slots); free(pfds); free(pfd_slot);
    jyt_runtime_error("Http.batch out of memory");
    return jyt_llvm_nil_value();
  }
  for (size_t i = 0; i < count; i++) {
    slots[i].fd = -1;
    slots[i].state = JYT_HTTP_BATCH_PENDING;
    JytValue spec = jyt_json_array_get_elem(arr, i);
    slots[i].host = jyt_object_field_cstr_dup(spec, "host");
    slots[i].port = jyt_object_field_int(spec, "port", -1);
    slots[i].secure = (int)jyt_object_field_int(spec, "secure", 0);
    slots[i].head_only = (int)jyt_object_field_int(spec, "head_only", 0);
    slots[i].timeout_ms = jyt_object_field_int(spec, "timeout_ms", 5000);
    slots[i].max_response_bytes = jyt_object_field_int(spec, "max_response_bytes", 1048576);
    slots[i].server_name = jyt_object_field_cstr_dup(spec, "server_name");
    slots[i].ca_file = jyt_object_field_cstr_dup(spec, "ca_file");
    slots[i].ca_der_file = jyt_object_field_cstr_dup(spec, "ca_der_file");
    JytValue req_v = jyt_json_get_key_borrowed(&spec, "request_text");
    if (req_v.kind == JYT_STRING) {
      slots[i].tx_len = jyt_string_value_length(&req_v);
      slots[i].tx_buf = (char *)jyt_xmalloc(slots[i].tx_len + 1);
      memcpy(slots[i].tx_buf, jyt_string_value_data(&req_v), slots[i].tx_len);
      slots[i].tx_buf[slots[i].tx_len] = '\0';
    }
    jyt_value_release(req_v);
  }

  jyt_worker_before_blocking();
  jyt_http_batch_preresolve_slots(slots, count);
  size_t next_to_start = 0;
  for (;;) {
    unsigned long long now_ns = jyt_now_ns();
    size_t active = 0;
    for (size_t i = 0; i < next_to_start; i++) {
      if (slots[i].state != JYT_HTTP_BATCH_DONE) {
        if (now_ns >= slots[i].deadline_ns) {
          jyt_http_batch_fail_slot(&slots[i], "timeout", "HTTP request timed out");
        } else {
          active++;
        }
      }
    }
    while (active < cap && next_to_start < count) {
      size_t idx = next_to_start++;
      jyt_http_batch_start_slot(&slots[idx], now_ns);
      if (slots[idx].state != JYT_HTTP_BATCH_DONE) active++;
    }
    if (active == 0 && next_to_start >= count) break;

    nfds_t nfds = 0;
    unsigned long long nearest_ns = UINT64_MAX;
    for (size_t i = 0; i < next_to_start; i++) {
      if (slots[i].state != JYT_HTTP_BATCH_DONE && slots[i].fd >= 0 && nfds < (nfds_t)cap) {
        pfds[nfds].fd = slots[i].fd;
        pfds[nfds].events = slots[i].want_events;
        pfds[nfds].revents = 0;
        pfd_slot[nfds] = i;
        nfds++;
        if (slots[i].deadline_ns < nearest_ns) nearest_ns = slots[i].deadline_ns;
      }
    }
    if (nfds == 0) continue;
    now_ns = jyt_now_ns();
    int wait_ms = 0;
    if (nearest_ns > now_ns) {
      unsigned long long diff_ms = (nearest_ns - now_ns + 999999ULL) / 1000000ULL;
      wait_ms = diff_ms > 1000ULL ? 1000 : (int)diff_ms;
    }
    int ready;
    do { ready = poll(pfds, nfds, wait_ms); } while (ready < 0 && errno == EINTR);
    if (ready > 0) {
      for (nfds_t k = 0; k < nfds; k++) {
        if (pfds[k].revents != 0) {
          size_t idx = pfd_slot[k];
          if (slots[idx].state != JYT_HTTP_BATCH_DONE) jyt_http_batch_step_slot(&slots[idx]);
        }
      }
    }
  }

  JytJsonArray *out = jyt_json_array_new();
  jyt_json_array_resize_storage(out, count, JYT_ARRAY_REPR_BOXED);
  for (size_t i = 0; i < count; i++) {
    jyt_http_batch_close_transport(&slots[i]);
    free(slots[i].host);
    free(slots[i].server_name);
    free(slots[i].ca_file);
    free(slots[i].ca_der_file);
    free(slots[i].tx_buf);
    free(slots[i].rx_buf);
    jyt_json_array_append_take(out, slots[i].outcome);
  }
  free(slots);
  free(pfds);
  free(pfd_slot);
  return jyt_llvm_box_value(jyt_json_array_value_take(out));
#endif
}

/* ---- v614a D1/D2/D3: Multiplexed Wire v2 Peer Links, Stream Chunking, Heartbeats & Listener ---- */

#define JYT_WIRE_V2_MAGIC_0 0x48u
#define JYT_WIRE_V2_MAGIC_1 0x59u
#define JYT_WIRE_V2_VER     2u
#define JYT_WIRE_FLAG_CRC   1u
#define JYT_WIRE_FLAG_STRM  2u
#define JYT_WIRE_CHUNK_SIZE 65536u
#define JYT_WIRE_INIT_CRED  4

#define JYT_FT_HANDSHAKE     1u
#define JYT_FT_HANDSHAKE_ACK 2u
#define JYT_FT_REJECT        3u
#define JYT_FT_DATA          4u
#define JYT_FT_PING          5u
#define JYT_FT_BYE           6u
#define JYT_FT_PONG          7u
#define JYT_FT_STREAM_OPEN   8u
#define JYT_FT_STREAM_CHUNK  9u
#define JYT_FT_STREAM_END    10u
#define JYT_FT_STREAM_CREDIT 11u
#define JYT_FT_RPC_REQ       16u
#define JYT_FT_RPC_REP       17u
#define JYT_FT_RPC_ERR       18u

typedef struct JytDistStreamRx {
  int active;
  uint16_t stream_id;
  unsigned char orig_ftype;
  unsigned char orig_chan;
  uint64_t orig_corr_id;
  unsigned char *buf;
  size_t total_len;
  size_t recv_len;
  int chunks_since_credit;
} JytDistStreamRx;

typedef struct JytDistStreamTx {
  int active;
  uint16_t stream_id;
  int credits;
} JytDistStreamTx;

typedef struct JytDistLink {
  long id;
  int is_tls;
  int is_outbound;
  int auto_reconnect;
  int closed_by_user;
  int stopping;
  int state; /* 0 = connecting, 1 = alive, 2 = suspect, 3 = dead */
  char *host;
  long port;
  JytValue tls_opts;
  unsigned char *local_hello;
  size_t local_hello_len;
  char *local_app;
  long local_min_schema;
  long local_schema;
  char *local_cookie;

  char *peer_name;
  char *peer_host;
  long peer_port;
  char *peer_incarnation;
  JytValue peer_hello_bytes;

  long heartbeat_ms;
  long suspect_ticks;
  long dead_ticks;
  long max_reconnects;
  long base_backoff_ms;
  long max_backoff_ms;

  pthread_mutex_t io_mutex;
  pthread_mutex_t tx_mutex;
  pthread_mutex_t state_mutex;
  pthread_cond_t credit_cond;
  int fd;
  JytTlsState *tls;
  pthread_t reader_tid;
  int reader_started;

  unsigned long long last_recv_ns;
  unsigned long long rtt_ns;
  unsigned long long frames_sent;
  unsigned long long frames_recv;
  unsigned long long bytes_sent;
  unsigned long long bytes_recv;
  unsigned long long heartbeats_sent;
  unsigned long long heartbeats_recv;
  unsigned long long crc_failures;
  unsigned long long reconnects;

  JytDistStreamRx rx_streams[16];
  JytDistStreamTx tx_streams[16];
  struct JytDistLink *next;
} JytDistLink;

typedef struct JytDistRpcWaiter {
  uint64_t corr_id;
  long link_id;
  pthread_cond_t cond;
  int done;
  int ok;
  char code[64];
  char message[256];
  JytValue payload;
  struct JytDistRpcWaiter *next;
} JytDistRpcWaiter;

typedef struct JytDistInboundTask {
  JytValue event;
  long reply_link_id;
  uint64_t reply_corr_id;
  int is_rpc_req;
  struct JytDistInboundTask *next;
} JytDistInboundTask;

typedef struct JytDistListener {
  long id;
  int is_tls;
  int stopping;
  char *host;
  long bound_port;
  JytIoHandle *listener_handle;
  JytValue tls_opts;
  unsigned char *local_hello;
  size_t local_hello_len;
  char *local_app;
  long local_min_schema;
  long local_schema;
  char *local_cookie;
  long heartbeat_ms;
  long suspect_ticks;
  long dead_ticks;
  pthread_t tid;
  struct JytDistListener *next;
} JytDistListener;

static pthread_mutex_t jyt_dist_links_mutex = PTHREAD_MUTEX_INITIALIZER;
static JytDistLink *jyt_dist_links = NULL;
static long jyt_dist_next_link_id = 1;
static JytDistListener *jyt_dist_listeners = NULL;
static long jyt_dist_next_listener_id = 1;
static _Atomic uint64_t jyt_dist_next_corr_id = 1;
static _Atomic uint32_t jyt_dist_next_stream_id = 1;

static pthread_mutex_t jyt_dist_rpc_mutex = PTHREAD_MUTEX_INITIALIZER;
static JytDistRpcWaiter *jyt_dist_rpc_waiters = NULL;

static pthread_mutex_t jyt_dist_gossip_mutex = PTHREAD_MUTEX_INITIALIZER;
static unsigned char *jyt_dist_gossip_buf = NULL;
static size_t jyt_dist_gossip_len = 0;

static pthread_mutex_t jyt_dist_in_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t jyt_dist_in_cond = PTHREAD_COND_INITIALIZER;
static JytDistInboundTask *jyt_dist_in_head = NULL;
static JytDistInboundTask *jyt_dist_in_tail = NULL;
static JytValue jyt_dist_in_handler = {.kind = JYT_NIL};
static int jyt_dist_in_threads_started = 0;
static pthread_t jyt_dist_in_threads[4];

static int jyt_dist_link_send_raw(JytDistLink *link, unsigned char flags, unsigned char ftype,
                                  unsigned char chan, uint16_t res16, uint64_t corr_id,
                                  const unsigned char *pdata, size_t plen);

static void jyt_dist_set_nonblock(int fd) {
  if (fd < 0) return;
#if defined(SIGPIPE)
  static _Atomic int sigpipe_ignored = 0;
  if (!atomic_exchange_explicit(&sigpipe_ignored, 1, memory_order_relaxed)) {
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = SIG_IGN;
    sigemptyset(&sa.sa_mask);
    (void)sigaction(SIGPIPE, &sa, NULL);
  }
#endif
#if defined(SO_NOSIGPIPE)
  int one = 1;
  (void)setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#endif
#if defined(F_SETNOSIGPIPE)
  (void)fcntl(fd, F_SETNOSIGPIPE, 1);
#endif
  int fl = fcntl(fd, F_GETFL, 0);
  if (fl >= 0) fcntl(fd, F_SETFL, fl | O_NONBLOCK);
}

static JytDistLink *jyt_dist_find_link(long id) {
  pthread_mutex_lock(&jyt_dist_links_mutex);
  JytDistLink *found = NULL;
  for (JytDistLink *l = jyt_dist_links; l; l = l->next) {
    if (l->id == id) { found = l; break; }
  }
  pthread_mutex_unlock(&jyt_dist_links_mutex);
  return found;
}

static _Atomic long jyt_dist_in_queued = 0;
static _Atomic long jyt_dist_in_active = 0;
static _Atomic long jyt_dist_in_processed = 0;

static void *jyt_dist_inbound_worker_main(void *unused) {
  (void)unused;
  jyt_safepoint_thread_start();
  jyt_alloc_shard_bind_thread();
  for (;;) {
    pthread_mutex_lock(&jyt_dist_in_mutex);
    while (!jyt_dist_in_head) {
      pthread_cond_wait(&jyt_dist_in_cond, &jyt_dist_in_mutex);
    }
    JytDistInboundTask *task = jyt_dist_in_head;
    jyt_dist_in_head = task->next;
    if (!jyt_dist_in_head) jyt_dist_in_tail = NULL;
    atomic_fetch_sub_explicit(&jyt_dist_in_queued, 1, memory_order_relaxed);
    atomic_fetch_add_explicit(&jyt_dist_in_active, 1, memory_order_relaxed);
    JytValue fn_copy = jyt_dist_in_handler.kind == JYT_CALLABLE ? jyt_value_clone(jyt_dist_in_handler) : jyt_nil();
    pthread_mutex_unlock(&jyt_dist_in_mutex);

    if (fn_copy.kind == JYT_CALLABLE) {
      JytRegionSuspend saved = jyt_region_suspend_begin();
      JytValue *argv[1] = { jyt_llvm_box_value(task->event) };
      task->event = jyt_nil();
      JytValue *ret_box = jyt_rt_callable_invoke_owned_argv(&fn_copy, argv, 1);
      jyt_region_suspend_end(saved);
      JytValue out = jyt_runtime_take_boxed_value(ret_box, jyt_nil());
      jyt_value_release(fn_copy);

      if (task->is_rpc_req && task->reply_link_id > 0) {
        JytDistLink *link = jyt_dist_find_link(task->reply_link_id);
        if (link) {
          JytValue ok_v = out.kind == JYT_JSON ? jyt_json_get_key_borrowed(&out, "ok") : jyt_bool(0);
          int is_ok = ok_v.kind == JYT_BOOL && ok_v.as.bool_value;
          jyt_value_release(ok_v);
          JytValue pay_v = out.kind == JYT_JSON ? jyt_json_get_key_borrowed(&out, "payload") : jyt_nil();
          if (pay_v.kind == JYT_BYTES) {
            jyt_dist_link_send_raw(link, JYT_WIRE_FLAG_CRC,
                                   is_ok ? JYT_FT_RPC_REP : JYT_FT_RPC_ERR,
                                   2u, 0u, task->reply_corr_id,
                                   jyt_bytes_value_data(&pay_v), jyt_bytes_value_length(&pay_v));
          }
          jyt_value_release(pay_v);
        }
      }
      jyt_value_release(out);
    } else {
      jyt_value_release(task->event);
    }
    atomic_fetch_sub_explicit(&jyt_dist_in_active, 1, memory_order_relaxed);
    atomic_fetch_add_explicit(&jyt_dist_in_processed, 1, memory_order_relaxed);
    free(task);
  }
  return NULL;
}

static void jyt_dist_enqueue_inbound(JytValue event, long reply_link_id, uint64_t corr_id, int is_rpc_req) {
  pthread_mutex_lock(&jyt_dist_in_mutex);
  if (!jyt_dist_in_threads_started) {
    jyt_dist_in_threads_started = 1;
    atomic_store_explicit(&jyt_concurrent_user_threads, 1, memory_order_release);
    const pthread_attr_t *attr = jyt_default_worker_thread_attr(0);
    for (int i = 0; i < 4; i++) {
      pthread_create(&jyt_dist_in_threads[i], attr, jyt_dist_inbound_worker_main, NULL);
    }
  }
  JytDistInboundTask *task = (JytDistInboundTask *)jyt_xmalloc(sizeof(JytDistInboundTask));
  task->event = jyt_value_copy_isolated(event);
  jyt_value_release(event);
  task->reply_link_id = reply_link_id;
  task->reply_corr_id = corr_id;
  task->is_rpc_req = is_rpc_req;
  task->next = NULL;
  if (jyt_dist_in_tail) jyt_dist_in_tail->next = task;
  else jyt_dist_in_head = task;
  jyt_dist_in_tail = task;
  atomic_fetch_add_explicit(&jyt_dist_in_queued, 1, memory_order_relaxed);
  pthread_cond_signal(&jyt_dist_in_cond);
  pthread_mutex_unlock(&jyt_dist_in_mutex);
}

long jyt_llvm_dist_register_inbound_i64(JytValue *handler_fn) {
  pthread_mutex_lock(&jyt_dist_in_mutex);
  jyt_value_release(jyt_dist_in_handler);
  jyt_dist_in_handler = jyt_nil();
  if (handler_fn && handler_fn->kind == JYT_CALLABLE) {
    JytValue c = jyt_value_copy_isolated(*handler_fn);
    jyt_value_prepare_global_share(&c);
    jyt_dist_in_handler = c;
  }
  pthread_mutex_unlock(&jyt_dist_in_mutex);
  return 1;
}

long jyt_llvm_dist_link_set_gossip_i64(JytValue *gossip_bytes) {
  pthread_mutex_lock(&jyt_dist_gossip_mutex);
  free(jyt_dist_gossip_buf);
  jyt_dist_gossip_buf = NULL;
  jyt_dist_gossip_len = 0;
  if (gossip_bytes && gossip_bytes->kind == JYT_BYTES && jyt_bytes_value_length(gossip_bytes) > 0) {
    jyt_dist_gossip_len = jyt_bytes_value_length(gossip_bytes);
    jyt_dist_gossip_buf = (unsigned char *)jyt_xmalloc(jyt_dist_gossip_len);
    memcpy(jyt_dist_gossip_buf, jyt_bytes_value_data(gossip_bytes), jyt_dist_gossip_len);
  }
  pthread_mutex_unlock(&jyt_dist_gossip_mutex);
  return 1;
}

static int jyt_dist_io_write_exact(JytDistLink *link, const unsigned char *buf, size_t len) {
  size_t off = 0;
  while (off < len) {
    if (link->stopping) return 0;
    pthread_mutex_lock(&link->io_mutex);
    int fd = link->fd;
    if (fd < 0) { pthread_mutex_unlock(&link->io_mutex); return 0; }
    ssize_t n = 0;
    int want_ev = 0;
#if !defined(JYT_RUNTIME_NO_OPENSSL)
    if (link->is_tls && link->tls && link->tls->ssl) {
      int rc = SSL_write(link->tls->ssl, buf + off, (int)((len - off) > 65536u ? 65536u : (len - off)));
      if (rc > 0) {
        n = rc;
      } else {
        int serr = SSL_get_error(link->tls->ssl, rc);
        if (serr == SSL_ERROR_WANT_READ) want_ev = POLLIN;
        else if (serr == SSL_ERROR_WANT_WRITE) want_ev = POLLOUT;
        else { pthread_mutex_unlock(&link->io_mutex); return 0; }
      }
    } else
#elif !defined(JYT_RUNTIME_NO_TLS_HANDLE)
    if (link->is_tls && link->tls && link->tls->ops) {
      n = link->tls->ops->write(link->tls, buf + off, len - off);
      if (n <= 0) { pthread_mutex_unlock(&link->io_mutex); return 0; }
    } else
#endif
    {
      n = write(fd, buf + off, len - off);
      if (n < 0) {
        if (errno == EINTR) { pthread_mutex_unlock(&link->io_mutex); continue; }
        if (errno == EAGAIN || errno == EWOULDBLOCK) want_ev = POLLOUT;
        else { pthread_mutex_unlock(&link->io_mutex); return 0; }
      } else if (n == 0) {
        pthread_mutex_unlock(&link->io_mutex);
        return 0;
      }
    }
    pthread_mutex_unlock(&link->io_mutex);
    if (n > 0) {
      off += (size_t)n;
    } else if (want_ev) {
      struct pollfd pfd = {fd, (short)want_ev, 0};
      int pr;
      do { pr = poll(&pfd, 1, 200); } while (pr < 0 && errno == EINTR);
      if (pr < 0) return 0;
    }
  }
  return 1;
}

static int jyt_dist_io_read_exact(JytDistLink *link, unsigned char *buf, size_t len, long first_wait_ms, int *timed_out) {
  if (timed_out) *timed_out = 0;
  size_t off = 0;
  while (off < len) {
    if (link->stopping) return 0;
    pthread_mutex_lock(&link->io_mutex);
    int fd = link->fd;
    if (fd < 0) { pthread_mutex_unlock(&link->io_mutex); return 0; }
    int has_ssl_pending = 0;
#if !defined(JYT_RUNTIME_NO_OPENSSL)
    if (link->is_tls && link->tls && link->tls->ssl && SSL_pending(link->tls->ssl) > 0) {
      has_ssl_pending = 1;
    }
#elif !defined(JYT_RUNTIME_NO_TLS_HANDLE)
    if (link->is_tls && link->tls && link->tls->ops && fd < 0) {
      has_ssl_pending = 1;
    }
#endif
    pthread_mutex_unlock(&link->io_mutex);

    if (!has_ssl_pending) {
      long w_ms = (off == 0) ? first_wait_ms : 5000;
      struct pollfd pfd = {fd, POLLIN, 0};
      int pr;
      do { pr = poll(&pfd, 1, (int)w_ms); } while (pr < 0 && errno == EINTR);
      if (pr == 0) {
        if (off == 0 && timed_out) *timed_out = 1;
        return 0;
      }
      if (pr < 0) return 0;
    }

    pthread_mutex_lock(&link->io_mutex);
    if (link->fd < 0) { pthread_mutex_unlock(&link->io_mutex); return 0; }
    ssize_t n = 0;
    int want_ev = 0;
#if !defined(JYT_RUNTIME_NO_OPENSSL)
    if (link->is_tls && link->tls && link->tls->ssl) {
      int rc = SSL_read(link->tls->ssl, buf + off, (int)((len - off) > 65536u ? 65536u : (len - off)));
      if (rc > 0) {
        n = rc;
      } else {
        int serr = SSL_get_error(link->tls->ssl, rc);
        if (serr == SSL_ERROR_WANT_READ) want_ev = POLLIN;
        else if (serr == SSL_ERROR_WANT_WRITE) want_ev = POLLOUT;
        else { pthread_mutex_unlock(&link->io_mutex); return 0; }
      }
    } else
#elif !defined(JYT_RUNTIME_NO_TLS_HANDLE)
    if (link->is_tls && link->tls && link->tls->ops) {
      n = link->tls->ops->read(link->tls, buf + off, len - off);
      if (n <= 0) { pthread_mutex_unlock(&link->io_mutex); return 0; }
    } else
#endif
    {
      n = read(link->fd, buf + off, len - off);
      if (n < 0) {
        if (errno == EINTR) { pthread_mutex_unlock(&link->io_mutex); continue; }
        if (errno == EAGAIN || errno == EWOULDBLOCK) want_ev = POLLIN;
        else { pthread_mutex_unlock(&link->io_mutex); return 0; }
      } else if (n == 0) {
        pthread_mutex_unlock(&link->io_mutex);
        return 0;
      }
    }
    pthread_mutex_unlock(&link->io_mutex);
    if (n > 0) {
      off += (size_t)n;
    } else if (want_ev == POLLOUT) {
      struct pollfd pfd = {fd, POLLOUT, 0};
      int pr;
      do { pr = poll(&pfd, 1, 50); } while (pr < 0 && errno == EINTR);
    }
  }
  return 1;
}

static void jyt_dist_pack_hdr24(unsigned char hdr[24], unsigned char flags, unsigned char ftype,
                                unsigned char chan, uint16_t res16, uint64_t corr_id,
                                const unsigned char *pdata, size_t plen) {
  hdr[0] = JYT_WIRE_V2_MAGIC_0;
  hdr[1] = JYT_WIRE_V2_MAGIC_1;
  hdr[2] = JYT_WIRE_V2_VER;
  hdr[3] = flags;
  hdr[4] = ftype;
  hdr[5] = chan;
  hdr[6] = (unsigned char)((res16 >> 8) & 0xFFu);
  hdr[7] = (unsigned char)(res16 & 0xFFu);
  hdr[8]  = (unsigned char)((corr_id >> 56) & 0xFFu);
  hdr[9]  = (unsigned char)((corr_id >> 48) & 0xFFu);
  hdr[10] = (unsigned char)((corr_id >> 40) & 0xFFu);
  hdr[11] = (unsigned char)((corr_id >> 32) & 0xFFu);
  hdr[12] = (unsigned char)((corr_id >> 24) & 0xFFu);
  hdr[13] = (unsigned char)((corr_id >> 16) & 0xFFu);
  hdr[14] = (unsigned char)((corr_id >> 8) & 0xFFu);
  hdr[15] = (unsigned char)(corr_id & 0xFFu);
  uint32_t ul = (uint32_t)plen;
  hdr[16] = (unsigned char)((ul >> 24) & 0xFFu);
  hdr[17] = (unsigned char)((ul >> 16) & 0xFFu);
  hdr[18] = (unsigned char)((ul >> 8) & 0xFFu);
  hdr[19] = (unsigned char)(ul & 0xFFu);
  uint32_t crc = jyt_crc32c_update(0u, hdr, 20u);
  if (plen > 0 && pdata) crc = jyt_crc32c_update(crc, pdata, plen);
  hdr[20] = (unsigned char)((crc >> 24) & 0xFFu);
  hdr[21] = (unsigned char)((crc >> 16) & 0xFFu);
  hdr[22] = (unsigned char)((crc >> 8) & 0xFFu);
  hdr[23] = (unsigned char)(crc & 0xFFu);
}

static int jyt_dist_link_send_single(JytDistLink *link, unsigned char flags, unsigned char ftype,
                                     unsigned char chan, uint16_t res16, uint64_t corr_id,
                                     const unsigned char *pdata, size_t plen) {
  unsigned char hdr[24];
  jyt_dist_pack_hdr24(hdr, flags | JYT_WIRE_FLAG_CRC, ftype, chan, res16, corr_id, pdata, plen);
  pthread_mutex_lock(&link->tx_mutex);
  int ok = jyt_dist_io_write_exact(link, hdr, 24u);
  if (ok && plen > 0 && pdata) ok = jyt_dist_io_write_exact(link, pdata, plen);
  pthread_mutex_unlock(&link->tx_mutex);
  if (ok) {
    pthread_mutex_lock(&link->state_mutex);
    link->frames_sent++;
    link->bytes_sent += 24u + plen;
    if (ftype == JYT_FT_PING || ftype == JYT_FT_PONG) link->heartbeats_sent++;
    pthread_mutex_unlock(&link->state_mutex);
  }
  return ok;
}

/* > 64 KiB payloads fragment into 64 KiB STREAM_CHUNK frames on chan 4 with window credit flow control. */
static int jyt_dist_link_send_raw(JytDistLink *link, unsigned char flags, unsigned char ftype,
                                  unsigned char chan, uint16_t res16, uint64_t corr_id,
                                  const unsigned char *pdata, size_t plen) {
  if (plen > 16777216u) return 0;
  if (plen <= JYT_WIRE_CHUNK_SIZE || ftype == JYT_FT_PING || ftype == JYT_FT_PONG) {
    return jyt_dist_link_send_single(link, flags, ftype, chan, res16, corr_id, pdata, plen);
  }
  uint16_t sid = (uint16_t)((atomic_fetch_add_explicit(&jyt_dist_next_stream_id, 1u, memory_order_relaxed) & 0x7FFFu) | 1u);
  int tx_slot = -1;
  pthread_mutex_lock(&link->state_mutex);
  for (int i = 0; i < 16; i++) {
    if (!link->tx_streams[i].active) {
      link->tx_streams[i].active = 1;
      link->tx_streams[i].stream_id = sid;
      link->tx_streams[i].credits = JYT_WIRE_INIT_CRED;
      tx_slot = i;
      break;
    }
  }
  pthread_mutex_unlock(&link->state_mutex);

  unsigned char open_meta[8];
  open_meta[0] = ftype;
  open_meta[1] = chan;
  open_meta[2] = 0;
  open_meta[3] = 0;
  uint32_t tot = (uint32_t)plen;
  open_meta[4] = (unsigned char)((tot >> 24) & 0xFFu);
  open_meta[5] = (unsigned char)((tot >> 16) & 0xFFu);
  open_meta[6] = (unsigned char)((tot >> 8) & 0xFFu);
  open_meta[7] = (unsigned char)(tot & 0xFFu);

  if (!jyt_dist_link_send_single(link, JYT_WIRE_FLAG_CRC | JYT_WIRE_FLAG_STRM, JYT_FT_STREAM_OPEN, 4u, sid, corr_id, open_meta, 8u)) {
    if (tx_slot >= 0) {
      pthread_mutex_lock(&link->state_mutex);
      link->tx_streams[tx_slot].active = 0;
      pthread_mutex_unlock(&link->state_mutex);
    }
    return 0;
  }
  size_t off = 0;
  while (off < plen) {
    if (tx_slot >= 0) {
      pthread_mutex_lock(&link->state_mutex);
      struct timespec ts;
      clock_gettime(CLOCK_REALTIME, &ts);
      ts.tv_sec += 2;
      while (link->tx_streams[tx_slot].credits <= 0 && link->state != 3 && !link->stopping) {
        if (pthread_cond_timedwait(&link->credit_cond, &link->state_mutex, &ts) == ETIMEDOUT) break;
      }
      link->tx_streams[tx_slot].credits--;
      pthread_mutex_unlock(&link->state_mutex);
    }
    size_t chunk = (plen - off) > JYT_WIRE_CHUNK_SIZE ? JYT_WIRE_CHUNK_SIZE : (plen - off);
    if (!jyt_dist_link_send_single(link, JYT_WIRE_FLAG_CRC | JYT_WIRE_FLAG_STRM, JYT_FT_STREAM_CHUNK, 4u, sid, corr_id, pdata + off, chunk)) {
      if (tx_slot >= 0) {
        pthread_mutex_lock(&link->state_mutex);
        link->tx_streams[tx_slot].active = 0;
        pthread_mutex_unlock(&link->state_mutex);
      }
      return 0;
    }
    off += chunk;
  }
  int end_ok = jyt_dist_link_send_single(link, JYT_WIRE_FLAG_CRC | JYT_WIRE_FLAG_STRM, JYT_FT_STREAM_END, 4u, sid, corr_id, NULL, 0u);
  if (tx_slot >= 0) {
    pthread_mutex_lock(&link->state_mutex);
    link->tx_streams[tx_slot].active = 0;
    pthread_mutex_unlock(&link->state_mutex);
  }
  return end_ok;
}

static void jyt_dist_fail_link_rpcs(long link_id, const char *code, const char *msg) {
  pthread_mutex_lock(&jyt_dist_rpc_mutex);
  for (JytDistRpcWaiter *w = jyt_dist_rpc_waiters; w; w = w->next) {
    if (w->link_id == link_id && !w->done) {
      w->done = 1;
      w->ok = 0;
      snprintf(w->code, sizeof(w->code), "%s", code);
      snprintf(w->message, sizeof(w->message), "%s", msg);
      pthread_cond_signal(&w->cond);
    }
  }
  pthread_mutex_unlock(&jyt_dist_rpc_mutex);
}

static void jyt_dist_complete_rpc(uint64_t corr_id, int is_ok, const unsigned char *pdata, size_t plen) {
  JytBytesBacking *bk = jyt_bytes_backing_new_owned(pdata, plen);
  JytValue bytes_val = jyt_bytes_from_backing(bk, 0, plen, 0);
  pthread_mutex_lock(&jyt_dist_rpc_mutex);
  int matched = 0;
  for (JytDistRpcWaiter *w = jyt_dist_rpc_waiters; w; w = w->next) {
    if (w->corr_id == corr_id && !w->done) {
      w->done = 1;
      w->ok = is_ok;
      w->payload = bytes_val;
      matched = 1;
      pthread_cond_signal(&w->cond);
      break;
    }
  }
  pthread_mutex_unlock(&jyt_dist_rpc_mutex);
  if (!matched) jyt_value_release(bytes_val);
}

static void jyt_dist_close_link_socket(JytDistLink *link) {
  pthread_mutex_lock(&link->io_mutex);
#if !defined(JYT_RUNTIME_NO_OPENSSL)
  if (link->tls) {
    jyt_tls_state_release(link->tls);
    link->tls = NULL;
  }
#endif
  if (link->fd >= 0) {
    close(link->fd);
    link->fd = -1;
  }
  pthread_mutex_unlock(&link->io_mutex);
}

static int jyt_dist_parse_hello_compat(const unsigned char *payload, size_t plen,
                                       const char *want_app, long want_min_schema, long want_schema,
                                       const char *want_cookie,
                                       char **peer_name_out, char **peer_host_out, long *peer_port_out,
                                       char **peer_inc_out, char *err_code, size_t err_len) {
  JytBytesBacking *bk = jyt_bytes_backing_new_owned(payload, plen);
  JytValue bv = jyt_bytes_from_backing(bk, 0, plen, 0);
  JytValue *dec_box = jyt_llvm_codec_decode_value(&bv, NULL);
  jyt_value_release(bv);
  JytValue dec = jyt_runtime_take_boxed_value(dec_box, jyt_nil());
  JytValue ok_f = dec.kind == JYT_JSON ? jyt_json_get_key_borrowed(&dec, "ok") : jyt_bool(0);
  int ok = ok_f.kind == JYT_BOOL && ok_f.as.bool_value;
  jyt_value_release(ok_f);
  if (!ok) {
    jyt_value_release(dec);
    snprintf(err_code, err_len, "bad_hello");
    return 0;
  }
  JytValue hello = jyt_json_get_key_borrowed(&dec, "value");
  jyt_value_release(dec);
  if (hello.kind != JYT_JSON || !hello.as.json_value) {
    jyt_value_release(hello);
    snprintf(err_code, err_len, "bad_hello");
    return 0;
  }
  char *p_app = jyt_object_field_cstr_dup(hello, "app");
  char *p_cookie = jyt_object_field_cstr_dup(hello, "cookie");
  JytValue compat = jyt_json_get_key_borrowed(&hello, "compat");
  long p_schema = compat.kind == JYT_JSON ? jyt_object_field_int(compat, "schema", 1) : 1;
  long p_min_schema = compat.kind == JYT_JSON ? jyt_object_field_int(compat, "min_schema", 1) : 1;
  if (compat.kind == JYT_JSON && (!p_app || !*p_app)) {
    free(p_app);
    p_app = jyt_object_field_cstr_dup(compat, "app");
  }
  jyt_value_release(compat);

  if (want_app && *want_app && p_app && strcmp(want_app, p_app) != 0) {
    free(p_app); free(p_cookie); jyt_value_release(hello);
    snprintf(err_code, err_len, "incompatible_app");
    return 0;
  }
  if (want_cookie && *want_cookie && (!p_cookie || strcmp(want_cookie, p_cookie) != 0)) {
    free(p_app); free(p_cookie); jyt_value_release(hello);
    snprintf(err_code, err_len, "incompatible_cookie");
    return 0;
  }
  if (p_schema < want_min_schema || want_schema < p_min_schema) {
    free(p_app); free(p_cookie); jyt_value_release(hello);
    snprintf(err_code, err_len, "incompatible_schema");
    return 0;
  }
  free(p_app);
  free(p_cookie);

  *peer_name_out = jyt_object_field_cstr_dup(hello, "node_name");
  *peer_host_out = jyt_object_field_cstr_dup(hello, "node_host");
  *peer_port_out = jyt_object_field_int(hello, "node_port", 0);
  *peer_inc_out = jyt_object_field_cstr_dup(hello, "incarnation");
  JytValue nid = jyt_json_get_key_borrowed(&hello, "node_id");
  if (nid.kind == JYT_JSON) {
    if (!*peer_name_out || !**peer_name_out) { free(*peer_name_out); *peer_name_out = jyt_object_field_cstr_dup(nid, "name"); }
    if (!*peer_host_out || !**peer_host_out) { free(*peer_host_out); *peer_host_out = jyt_object_field_cstr_dup(nid, "host"); }
    if (*peer_port_out <= 0) *peer_port_out = jyt_object_field_int(nid, "port", 0);
    if (!*peer_inc_out || !**peer_inc_out) { free(*peer_inc_out); *peer_inc_out = jyt_object_field_cstr_dup(nid, "incarnation"); }
  }
  jyt_value_release(nid);
  jyt_value_release(hello);
  return 1;
}

static int jyt_dist_read_one_frame_blocking(JytDistLink *link, long wait_ms, int *timed_out,
                                            unsigned char *ftype_out, unsigned char *chan_out,
                                            uint16_t *res16_out, uint64_t *corr_out,
                                            unsigned char **pay_out, size_t *plen_out, int *crc_err_out) {
  *pay_out = NULL;
  *plen_out = 0;
  *crc_err_out = 0;
  unsigned char hdr[24];
  if (!jyt_dist_io_read_exact(link, hdr, 24u, wait_ms, timed_out)) return 0;
  if (hdr[0] != JYT_WIRE_V2_MAGIC_0 || hdr[1] != JYT_WIRE_V2_MAGIC_1 || hdr[2] != JYT_WIRE_V2_VER) {
    return 0;
  }
  unsigned char flags = hdr[3];
  *ftype_out = hdr[4];
  *chan_out = hdr[5];
  *res16_out = (uint16_t)(((uint16_t)hdr[6] << 8) | hdr[7]);
  *corr_out = ((uint64_t)hdr[8] << 56) | ((uint64_t)hdr[9] << 48) |
              ((uint64_t)hdr[10] << 40) | ((uint64_t)hdr[11] << 32) |
              ((uint64_t)hdr[12] << 24) | ((uint64_t)hdr[13] << 16) |
              ((uint64_t)hdr[14] << 8)  | (uint64_t)hdr[15];
  uint32_t plen = ((uint32_t)hdr[16] << 24) | ((uint32_t)hdr[17] << 16) |
                  ((uint32_t)hdr[18] << 8)  | (uint32_t)hdr[19];
  uint32_t want_crc = ((uint32_t)hdr[20] << 24) | ((uint32_t)hdr[21] << 16) |
                      ((uint32_t)hdr[22] << 8)  | (uint32_t)hdr[23];
  if (plen > 16777216u) return 0;
  unsigned char *buf = NULL;
  if (plen > 0) {
    buf = (unsigned char *)jyt_xmalloc(plen);
    int dummy_to = 0;
    if (!jyt_dist_io_read_exact(link, buf, plen, 5000, &dummy_to)) {
      free(buf);
      return 0;
    }
  }
  if (flags & JYT_WIRE_FLAG_CRC) {
    uint32_t got = jyt_crc32c_update(0u, hdr, 20u);
    if (plen > 0) got = jyt_crc32c_update(got, buf, plen);
    if (got != want_crc) {
      free(buf);
      *crc_err_out = 1;
      return 0;
    }
  }
  *pay_out = buf;
  *plen_out = plen;
  return 1;
}

static int jyt_dist_connect_and_handshake(JytDistLink *link, char *err_code, size_t err_len) {
  int fd = -1;
  JytTlsState *tls = NULL;
  if (link->is_tls) {
#if !defined(JYT_RUNTIME_NO_TLS_CLIENT)
    char *sni = jyt_object_field_cstr_dup(link->tls_opts, "server_name");
    char *ca = jyt_object_field_cstr_dup(link->tls_opts, "ca_file");
    if (!ca || !*ca) { free(ca); ca = jyt_object_field_cstr_dup(link->tls_opts, "ca_path"); }
    char *cder = jyt_object_field_cstr_dup(link->tls_opts, "ca_der_file");
    char *cert = jyt_object_field_cstr_dup(link->tls_opts, "cert_file");
    if (!cert || !*cert) { free(cert); cert = jyt_object_field_cstr_dup(link->tls_opts, "cert_path"); }
    char *key = jyt_object_field_cstr_dup(link->tls_opts, "key_file");
    if (!key || !*key) { free(key); key = jyt_object_field_cstr_dup(link->tls_opts, "key_path"); }
    char *cpem = jyt_object_field_cstr_dup(link->tls_opts, "cert_pem");
    char *kpem = jyt_object_field_cstr_dup(link->tls_opts, "key_pem");
    char terr[256] = {0};
    JytIoHandle *h = jyt_tls_connect_handle_ex_cstr(link->host, link->port, sni, ca, cder, cert, key, cpem, kpem, terr, sizeof(terr));
    free(sni); free(ca); free(cder); free(cert); free(key); free(cpem); free(kpem);
    if (!h) {
      snprintf(err_code, err_len, "connect_failed");
      return 0;
    }
    fd = h->fd;
    tls = h->tls_state;
    h->fd = -1;
    h->tls_state = NULL;
    h->closed = 1;
    JytValue hv = jyt_io_handle_value_take(h);
    jyt_value_release(hv);
#else
    snprintf(err_code, err_len, "tls_unavailable");
    return 0;
#endif
  } else {
#if !defined(JYT_RUNTIME_NO_TLS_CLIENT)
    fd = jyt_tcp_connect_fd(link->host, link->port);
#endif
    if (fd < 0) {
      snprintf(err_code, err_len, "connect_failed");
      return 0;
    }
  }
  jyt_dist_set_nonblock(fd);
  pthread_mutex_lock(&link->io_mutex);
  link->fd = fd;
  link->tls = tls;
  pthread_mutex_unlock(&link->io_mutex);

  if (!jyt_dist_link_send_single(link, JYT_WIRE_FLAG_CRC, JYT_FT_HANDSHAKE, 0u, 0u, 0u,
                                 link->local_hello, link->local_hello_len)) {
    jyt_dist_close_link_socket(link);
    snprintf(err_code, err_len, "handshake_io");
    return 0;
  }
  int to = 0, crc_err = 0;
  unsigned char ftype = 0, chan = 0;
  uint16_t res16 = 0;
  uint64_t corr = 0;
  unsigned char *pay = NULL;
  size_t plen = 0;
  if (!jyt_dist_read_one_frame_blocking(link, 5000, &to, &ftype, &chan, &res16, &corr, &pay, &plen, &crc_err)) {
    jyt_dist_close_link_socket(link);
    snprintf(err_code, err_len, crc_err ? "corrupt_frame" : "handshake_timeout");
    return 0;
  }
  if (ftype == JYT_FT_REJECT) {
    char *rej = (plen > 0 && pay) ? (char *)jyt_xmalloc(plen + 1u) : NULL;
    if (rej) { memcpy(rej, pay, plen); rej[plen] = '\0'; }
    free(pay);
    jyt_dist_close_link_socket(link);
    snprintf(err_code, err_len, "%s", (rej && *rej) ? rej : "rejected");
    free(rej);
    return 0;
  }
  if (ftype != JYT_FT_HANDSHAKE_ACK) {
    free(pay);
    jyt_dist_close_link_socket(link);
    snprintf(err_code, err_len, "handshake_protocol");
    return 0;
  }
  char *pname = NULL, *phost = NULL, *pinc = NULL;
  long pport = 0;
  if (!jyt_dist_parse_hello_compat(pay, plen, link->local_app, link->local_min_schema, link->local_schema,
                                   link->local_cookie, &pname, &phost, &pport, &pinc, err_code, err_len)) {
    jyt_dist_link_send_single(link, JYT_WIRE_FLAG_CRC, JYT_FT_REJECT, 0u, 0u, 0u,
                              (const unsigned char *)err_code, strlen(err_code));
    free(pay);
    jyt_dist_close_link_socket(link);
    return 0;
  }
  JytBytesBacking *hbk = jyt_bytes_backing_new_owned(pay, plen);
  free(pay);
  pthread_mutex_lock(&link->state_mutex);
  free(link->peer_name); link->peer_name = pname;
  free(link->peer_host); link->peer_host = phost;
  link->peer_port = pport > 0 ? pport : link->port;
  free(link->peer_incarnation); link->peer_incarnation = pinc;
  jyt_value_release(link->peer_hello_bytes);
  link->peer_hello_bytes = jyt_bytes_from_backing(hbk, 0, plen, 0);
  link->last_recv_ns = jyt_now_ns();
  link->state = 1;
  pthread_mutex_unlock(&link->state_mutex);
  return 1;
}

static void jyt_dist_emit_link_event(JytDistLink *link, const char *kind, unsigned char ftype,
                                     unsigned char chan, uint64_t corr_id,
                                     const unsigned char *pay, size_t plen, const char *reason,
                                     int is_rpc_req) {
  pthread_mutex_lock(&link->state_mutex);
  char *pname = jyt_strdup(link->peer_name ? link->peer_name : "");
  char *phost = jyt_strdup(link->peer_host ? link->peer_host : "");
  long pport = link->peer_port;
  char *pinc = jyt_strdup(link->peer_incarnation ? link->peer_incarnation : "");
  JytValue hello_copy = jyt_value_clone(link->peer_hello_bytes);
  unsigned long long rtt = link->rtt_ns;
  pthread_mutex_unlock(&link->state_mutex);

  JytJsonObject *ev = jyt_json_object_new();
  jyt_json_object_set_take(ev, "kind", jyt_string(kind));
  jyt_json_object_set_take(ev, "link_id", jyt_int(link->id));
  jyt_json_object_set_take(ev, "peer_name", jyt_string(pname));
  jyt_json_object_set_take(ev, "peer_host", jyt_string(phost));
  jyt_json_object_set_take(ev, "peer_port", jyt_int(pport));
  jyt_json_object_set_take(ev, "peer_incarnation", jyt_string(pinc));
  jyt_json_object_set_take(ev, "ftype", jyt_int(ftype));
  jyt_json_object_set_take(ev, "channel", jyt_int(chan));
  jyt_json_object_set_take(ev, "corr_id", jyt_int((long)(int64_t)corr_id));
  jyt_json_object_set_take(ev, "rtt_ns", jyt_int((long)rtt));
  jyt_json_object_set_take(ev, "peer_hello", hello_copy);
  if (reason) jyt_json_object_set_take(ev, "reason", jyt_string(reason));
  if (pay && plen > 0) {
    JytBytesBacking *bk = jyt_bytes_backing_new_owned(pay, plen);
    jyt_json_object_set_take(ev, "payload", jyt_bytes_from_backing(bk, 0, plen, 0));
  } else {
    JytBytesBacking *bk = jyt_bytes_backing_new_uninit(0);
    jyt_json_object_set_take(ev, "payload", jyt_bytes_from_backing(bk, 0, 0, 0));
  }
  free(pname); free(phost); free(pinc);
  jyt_dist_enqueue_inbound(jyt_json_value_take(ev), link->id, corr_id, is_rpc_req);
}

static void jyt_dist_handle_complete_frame(JytDistLink *link, unsigned char ftype, unsigned char chan,
                                           uint16_t res16, uint64_t corr_id,
                                           unsigned char *pay, size_t plen) {
  (void)res16;
  if (ftype == JYT_FT_PING) {
    unsigned char *pong_buf = NULL;
    size_t pong_len = 8u;
    pthread_mutex_lock(&jyt_dist_gossip_mutex);
    pong_len = 8u + jyt_dist_gossip_len;
    pong_buf = (unsigned char *)jyt_xmalloc(pong_len);
    if (plen >= 8u && pay) memcpy(pong_buf, pay, 8u);
    else memset(pong_buf, 0, 8u);
    if (jyt_dist_gossip_len > 0 && jyt_dist_gossip_buf) {
      memcpy(pong_buf + 8u, jyt_dist_gossip_buf, jyt_dist_gossip_len);
    }
    pthread_mutex_unlock(&jyt_dist_gossip_mutex);
    jyt_dist_link_send_single(link, JYT_WIRE_FLAG_CRC, JYT_FT_PONG, 0u, 0u, corr_id, pong_buf, pong_len);
    free(pong_buf);
    if (plen > 8u && pay) {
      jyt_dist_emit_link_event(link, "gossip", ftype, chan, corr_id, pay + 8u, plen - 8u, NULL, 0);
    }
    free(pay);
    return;
  }
  if (ftype == JYT_FT_PONG) {
    if (plen >= 8u && pay) {
      uint64_t t0 = ((uint64_t)pay[0] << 56) | ((uint64_t)pay[1] << 48) |
                    ((uint64_t)pay[2] << 40) | ((uint64_t)pay[3] << 32) |
                    ((uint64_t)pay[4] << 24) | ((uint64_t)pay[5] << 16) |
                    ((uint64_t)pay[6] << 8)  | (uint64_t)pay[7];
      unsigned long long now = jyt_now_ns();
      if (now >= t0 && t0 > 0) {
        pthread_mutex_lock(&link->state_mutex);
        link->rtt_ns = now - t0;
        pthread_mutex_unlock(&link->state_mutex);
      }
      if (plen > 8u) {
        jyt_dist_emit_link_event(link, "gossip", ftype, chan, corr_id, pay + 8u, plen - 8u, NULL, 0);
      }
    }
    free(pay);
    return;
  }
  if (ftype == JYT_FT_RPC_REP || ftype == JYT_FT_RPC_ERR) {
    jyt_dist_complete_rpc(corr_id, ftype == JYT_FT_RPC_REP ? 1 : 0, pay, plen);
    free(pay);
    return;
  }
  if (ftype == JYT_FT_RPC_REQ) {
    jyt_dist_emit_link_event(link, "rpc_req", ftype, chan, corr_id, pay, plen, NULL, 1);
    free(pay);
    return;
  }
  jyt_dist_emit_link_event(link, "frame", ftype, chan, corr_id, pay, plen, NULL, 0);
  free(pay);
}

static void jyt_dist_handle_stream_frame(JytDistLink *link, unsigned char ftype, uint16_t sid,
                                         uint64_t corr_id, unsigned char *pay, size_t plen) {
  if (ftype == JYT_FT_STREAM_CREDIT) {
    pthread_mutex_lock(&link->state_mutex);
    for (int i = 0; i < 16; i++) {
      if (link->tx_streams[i].active && link->tx_streams[i].stream_id == sid) {
        int add = (plen >= 1 && pay) ? (int)pay[0] : 2;
        link->tx_streams[i].credits += add;
      }
    }
    pthread_cond_broadcast(&link->credit_cond);
    pthread_mutex_unlock(&link->state_mutex);
    free(pay);
    return;
  }
  if (ftype == JYT_FT_STREAM_OPEN) {
    if (plen >= 8u && pay) {
      uint32_t tot = ((uint32_t)pay[4] << 24) | ((uint32_t)pay[5] << 16) |
                     ((uint32_t)pay[6] << 8)  | (uint32_t)pay[7];
      if (tot <= 16777216u) {
        for (int i = 0; i < 16; i++) {
          if (!link->rx_streams[i].active) {
            link->rx_streams[i].active = 1;
            link->rx_streams[i].stream_id = sid;
            link->rx_streams[i].orig_ftype = pay[0];
            link->rx_streams[i].orig_chan = pay[1];
            link->rx_streams[i].orig_corr_id = corr_id;
            link->rx_streams[i].buf = (unsigned char *)jyt_xmalloc(tot > 0 ? tot : 1u);
            link->rx_streams[i].total_len = tot;
            link->rx_streams[i].recv_len = 0;
            link->rx_streams[i].chunks_since_credit = 0;
            break;
          }
        }
      }
    }
    free(pay);
    return;
  }
  if (ftype == JYT_FT_STREAM_CHUNK) {
    for (int i = 0; i < 16; i++) {
      if (link->rx_streams[i].active && link->rx_streams[i].stream_id == sid) {
        size_t space = link->rx_streams[i].total_len - link->rx_streams[i].recv_len;
        size_t cp = plen <= space ? plen : space;
        if (cp > 0 && pay) memcpy(link->rx_streams[i].buf + link->rx_streams[i].recv_len, pay, cp);
        link->rx_streams[i].recv_len += cp;
        link->rx_streams[i].chunks_since_credit++;
        if (link->rx_streams[i].chunks_since_credit >= 2) {
          link->rx_streams[i].chunks_since_credit = 0;
          unsigned char cbyte = 2u;
          jyt_dist_link_send_single(link, JYT_WIRE_FLAG_CRC, JYT_FT_STREAM_CREDIT, 0u, sid, 0u, &cbyte, 1u);
        }
        break;
      }
    }
    free(pay);
    return;
  }
  if (ftype == JYT_FT_STREAM_END) {
    free(pay);
    for (int i = 0; i < 16; i++) {
      if (link->rx_streams[i].active && link->rx_streams[i].stream_id == sid) {
        unsigned char oftype = link->rx_streams[i].orig_ftype;
        unsigned char ochan = link->rx_streams[i].orig_chan;
        uint64_t ocorr = link->rx_streams[i].orig_corr_id;
        unsigned char *obuf = link->rx_streams[i].buf;
        size_t olen = link->rx_streams[i].recv_len;
        link->rx_streams[i].active = 0;
        link->rx_streams[i].buf = NULL;
        jyt_dist_handle_complete_frame(link, oftype, ochan, 0u, ocorr, obuf, olen);
        break;
      }
    }
    return;
  }
  free(pay);
}

static void *jyt_dist_link_reader_main(void *arg) {
  JytDistLink *link = (JytDistLink *)arg;
  jyt_safepoint_thread_start();
  jyt_alloc_shard_bind_thread();
  unsigned long long next_hb_ns = jyt_now_ns() + (unsigned long long)link->heartbeat_ms * 1000000ULL;
  uint32_t rng = (uint32_t)(jyt_now_ns() ^ (uintptr_t)link);

  jyt_dist_emit_link_event(link, "peer_up", 0, 0, 0, NULL, 0, NULL, 0);

  while (!link->stopping) {
    long poll_ms = link->heartbeat_ms < 50 ? link->heartbeat_ms : 50;
    if (poll_ms < 5) poll_ms = 5;
    int timed_out = 0, crc_err = 0;
    unsigned char ftype = 0, chan = 0;
    uint16_t res16 = 0;
    uint64_t corr = 0;
    unsigned char *pay = NULL;
    size_t plen = 0;

    int got = jyt_dist_read_one_frame_blocking(link, poll_ms, &timed_out, &ftype, &chan, &res16, &corr, &pay, &plen, &crc_err);
    unsigned long long now = jyt_now_ns();

    if (now >= next_hb_ns && !link->stopping && link->state != 3) {
      size_t ping_len = 8u;
      pthread_mutex_lock(&jyt_dist_gossip_mutex);
      ping_len = 8u + jyt_dist_gossip_len;
      unsigned char *ping_buf = (unsigned char *)jyt_xmalloc(ping_len);
      uint64_t tnow = (uint64_t)now;
      ping_buf[0] = (unsigned char)((tnow >> 56) & 0xFFu);
      ping_buf[1] = (unsigned char)((tnow >> 48) & 0xFFu);
      ping_buf[2] = (unsigned char)((tnow >> 40) & 0xFFu);
      ping_buf[3] = (unsigned char)((tnow >> 32) & 0xFFu);
      ping_buf[4] = (unsigned char)((tnow >> 24) & 0xFFu);
      ping_buf[5] = (unsigned char)((tnow >> 16) & 0xFFu);
      ping_buf[6] = (unsigned char)((tnow >> 8) & 0xFFu);
      ping_buf[7] = (unsigned char)(tnow & 0xFFu);
      if (jyt_dist_gossip_len > 0 && jyt_dist_gossip_buf) {
        memcpy(ping_buf + 8u, jyt_dist_gossip_buf, jyt_dist_gossip_len);
      }
      pthread_mutex_unlock(&jyt_dist_gossip_mutex);
      jyt_dist_link_send_single(link, JYT_WIRE_FLAG_CRC, JYT_FT_PING, 0u, 0u, 0u, ping_buf, ping_len);
      free(ping_buf);
      next_hb_ns = now + (unsigned long long)link->heartbeat_ms * 1000000ULL;
    }

    if (got) {
      pthread_mutex_lock(&link->state_mutex);
      link->last_recv_ns = now;
      link->frames_recv++;
      link->bytes_recv += 24u + plen;
      if (ftype == JYT_FT_PING || ftype == JYT_FT_PONG) link->heartbeats_recv++;
      link->state = 1;
      pthread_mutex_unlock(&link->state_mutex);

      if (ftype == JYT_FT_BYE) {
        free(pay);
        jyt_dist_close_link_socket(link);
        pthread_mutex_lock(&link->state_mutex);
        link->state = 3;
        pthread_mutex_unlock(&link->state_mutex);
        jyt_dist_fail_link_rpcs(link->id, "peer_closed", "peer sent BYE");
        jyt_dist_emit_link_event(link, "peer_down", 0, 0, 0, NULL, 0, "bye", 0);
        break;
      }
      if (ftype >= JYT_FT_STREAM_OPEN && ftype <= JYT_FT_STREAM_CREDIT) {
        jyt_dist_handle_stream_frame(link, ftype, res16, corr, pay, plen);
      } else {
        jyt_dist_handle_complete_frame(link, ftype, chan, res16, corr, pay, plen);
      }
      continue;
    }

    if (crc_err) {
      pthread_mutex_lock(&link->state_mutex);
      link->crc_failures++;
      pthread_mutex_unlock(&link->state_mutex);
      jyt_dist_emit_link_event(link, "corrupt_frame", 0, 0, 0, NULL, 0, "corrupt_frame", 0);
    }

    int eof_loss = !timed_out && !link->stopping;
    unsigned long long elapsed_ms = 0;
    pthread_mutex_lock(&link->state_mutex);
    if (now > link->last_recv_ns) elapsed_ms = (now - link->last_recv_ns) / 1000000ULL;
    long cur_state = link->state;
    pthread_mutex_unlock(&link->state_mutex);

    long suspect_ms = link->heartbeat_ms * link->suspect_ticks;
    long dead_ms = link->heartbeat_ms * link->dead_ticks;

    if (!eof_loss && cur_state == 1 && (long)elapsed_ms >= suspect_ms && (long)elapsed_ms < dead_ms) {
      pthread_mutex_lock(&link->state_mutex);
      link->state = 2;
      pthread_mutex_unlock(&link->state_mutex);
      jyt_dist_emit_link_event(link, "peer_suspect", 0, 0, 0, NULL, 0, "heartbeat_timeout", 0);
    }

    if (eof_loss || (long)elapsed_ms >= dead_ms) {
      jyt_dist_close_link_socket(link);
      pthread_mutex_lock(&link->state_mutex);
      link->state = 3;
      pthread_cond_broadcast(&link->credit_cond);
      pthread_mutex_unlock(&link->state_mutex);
      jyt_dist_fail_link_rpcs(link->id, "peer_closed", "noconnection");
      jyt_dist_emit_link_event(link, "peer_down", 0, 0, 0, NULL, 0, "noconnection", 0);

      if (!link->is_outbound || !link->auto_reconnect || link->closed_by_user || link->stopping) {
        break;
      }
      /* Bounded jittered exponential-backoff reconnect preserving link->is_tls + link->tls_opts! */
      long attempt = 0;
      long delay = link->base_backoff_ms > 0 ? link->base_backoff_ms : 100;
      int reconnected = 0;
      while (attempt < link->max_reconnects && !link->stopping && !link->closed_by_user) {
        rng = rng * 1664525u + 1013904223u;
        long jitter = (long)(rng % (uint32_t)(delay / 4 + 1));
        long wait_total = delay + jitter;
        struct timespec ts = { wait_total / 1000, (wait_total % 1000) * 1000000L };
        nanosleep(&ts, NULL);
        if (link->stopping || link->closed_by_user) break;
        char rerr[128] = {0};
        if (jyt_dist_connect_and_handshake(link, rerr, sizeof(rerr))) {
          pthread_mutex_lock(&link->state_mutex);
          link->reconnects++;
          pthread_mutex_unlock(&link->state_mutex);
          jyt_dist_emit_link_event(link, "peer_up", 0, 0, 0, NULL, 0, "reconnected", 0);
          next_hb_ns = jyt_now_ns() + (unsigned long long)link->heartbeat_ms * 1000000ULL;
          reconnected = 1;
          break;
        }
        delay *= 2;
        if (delay > link->max_backoff_ms) delay = link->max_backoff_ms;
        attempt++;
      }
      if (!reconnected) break;
      continue;
    }
  }
  return NULL;
}

static JytDistLink *jyt_dist_alloc_link_base(int is_tls, int is_outbound, const char *host, long port,
                                             JytValue tls_opts, const unsigned char *hello, size_t hello_len,
                                             const char *app, long min_schema, long schema, const char *cookie,
                                             long hb_ms, long suspect_ticks, long dead_ticks) {
  JytDistLink *link = (JytDistLink *)jyt_xmalloc(sizeof(JytDistLink));
  memset(link, 0, sizeof(*link));
  pthread_mutex_init(&link->io_mutex, NULL);
  pthread_mutex_init(&link->tx_mutex, NULL);
  pthread_mutex_init(&link->state_mutex, NULL);
  pthread_cond_init(&link->credit_cond, NULL);
  link->fd = -1;
  link->is_tls = is_tls;
  link->is_outbound = is_outbound;
  link->host = jyt_strdup(host ? host : "127.0.0.1");
  link->port = port;
  link->tls_opts = jyt_value_copy_isolated(tls_opts);
  jyt_value_prepare_global_share(&link->tls_opts);
  link->local_hello_len = hello_len;
  link->local_hello = (unsigned char *)jyt_xmalloc(hello_len > 0 ? hello_len : 1u);
  if (hello_len > 0 && hello) memcpy(link->local_hello, hello, hello_len);
  link->local_app = jyt_strdup(app ? app : "");
  link->local_min_schema = min_schema;
  link->local_schema = schema;
  link->local_cookie = jyt_strdup(cookie ? cookie : "");
  link->peer_hello_bytes = jyt_nil();
  link->heartbeat_ms = hb_ms > 0 ? hb_ms : 1000;
  link->suspect_ticks = suspect_ticks > 0 ? suspect_ticks : 3;
  link->dead_ticks = dead_ticks > 0 ? dead_ticks : 6;
  link->max_reconnects = 8;
  link->base_backoff_ms = 50;
  link->max_backoff_ms = 2000;
  return link;
}

static JytValue jyt_dist_link_status_obj(JytDistLink *link) {
  JytJsonObject *out = jyt_json_object_new();
  pthread_mutex_lock(&link->state_mutex);
  const char *st_s = "dead";
  if (link->state == 1) st_s = "alive";
  else if (link->state == 2) st_s = "suspect";
  else if (link->state == 0) st_s = "connecting";
  jyt_json_object_set_take(out, "link_id", jyt_int(link->id));
  jyt_json_object_set_take(out, "transport", jyt_string(link->is_tls ? "tls" : "tcp"));
  jyt_json_object_set_take(out, "state", jyt_string(st_s));
  jyt_json_object_set_take(out, "peer_name", jyt_string(link->peer_name ? link->peer_name : ""));
  jyt_json_object_set_take(out, "peer_host", jyt_string(link->peer_host ? link->peer_host : link->host));
  jyt_json_object_set_take(out, "peer_port", jyt_int(link->peer_port > 0 ? link->peer_port : link->port));
  jyt_json_object_set_take(out, "peer_incarnation", jyt_string(link->peer_incarnation ? link->peer_incarnation : ""));
  jyt_json_object_set_take(out, "peer_hello", jyt_value_clone(link->peer_hello_bytes));
  jyt_json_object_set_take(out, "rtt_ns", jyt_int((long)link->rtt_ns));
  jyt_json_object_set_take(out, "frames_sent", jyt_int((long)link->frames_sent));
  jyt_json_object_set_take(out, "frames_recv", jyt_int((long)link->frames_recv));
  jyt_json_object_set_take(out, "bytes_sent", jyt_int((long)link->bytes_sent));
  jyt_json_object_set_take(out, "bytes_recv", jyt_int((long)link->bytes_recv));
  jyt_json_object_set_take(out, "heartbeats_sent", jyt_int((long)link->heartbeats_sent));
  jyt_json_object_set_take(out, "heartbeats_recv", jyt_int((long)link->heartbeats_recv));
  jyt_json_object_set_take(out, "crc_failures", jyt_int((long)link->crc_failures));
  jyt_json_object_set_take(out, "reconnects", jyt_int((long)link->reconnects));
  pthread_mutex_unlock(&link->state_mutex);
  return jyt_json_value_take(out);
}

JytValue *jyt_llvm_dist_link_open_value(JytValue *cfg_box) {
  if (!cfg_box || cfg_box->kind != JYT_JSON) {
    return jyt_llvm_box_value(jyt_result_error_cstr("bad_config", "dist_link_open expects config record"));
  }
  JytValue cfg = *cfg_box;
  char *mode = jyt_object_field_cstr_dup(cfg, "mode");
  if (!mode || (strcmp(mode, "tls") != 0 && strcmp(mode, "tcp") != 0)) {
    free(mode);
    return jyt_llvm_box_value(jyt_result_error_cstr("transport_mode_invalid", "expected 'tls' or 'tcp'"));
  }
  int is_tls = strcmp(mode, "tls") == 0;
  free(mode);

  char *host = jyt_object_field_cstr_dup(cfg, "host");
  long port = jyt_object_field_int(cfg, "port", 0);
  JytValue tls_opts = jyt_json_get_key_borrowed(&cfg, "tls_options");
  JytValue hello_v = jyt_json_get_key_borrowed(&cfg, "hello_bytes");
  char *app = jyt_object_field_cstr_dup(cfg, "app");
  long min_schema = jyt_object_field_int(cfg, "min_schema", 1);
  long schema = jyt_object_field_int(cfg, "schema", 1);
  char *cookie = jyt_object_field_cstr_dup(cfg, "cookie");
  long hb_ms = jyt_object_field_int(cfg, "heartbeat_ms", 1000);
  long sus = jyt_object_field_int(cfg, "suspect_ticks", 3);
  long dead = jyt_object_field_int(cfg, "dead_ticks", 6);
  int auto_rec = jyt_object_field_int(cfg, "auto_reconnect", 1) != 0;

  const unsigned char *hptr = hello_v.kind == JYT_BYTES ? jyt_bytes_value_data(&hello_v) : NULL;
  size_t hlen = hello_v.kind == JYT_BYTES ? jyt_bytes_value_length(&hello_v) : 0;

  JytDistLink *link = jyt_dist_alloc_link_base(is_tls, 1, host, port, tls_opts, hptr, hlen,
                                               app, min_schema, schema, cookie, hb_ms, sus, dead);
  link->auto_reconnect = auto_rec;
  link->max_reconnects = jyt_object_field_int(cfg, "max_reconnects", 8);
  link->base_backoff_ms = jyt_object_field_int(cfg, "backoff_ms", 50);
  link->max_backoff_ms = jyt_object_field_int(cfg, "max_backoff_ms", 2000);
  free(host); free(app); free(cookie);
  jyt_value_release(tls_opts);
  jyt_value_release(hello_v);

  char err_code[128] = {0};
  if (!jyt_dist_connect_and_handshake(link, err_code, sizeof(err_code))) {
    jyt_value_release(link->tls_opts);
    jyt_value_release(link->peer_hello_bytes);
    free(link->host); free(link->local_hello); free(link->local_app); free(link->local_cookie);
    free(link);
    return jyt_llvm_box_value(jyt_result_error_cstr(err_code[0] ? err_code : "connect_failed", "peer link open failed"));
  }

  pthread_mutex_lock(&jyt_dist_links_mutex);
  link->id = jyt_dist_next_link_id++;
  link->next = jyt_dist_links;
  jyt_dist_links = link;
  pthread_mutex_unlock(&jyt_dist_links_mutex);

  atomic_store_explicit(&jyt_concurrent_user_threads, 1, memory_order_release);
  const pthread_attr_t *attr = jyt_default_worker_thread_attr(0);
  link->reader_started = (pthread_create(&link->reader_tid, attr, jyt_dist_link_reader_main, link) == 0);

  return jyt_llvm_box_value(jyt_result_ok_take(jyt_dist_link_status_obj(link)));
}

JytValue *jyt_llvm_dist_link_send_value(long link_id, long flags, long ftype, long channel, long corr_id, JytValue *payload) {
  JytDistLink *link = jyt_dist_find_link(link_id);
  if (!link) return jyt_llvm_box_value(jyt_result_error_cstr("peer_closed", "unknown link"));
  const unsigned char *pdata = (payload && payload->kind == JYT_BYTES) ? jyt_bytes_value_data(payload) : NULL;
  size_t plen = (payload && payload->kind == JYT_BYTES) ? jyt_bytes_value_length(payload) : 0;
  if (plen > 16777216u) {
    return jyt_llvm_box_value(jyt_result_error_cstr("frame_too_large", "outbound frame exceeds 16 MiB"));
  }
  int ok = jyt_dist_link_send_raw(link, (unsigned char)flags, (unsigned char)ftype,
                                  (unsigned char)channel, 0u, (uint64_t)(int64_t)corr_id, pdata, plen);
  if (!ok) return jyt_llvm_box_value(jyt_result_error_cstr("peer_closed", "send failed on closed link"));
  return jyt_llvm_box_value(jyt_result_ok_take(jyt_bool(1)));
}

JytValue *jyt_llvm_dist_link_rpc_value(long link_id, long channel, JytValue *payload, long timeout_ms) {
  JytDistLink *link = jyt_dist_find_link(link_id);
  if (!link) return jyt_llvm_box_value(jyt_result_error_cstr("peer_closed", "unknown link"));
  const unsigned char *pdata = (payload && payload->kind == JYT_BYTES) ? jyt_bytes_value_data(payload) : NULL;
  size_t plen = (payload && payload->kind == JYT_BYTES) ? jyt_bytes_value_length(payload) : 0;

  JytDistRpcWaiter waiter;
  memset(&waiter, 0, sizeof(waiter));
  waiter.corr_id = atomic_fetch_add_explicit(&jyt_dist_next_corr_id, 1ULL, memory_order_relaxed);
  waiter.link_id = link_id;
  waiter.payload = jyt_nil();
  pthread_cond_init(&waiter.cond, NULL);

  pthread_mutex_lock(&jyt_dist_rpc_mutex);
  waiter.next = jyt_dist_rpc_waiters;
  jyt_dist_rpc_waiters = &waiter;
  pthread_mutex_unlock(&jyt_dist_rpc_mutex);

  if (!jyt_dist_link_send_raw(link, JYT_WIRE_FLAG_CRC, JYT_FT_RPC_REQ, (unsigned char)channel, 0u,
                              waiter.corr_id, pdata, plen)) {
    pthread_mutex_lock(&jyt_dist_rpc_mutex);
    JytDistRpcWaiter **cur = &jyt_dist_rpc_waiters;
    while (*cur) { if (*cur == &waiter) { *cur = waiter.next; break; } cur = &(*cur)->next; }
    pthread_mutex_unlock(&jyt_dist_rpc_mutex);
    jyt_value_release(waiter.payload);
    pthread_cond_destroy(&waiter.cond);
    return jyt_llvm_box_value(jyt_result_error_cstr("peer_closed", "failed writing RPC request"));
  }

  long eff_to = timeout_ms > 0 ? timeout_ms : 5000;
  struct timespec deadline;
  clock_gettime(CLOCK_REALTIME, &deadline);
  deadline.tv_sec += eff_to / 1000;
  deadline.tv_nsec += (eff_to % 1000) * 1000000L;
  if (deadline.tv_nsec >= 1000000000L) {
    deadline.tv_sec += deadline.tv_nsec / 1000000000L;
    deadline.tv_nsec %= 1000000000L;
  }

  jyt_worker_before_blocking();
  pthread_mutex_lock(&jyt_dist_rpc_mutex);
  int timed_out = 0;
  while (!waiter.done) {
    if (pthread_cond_timedwait(&waiter.cond, &jyt_dist_rpc_mutex, &deadline) == ETIMEDOUT) {
      if (!waiter.done) timed_out = 1;
      break;
    }
  }
  JytDistRpcWaiter **cur = &jyt_dist_rpc_waiters;
  while (*cur) { if (*cur == &waiter) { *cur = waiter.next; break; } cur = &(*cur)->next; }
  pthread_mutex_unlock(&jyt_dist_rpc_mutex);
  pthread_cond_destroy(&waiter.cond);

  if (timed_out) {
    jyt_value_release(waiter.payload);
    return jyt_llvm_box_value(jyt_result_error_cstr("timeout", "Remote.call timed out"));
  }
  if (!waiter.ok && waiter.payload.kind == JYT_NIL) {
    return jyt_llvm_box_value(jyt_result_error_cstr(waiter.code[0] ? waiter.code : "peer_closed",
                                                    waiter.message[0] ? waiter.message : "RPC failed"));
  }
  JytJsonObject *res = jyt_json_object_new();
  jyt_json_object_set_take(res, "rpc_ok", jyt_bool(waiter.ok));
  jyt_json_object_set_take(res, "payload", waiter.payload);
  return jyt_llvm_box_value(jyt_result_ok_take(jyt_json_value_take(res)));
}

long jyt_llvm_dist_link_close_i64(long link_id, long send_bye) {
  JytDistLink *link = jyt_dist_find_link(link_id);
  if (!link) return 0;
  link->closed_by_user = 1;
  if (send_bye) {
    jyt_dist_link_send_single(link, JYT_WIRE_FLAG_CRC, JYT_FT_BYE, 0u, 0u, 0u, NULL, 0u);
  }
  link->stopping = 1;
  jyt_dist_close_link_socket(link);
  pthread_mutex_lock(&link->state_mutex);
  link->state = 3;
  pthread_cond_broadcast(&link->credit_cond);
  pthread_mutex_unlock(&link->state_mutex);
  jyt_dist_fail_link_rpcs(link->id, "peer_closed", "link closed");
  if (link->reader_started) {
    pthread_join(link->reader_tid, NULL);
    link->reader_started = 0;
  }
  return 1;
}

JytValue *jyt_llvm_dist_link_status_value(long link_id) {
  if (link_id <= 0) {
    JytJsonArray *arr = jyt_json_array_new();
    pthread_mutex_lock(&jyt_dist_links_mutex);
    for (JytDistLink *l = jyt_dist_links; l; l = l->next) {
      jyt_json_array_append_take(arr, jyt_dist_link_status_obj(l));
    }
    pthread_mutex_unlock(&jyt_dist_links_mutex);
    return jyt_llvm_box_value(jyt_json_array_value_take(arr));
  }
  JytDistLink *link = jyt_dist_find_link(link_id);
  if (!link) return jyt_llvm_nil_value();
  return jyt_llvm_box_value(jyt_dist_link_status_obj(link));
}

static void *jyt_dist_listener_main(void *arg) {
  JytDistListener *ls = (JytDistListener *)arg;
  jyt_safepoint_thread_start();
  jyt_alloc_shard_bind_thread();
  const pthread_attr_t *attr = jyt_default_worker_thread_attr(0);

  while (!ls->stopping && ls->listener_handle && ls->listener_handle->fd >= 0) {
    struct pollfd pfd = { ls->listener_handle->fd, POLLIN, 0 };
    int pr;
    do { pr = poll(&pfd, 1, 100); } while (pr < 0 && errno == EINTR);
    if (pr <= 0 || ls->stopping) continue;

    struct sockaddr_storage peer_sa;
    socklen_t peer_len = sizeof(peer_sa);
    int fd;
    do { fd = jyt_accept_cloexec(ls->listener_handle->fd, (struct sockaddr *)&peer_sa, &peer_len); } while (fd < 0 && errno == EINTR);
    if (fd < 0) continue;

    JytTlsState *tls = NULL;
#if !defined(JYT_RUNTIME_NO_TLS_SERVER)
    if (ls->is_tls) {
      struct timeval tv = { 3, 0 };
      setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
      setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
      tls = (JytTlsState *)jyt_xmalloc(sizeof(JytTlsState));
      memset(tls, 0, sizeof(*tls));
      tls->ops = &jyt_tls_openssl_session_ops;
      tls->ssl = (ls->listener_handle->tls_state && ls->listener_handle->tls_state->ctx)
                 ? SSL_new(ls->listener_handle->tls_state->ctx) : NULL;
      int hs_ok = 0;
      if (tls->ssl) {
        SSL_set_fd(tls->ssl, fd);
        hs_ok = SSL_accept(tls->ssl) == 1;
      }
      if (!hs_ok) {
        jyt_tls_state_release(tls);
        close(fd);
        continue;
      }
      struct timeval ztv = { 0, 0 };
      setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &ztv, sizeof(ztv));
      setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &ztv, sizeof(ztv));
    }
#endif
    jyt_dist_set_nonblock(fd);
    JytDistLink *link = jyt_dist_alloc_link_base(ls->is_tls, 0, ls->host, 0, ls->tls_opts,
                                                 ls->local_hello, ls->local_hello_len,
                                                 ls->local_app, ls->local_min_schema, ls->local_schema,
                                                 ls->local_cookie, ls->heartbeat_ms, ls->suspect_ticks, ls->dead_ticks);
    link->fd = fd;
    link->tls = tls;

    int to = 0, crc_err = 0;
    unsigned char ftype = 0, chan = 0;
    uint16_t res16 = 0;
    uint64_t corr = 0;
    unsigned char *pay = NULL;
    size_t plen = 0;
    if (!jyt_dist_read_one_frame_blocking(link, 3000, &to, &ftype, &chan, &res16, &corr, &pay, &plen, &crc_err) ||
        ftype != JYT_FT_HANDSHAKE) {
      free(pay);
      jyt_dist_close_link_socket(link);
      jyt_value_release(link->tls_opts);
      free(link->host); free(link->local_hello); free(link->local_app); free(link->local_cookie);
      free(link);
      continue;
    }

    char err_code[128] = {0};
    char *pname = NULL, *phost = NULL, *pinc = NULL;
    long pport = 0;
    if (!jyt_dist_parse_hello_compat(pay, plen, ls->local_app, ls->local_min_schema, ls->local_schema,
                                     ls->local_cookie, &pname, &phost, &pport, &pinc, err_code, sizeof(err_code))) {
      jyt_dist_link_send_single(link, JYT_WIRE_FLAG_CRC, JYT_FT_REJECT, 0u, 0u, 0u,
                                (const unsigned char *)err_code, strlen(err_code));
      free(pay);
      jyt_dist_close_link_socket(link);
      jyt_value_release(link->tls_opts);
      free(link->host); free(link->local_hello); free(link->local_app); free(link->local_cookie);
      free(link);
      continue;
    }
    if (!jyt_dist_link_send_single(link, JYT_WIRE_FLAG_CRC, JYT_FT_HANDSHAKE_ACK, 0u, 0u, 0u,
                                   ls->local_hello, ls->local_hello_len)) {
      free(pay); free(pname); free(phost); free(pinc);
      jyt_dist_close_link_socket(link);
      jyt_value_release(link->tls_opts);
      free(link->host); free(link->local_hello); free(link->local_app); free(link->local_cookie);
      free(link);
      continue;
    }

    JytBytesBacking *hbk = jyt_bytes_backing_new_owned(pay, plen);
    free(pay);
    link->peer_name = pname;
    link->peer_host = phost;
    link->peer_port = pport;
    link->peer_incarnation = pinc;
    link->peer_hello_bytes = jyt_bytes_from_backing(hbk, 0, plen, 0);
    link->last_recv_ns = jyt_now_ns();
    link->state = 1;

    pthread_mutex_lock(&jyt_dist_links_mutex);
    link->id = jyt_dist_next_link_id++;
    link->next = jyt_dist_links;
    jyt_dist_links = link;
    pthread_mutex_unlock(&jyt_dist_links_mutex);

    link->reader_started = (pthread_create(&link->reader_tid, attr, jyt_dist_link_reader_main, link) == 0);
  }
  return NULL;
}

JytValue *jyt_llvm_dist_listener_start_value(JytValue *cfg_box) {
  if (!cfg_box || cfg_box->kind != JYT_JSON) {
    return jyt_llvm_box_value(jyt_result_error_cstr("bad_config", "dist_listener_start expects config"));
  }
  JytValue cfg = *cfg_box;
  char *mode = jyt_object_field_cstr_dup(cfg, "mode");
  if (!mode || (strcmp(mode, "tls") != 0 && strcmp(mode, "tcp") != 0)) {
    free(mode);
    return jyt_llvm_box_value(jyt_result_error_cstr("transport_mode_invalid", "expected 'tls' or 'tcp'"));
  }
  int is_tls = strcmp(mode, "tls") == 0;
  free(mode);

  JytValue host_v = jyt_json_get_key_borrowed(&cfg, "host");
  JytValue port_v = jyt_json_get_key_borrowed(&cfg, "port");
  JytValue tls_opts = jyt_json_get_key_borrowed(&cfg, "tls_options");
  JytValue listen_res = is_tls
    ? jyt_tls_listen_builtin(jyt_value_clone(host_v), jyt_value_clone(port_v), jyt_value_clone(tls_opts))
    : jyt_net_listen_builtin(jyt_value_clone(host_v), jyt_value_clone(port_v), jyt_json_empty_object());
  jyt_value_release(host_v);
  jyt_value_release(port_v);

  JytValue ok_f = listen_res.kind == JYT_JSON ? jyt_json_get_key_borrowed(&listen_res, "ok") : jyt_bool(0);
  int is_ok = ok_f.kind == JYT_BOOL && ok_f.as.bool_value;
  jyt_value_release(ok_f);
  if (!is_ok) {
    jyt_value_release(tls_opts);
    return jyt_llvm_box_value(listen_res);
  }
  JytValue lval = jyt_json_get_key_borrowed(&listen_res, "value");
  JytValue lhandle_v = jyt_json_get_key_borrowed(&lval, "listener");
  JytValue laddr_v = jyt_json_get_key_borrowed(&lval, "local_address");
  long bound_port = laddr_v.kind == JYT_JSON ? jyt_object_field_int(laddr_v, "port", 0) : 0;
  char *bound_host = laddr_v.kind == JYT_JSON ? jyt_object_field_cstr_dup(laddr_v, "host") : jyt_strdup("127.0.0.1");
  JytIoHandle *lh = lhandle_v.kind == JYT_IO_HANDLE ? lhandle_v.as.io_handle_value : NULL;
  if (lh) atomic_fetch_add_explicit(&lh->refs, 1, memory_order_relaxed);
  jyt_value_release(laddr_v);
  jyt_value_release(lhandle_v);
  jyt_value_release(lval);
  jyt_value_release(listen_res);

  JytValue hello_v = jyt_json_get_key_borrowed(&cfg, "hello_bytes");
  JytDistListener *ls = (JytDistListener *)jyt_xmalloc(sizeof(JytDistListener));
  memset(ls, 0, sizeof(*ls));
  ls->is_tls = is_tls;
  ls->host = bound_host;
  ls->bound_port = bound_port;
  ls->listener_handle = lh;
  ls->tls_opts = jyt_value_copy_isolated(tls_opts);
  jyt_value_prepare_global_share(&ls->tls_opts);
  jyt_value_release(tls_opts);
  ls->local_hello_len = hello_v.kind == JYT_BYTES ? jyt_bytes_value_length(&hello_v) : 0;
  ls->local_hello = (unsigned char *)jyt_xmalloc(ls->local_hello_len > 0 ? ls->local_hello_len : 1u);
  if (ls->local_hello_len > 0) memcpy(ls->local_hello, jyt_bytes_value_data(&hello_v), ls->local_hello_len);
  jyt_value_release(hello_v);
  ls->local_app = jyt_object_field_cstr_dup(cfg, "app");
  ls->local_min_schema = jyt_object_field_int(cfg, "min_schema", 1);
  ls->local_schema = jyt_object_field_int(cfg, "schema", 1);
  ls->local_cookie = jyt_object_field_cstr_dup(cfg, "cookie");
  ls->heartbeat_ms = jyt_object_field_int(cfg, "heartbeat_ms", 1000);
  ls->suspect_ticks = jyt_object_field_int(cfg, "suspect_ticks", 3);
  ls->dead_ticks = jyt_object_field_int(cfg, "dead_ticks", 6);

  pthread_mutex_lock(&jyt_dist_links_mutex);
  ls->id = jyt_dist_next_listener_id++;
  ls->next = jyt_dist_listeners;
  jyt_dist_listeners = ls;
  pthread_mutex_unlock(&jyt_dist_links_mutex);

  atomic_store_explicit(&jyt_concurrent_user_threads, 1, memory_order_release);
  const pthread_attr_t *attr = jyt_default_worker_thread_attr(0);
  pthread_create(&ls->tid, attr, jyt_dist_listener_main, ls);

  JytJsonObject *res = jyt_json_object_new();
  jyt_json_object_set_take(res, "listener_id", jyt_int(ls->id));
  jyt_json_object_set_take(res, "host", jyt_string(ls->host));
  jyt_json_object_set_take(res, "port", jyt_int(ls->bound_port));
  return jyt_llvm_box_value(jyt_result_ok_take(jyt_json_value_take(res)));
}

long jyt_llvm_dist_listener_stop_i64(long listener_id) {
  pthread_mutex_lock(&jyt_dist_links_mutex);
  JytDistListener *found = NULL;
  for (JytDistListener *l = jyt_dist_listeners; l; l = l->next) {
    if (l->id == listener_id) { found = l; break; }
  }
  pthread_mutex_unlock(&jyt_dist_links_mutex);
  if (!found) return 0;
  found->stopping = 1;
  if (found->listener_handle) {
    JytValue hv = jyt_io_handle_value_take(found->listener_handle);
    found->listener_handle = NULL;
    JytValue cl = jyt_stream_close_builtin(hv);
    jyt_value_release(cl);
  }
  pthread_join(found->tid, NULL);
  return 1;
}

/* ---- v614a Per-Subsystem Isolated State Cells, Ticker & Dedicated WORK Lane ---- */

#define JYT_DIST_STATE_SLOTS 8
typedef struct {
  pthread_mutex_t mutex;
  pthread_cond_t cond;
  JytValue value;
} JytDistStateCell;

static pthread_once_t jyt_dist_cells_once = PTHREAD_ONCE_INIT;
static JytDistStateCell jyt_dist_cells[JYT_DIST_STATE_SLOTS];

static void jyt_dist_cells_init_once(void) {
  for (int i = 0; i < JYT_DIST_STATE_SLOTS; i++) {
    pthread_mutex_init(&jyt_dist_cells[i].mutex, NULL);
    pthread_cond_init(&jyt_dist_cells[i].cond, NULL);
    jyt_dist_cells[i].value = jyt_nil();
  }
}

JytValue *jyt_llvm_dist_state_get_value(long slot) {
  pthread_once(&jyt_dist_cells_once, jyt_dist_cells_init_once);
  if (slot < 0 || slot >= JYT_DIST_STATE_SLOTS) return jyt_llvm_nil_value();
  JytDistStateCell *c = &jyt_dist_cells[slot];
  pthread_mutex_lock(&c->mutex);
  JytValue out = jyt_value_copy_isolated(c->value);
  pthread_mutex_unlock(&c->mutex);
  return jyt_llvm_box_value(out);
}

long jyt_llvm_dist_state_set_i64(long slot, JytValue *val) {
  pthread_once(&jyt_dist_cells_once, jyt_dist_cells_init_once);
  if (slot < 0 || slot >= JYT_DIST_STATE_SLOTS) return 0;
  JytDistStateCell *c = &jyt_dist_cells[slot];
  JytValue next = val ? jyt_value_copy_isolated(*val) : jyt_nil();
  jyt_value_prepare_global_share(&next);
  pthread_mutex_lock(&c->mutex);
  jyt_value_release(c->value);
  c->value = next;
  pthread_cond_broadcast(&c->cond);
  pthread_mutex_unlock(&c->mutex);
  return 1;
}

JytValue *jyt_llvm_dist_state_step_value(long slot, JytValue *step_fn, JytValue *arg) {
  pthread_once(&jyt_dist_cells_once, jyt_dist_cells_init_once);
  if (slot < 0 || slot >= JYT_DIST_STATE_SLOTS || !step_fn || step_fn->kind != JYT_CALLABLE) {
    return jyt_llvm_nil_value();
  }
  JytDistStateCell *c = &jyt_dist_cells[slot];
  pthread_mutex_lock(&c->mutex);
  JytValue cur = c->value;
  c->value = jyt_nil();
  JytValue arg_copy = arg ? jyt_region_promote_value(*arg) : jyt_nil();
  JytRegionSuspend saved = jyt_region_suspend_begin();
  JytValue fn_copy = jyt_value_clone(*step_fn);
  JytValue *argv[2] = { jyt_llvm_box_value(cur), jyt_llvm_box_value(arg_copy) };
  JytValue *ret_box = jyt_rt_callable_invoke_owned_argv(&fn_copy, argv, 2);
  jyt_region_suspend_end(saved);
  jyt_value_release(fn_copy);
  JytValue res = jyt_runtime_take_boxed_value(ret_box, jyt_nil());
  JytValue out_val = jyt_nil();
  if (res.kind == JYT_JSON) {
    JytValue next_st = jyt_json_get_key_borrowed(&res, "state");
    JytValue next_iso = jyt_value_copy_isolated(next_st);
    jyt_value_prepare_global_share(&next_iso);
    jyt_value_release(next_st);
    c->value = next_iso;
    JytValue out_b = jyt_json_get_key_borrowed(&res, "out");
    out_val = jyt_value_copy_isolated(out_b);
    jyt_value_release(out_b);
    JytValue n_b = jyt_json_get_key_borrowed(&res, "notify");
    int should_notify = n_b.kind == JYT_BOOL && n_b.as.bool_value;
    jyt_value_release(n_b);
    if (should_notify) pthread_cond_broadcast(&c->cond);
  }
  jyt_value_release(res);
  pthread_mutex_unlock(&c->mutex);
  return jyt_llvm_box_value(out_val);
}

JytValue *jyt_llvm_dist_state_wait_value(long slot, JytValue *poll_fn, JytValue *arg, long timeout_ms) {
  pthread_once(&jyt_dist_cells_once, jyt_dist_cells_init_once);
  if (slot < 0 || slot >= JYT_DIST_STATE_SLOTS || !poll_fn || poll_fn->kind != JYT_CALLABLE) {
    return jyt_llvm_nil_value();
  }
  JytDistStateCell *c = &jyt_dist_cells[slot];
  unsigned long long deadline_ns = timeout_ms > 0
    ? jyt_now_ns() + (unsigned long long)timeout_ms * 1000000ULL : 0ULL;

  jyt_worker_before_blocking();
  pthread_mutex_lock(&c->mutex);
  for (;;) {
    JytValue arg_copy = arg ? jyt_region_promote_value(*arg) : jyt_nil();
    JytRegionSuspend saved = jyt_region_suspend_begin();
    JytValue fn_copy = jyt_value_clone(*poll_fn);
    JytValue st_copy = jyt_value_clone(c->value);
    JytValue *argv[2] = { jyt_llvm_box_value(st_copy), jyt_llvm_box_value(arg_copy) };
    JytValue *ret_box = jyt_rt_callable_invoke_owned_argv(&fn_copy, argv, 2);
    jyt_region_suspend_end(saved);
    jyt_value_release(fn_copy);
    JytValue res = jyt_runtime_take_boxed_value(ret_box, jyt_nil());
    JytValue done_b = res.kind == JYT_JSON ? jyt_json_get_key_borrowed(&res, "done") : jyt_bool(1);
    int is_done = done_b.kind == JYT_BOOL && done_b.as.bool_value;
    jyt_value_release(done_b);
    JytValue out_b = res.kind == JYT_JSON ? jyt_json_get_key_borrowed(&res, "out") : jyt_nil();
    JytValue out_iso = jyt_value_copy_isolated(out_b);
    jyt_value_release(out_b);
    jyt_value_release(res);

    if (is_done || timeout_ms <= 0) {
      pthread_mutex_unlock(&c->mutex);
      return jyt_llvm_box_value(out_iso);
    }
    unsigned long long now = jyt_now_ns();
    if (now >= deadline_ns) {
      pthread_mutex_unlock(&c->mutex);
      return jyt_llvm_box_value(out_iso);
    }
    jyt_value_release(out_iso);
    unsigned long long rem_ns = deadline_ns - now;
    if (rem_ns > 25000000ULL) rem_ns = 25000000ULL;
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_sec += (time_t)(rem_ns / 1000000000ULL);
    ts.tv_nsec += (long)(rem_ns % 1000000000ULL);
    if (ts.tv_nsec >= 1000000000L) {
      ts.tv_sec += ts.tv_nsec / 1000000000L;
      ts.tv_nsec %= 1000000000L;
    }
    pthread_cond_timedwait(&c->cond, &c->mutex, &ts);
  }
}

static pthread_mutex_t jyt_dist_ticker_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t jyt_dist_ticker_cond = PTHREAD_COND_INITIALIZER;
static pthread_t jyt_dist_ticker_tid;
static int jyt_dist_ticker_running = 0;
static int jyt_dist_ticker_stopping = 0;
static long jyt_dist_ticker_ms = 50;
static JytValue jyt_dist_ticker_fn = {0};

static void *jyt_dist_ticker_main(void *unused) {
  (void)unused;
  jyt_safepoint_thread_start();
  jyt_alloc_shard_bind_thread();
  pthread_mutex_lock(&jyt_dist_ticker_mutex);
  while (!jyt_dist_ticker_stopping) {
    long wait_ms = jyt_dist_ticker_ms > 5 ? jyt_dist_ticker_ms : 50;
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_sec += wait_ms / 1000;
    ts.tv_nsec += (wait_ms % 1000) * 1000000L;
    if (ts.tv_nsec >= 1000000000L) {
      ts.tv_sec += ts.tv_nsec / 1000000000L;
      ts.tv_nsec %= 1000000000L;
    }
    pthread_cond_timedwait(&jyt_dist_ticker_cond, &jyt_dist_ticker_mutex, &ts);
    if (jyt_dist_ticker_stopping) break;
    JytValue fn_copy = jyt_dist_ticker_fn.kind == JYT_CALLABLE ? jyt_value_clone(jyt_dist_ticker_fn) : jyt_nil();
    pthread_mutex_unlock(&jyt_dist_ticker_mutex);
    if (fn_copy.kind == JYT_CALLABLE) {
      JytRegionSuspend saved = jyt_region_suspend_begin();
      JytValue *ret_box = jyt_rt_callable_invoke_owned_argv(&fn_copy, NULL, 0);
      jyt_region_suspend_end(saved);
      JytValue ign = jyt_runtime_take_boxed_value(ret_box, jyt_nil());
      jyt_value_release(ign);
      jyt_value_release(fn_copy);
    }
    pthread_mutex_lock(&jyt_dist_ticker_mutex);
  }
  pthread_mutex_unlock(&jyt_dist_ticker_mutex);
  return NULL;
}

long jyt_llvm_dist_ticker_start_i64(long interval_ms, JytValue *tick_fn) {
  if (!tick_fn || tick_fn->kind != JYT_CALLABLE) return 0;
  (void)jyt_llvm_dist_ticker_stop_i64();
  pthread_mutex_lock(&jyt_dist_ticker_mutex);
  jyt_value_release(jyt_dist_ticker_fn);
  JytValue c = jyt_value_copy_isolated(*tick_fn);
  jyt_value_prepare_global_share(&c);
  jyt_dist_ticker_fn = c;
  jyt_dist_ticker_ms = interval_ms > 5 ? interval_ms : 50;
  jyt_dist_ticker_stopping = 0;
  jyt_dist_ticker_running = 1;
  atomic_store_explicit(&jyt_concurrent_user_threads, 1, memory_order_release);
  const pthread_attr_t *attr = jyt_default_worker_thread_attr(0);
  pthread_create(&jyt_dist_ticker_tid, attr, jyt_dist_ticker_main, NULL);
  pthread_mutex_unlock(&jyt_dist_ticker_mutex);
  return 1;
}

long jyt_llvm_dist_ticker_stop_i64(void) {
  pthread_mutex_lock(&jyt_dist_ticker_mutex);
  if (!jyt_dist_ticker_running) {
    pthread_mutex_unlock(&jyt_dist_ticker_mutex);
    return 0;
  }
  jyt_dist_ticker_stopping = 1;
  pthread_cond_broadcast(&jyt_dist_ticker_cond);
  pthread_t tid = jyt_dist_ticker_tid;
  jyt_dist_ticker_running = 0;
  jyt_value_release(jyt_dist_ticker_fn);
  jyt_dist_ticker_fn = jyt_nil();
  pthread_mutex_unlock(&jyt_dist_ticker_mutex);
  pthread_join(tid, NULL);
  return 1;
}

typedef struct JytDistWorkTask {
  JytValue fn;
  JytValue arg;
  struct JytDistWorkTask *next;
} JytDistWorkTask;

static pthread_mutex_t jyt_dist_work_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t jyt_dist_work_cond = PTHREAD_COND_INITIALIZER;
static JytDistWorkTask *jyt_dist_work_head = NULL;
static JytDistWorkTask *jyt_dist_work_tail = NULL;
static int jyt_dist_work_started = 0;
static pthread_t jyt_dist_work_threads[4];
static _Atomic long jyt_dist_work_queued = 0;
static _Atomic long jyt_dist_work_active = 0;
static _Atomic long jyt_dist_work_completed = 0;

static void *jyt_dist_work_main(void *unused) {
  (void)unused;
  jyt_safepoint_thread_start();
  jyt_alloc_shard_bind_thread();
  for (;;) {
    pthread_mutex_lock(&jyt_dist_work_mutex);
    while (!jyt_dist_work_head) {
      pthread_cond_wait(&jyt_dist_work_cond, &jyt_dist_work_mutex);
    }
    JytDistWorkTask *t = jyt_dist_work_head;
    jyt_dist_work_head = t->next;
    if (!jyt_dist_work_head) jyt_dist_work_tail = NULL;
    atomic_fetch_sub_explicit(&jyt_dist_work_queued, 1, memory_order_relaxed);
    atomic_fetch_add_explicit(&jyt_dist_work_active, 1, memory_order_relaxed);
    pthread_mutex_unlock(&jyt_dist_work_mutex);

    JytRegionSuspend saved = jyt_region_suspend_begin();
    JytValue *argv[1] = { jyt_llvm_box_value(t->arg) };
    JytValue *ret_box = jyt_rt_callable_invoke_owned_argv(&t->fn, argv, 1);
    jyt_region_suspend_end(saved);
    JytValue ign = jyt_runtime_take_boxed_value(ret_box, jyt_nil());
    jyt_value_release(ign);
    jyt_value_release(t->fn);
    free(t);

    atomic_fetch_sub_explicit(&jyt_dist_work_active, 1, memory_order_relaxed);
    atomic_fetch_add_explicit(&jyt_dist_work_completed, 1, memory_order_relaxed);
  }
  return NULL;
}

long jyt_llvm_dist_spawn_work_i64(JytValue *work_fn, JytValue *arg) {
  if (!work_fn || work_fn->kind != JYT_CALLABLE) return 0;
  pthread_mutex_lock(&jyt_dist_work_mutex);
  if (!jyt_dist_work_started) {
    jyt_dist_work_started = 1;
    atomic_store_explicit(&jyt_concurrent_user_threads, 1, memory_order_release);
    const pthread_attr_t *attr = jyt_default_worker_thread_attr(0);
    for (int i = 0; i < 4; i++) {
      pthread_create(&jyt_dist_work_threads[i], attr, jyt_dist_work_main, NULL);
    }
  }
  JytDistWorkTask *t = (JytDistWorkTask *)jyt_xmalloc(sizeof(JytDistWorkTask));
  t->fn = jyt_value_copy_isolated(*work_fn);
  jyt_value_prepare_global_share(&t->fn);
  t->arg = arg ? jyt_value_copy_isolated(*arg) : jyt_nil();
  jyt_value_prepare_global_share(&t->arg);
  t->next = NULL;
  if (jyt_dist_work_tail) jyt_dist_work_tail->next = t;
  else jyt_dist_work_head = t;
  jyt_dist_work_tail = t;
  atomic_fetch_add_explicit(&jyt_dist_work_queued, 1, memory_order_relaxed);
  pthread_cond_signal(&jyt_dist_work_cond);
  pthread_mutex_unlock(&jyt_dist_work_mutex);
  return 1;
}

JytValue *jyt_llvm_dist_plane_stats_value(void) {
  JytJsonObject *out = jyt_json_object_new();
  jyt_json_object_set_take(out, "control_queued", jyt_int(atomic_load_explicit(&jyt_dist_in_queued, memory_order_relaxed)));
  jyt_json_object_set_take(out, "control_active", jyt_int(atomic_load_explicit(&jyt_dist_in_active, memory_order_relaxed)));
  jyt_json_object_set_take(out, "control_processed", jyt_int(atomic_load_explicit(&jyt_dist_in_processed, memory_order_relaxed)));
  jyt_json_object_set_take(out, "work_queued", jyt_int(atomic_load_explicit(&jyt_dist_work_queued, memory_order_relaxed)));
  jyt_json_object_set_take(out, "work_active", jyt_int(atomic_load_explicit(&jyt_dist_work_active, memory_order_relaxed)));
  jyt_json_object_set_take(out, "work_completed", jyt_int(atomic_load_explicit(&jyt_dist_work_completed, memory_order_relaxed)));
  return jyt_llvm_box_value(jyt_json_value_take(out));
}

JytValue *jyt_llvm_net_listen_loopback_value(void) {
  return jyt_llvm_box_value(jyt_net_listen_loopback_builtin());
}

JytValue *jyt_llvm_net_connect_loopback_value(JytValue *listener) {
  return jyt_llvm_box_value(jyt_net_connect_loopback_builtin(listener ? jyt_value_clone(*listener) : jyt_nil()));
}

JytValue *jyt_llvm_net_connect_host_value(const char *host, long port) {
  if (!host) return jyt_llvm_box_value(jyt_nil());
  return jyt_llvm_box_value(jyt_net_connect_host_builtin(jyt_sds_value(host), jyt_int(port)));
}

JytValue *jyt_llvm_net_accept_one_value(JytValue *listener) {
  return jyt_llvm_box_value(jyt_net_accept_one_builtin(listener ? jyt_value_clone(*listener) : jyt_nil()));
}

JytValue *jyt_llvm_net_accept_one_timeout_value(JytValue *listener, long timeout_ms) {
  return jyt_llvm_box_value(jyt_net_accept_one_timeout_builtin(listener ? jyt_value_clone(*listener) : jyt_nil(), jyt_int(timeout_ms)));
}

JytValue *jyt_llvm_net_write_all_boxed_value(JytValue *connection, JytValue *text) {
  return jyt_llvm_box_value(jyt_net_write_all_builtin(
    connection ? jyt_value_clone(*connection) : jyt_nil(),
    text ? jyt_value_clone(*text) : jyt_nil()));
}

JytValue *jyt_llvm_net_write_all_timeout_boxed_value(JytValue *connection, JytValue *text, long timeout_ms) {
  return jyt_llvm_box_value(jyt_net_write_all_timeout_builtin(
    connection ? jyt_value_clone(*connection) : jyt_nil(),
    text ? jyt_value_clone(*text) : jyt_nil(), jyt_int(timeout_ms)));
}

JytValue *jyt_llvm_net_write_stream_value(JytValue *connection, JytValue *stream, long timeout_ms) {
  return jyt_llvm_box_value(jyt_net_write_stream_builtin(connection ? jyt_value_clone(*connection) : jyt_nil(), stream ? jyt_value_clone(*stream) : jyt_nil(), jyt_int(timeout_ms)));
}

JytValue *jyt_llvm_net_read_some_value(JytValue *connection, long max_bytes) {
  return jyt_llvm_box_value(jyt_net_read_some_builtin(connection ? jyt_value_clone(*connection) : jyt_nil(), jyt_int(max_bytes)));
}

JytValue *jyt_llvm_net_read_some_timeout_value(JytValue *connection, long max_bytes, long timeout_ms) {
  return jyt_llvm_box_value(jyt_net_read_some_timeout_builtin(connection ? jyt_value_clone(*connection) : jyt_nil(), jyt_int(max_bytes), jyt_int(timeout_ms)));
}

JytValue *jyt_llvm_net_read_exact_timeout_value(JytValue *connection, long byte_count, long timeout_ms) {
  return jyt_llvm_box_value(jyt_net_read_exact_timeout_builtin(connection ? jyt_value_clone(*connection) : jyt_nil(), jyt_int(byte_count), jyt_int(timeout_ms)));
}

JytValue *jyt_llvm_net_close_fd_value(JytValue *connection) {
  return jyt_llvm_box_value(jyt_net_close_fd_builtin(connection ? jyt_value_clone(*connection) : jyt_nil()));
}

JytValue *jyt_llvm_net_listen_value(JytValue *host, JytValue *port, JytValue *options) { return jyt_llvm_box_value(jyt_net_listen_builtin(host ? jyt_value_clone(*host) : jyt_string(""), port ? jyt_value_clone(*port) : jyt_int(0), options ? jyt_value_clone(*options) : jyt_json_empty_object())); }
JytValue *jyt_llvm_net_connect_value(JytValue *host, JytValue *port, JytValue *options) { return jyt_llvm_box_value(jyt_net_connect_builtin(host ? jyt_value_clone(*host) : jyt_string(""), port ? jyt_value_clone(*port) : jyt_int(0), options ? jyt_value_clone(*options) : jyt_json_empty_object())); }
JytValue *jyt_llvm_listener_accept_value(JytValue *listener, JytValue *timeout) { return jyt_llvm_box_value(jyt_listener_accept_builtin(listener ? jyt_value_clone(*listener) : jyt_nil(), timeout ? jyt_value_clone(*timeout) : jyt_int(-1))); }
JytValue *jyt_llvm_connection_shutdown_value(JytValue *connection, JytValue *direction) { return jyt_llvm_box_value(jyt_connection_shutdown_builtin(connection ? jyt_value_clone(*connection) : jyt_nil(), direction ? jyt_value_clone(*direction) : jyt_string("both"))); }
JytValue *jyt_llvm_connection_address_value(JytValue *connection, JytValue *which) { return jyt_llvm_box_value(jyt_connection_address_builtin(connection ? jyt_value_clone(*connection) : jyt_nil(), which ? jyt_value_clone(*which) : jyt_string("peer"))); }
JytValue *jyt_llvm_connection_set_nodelay_value(JytValue *connection, JytValue *enabled) { return jyt_llvm_box_value(jyt_connection_set_nodelay_builtin(connection ? jyt_value_clone(*connection) : jyt_nil(), enabled ? jyt_value_clone(*enabled) : jyt_bool(0))); }
JytValue *jyt_llvm_udp_bind_value(JytValue *host, JytValue *port) { return jyt_llvm_box_value(jyt_udp_bind_builtin(host ? jyt_value_clone(*host) : jyt_string(""), port ? jyt_value_clone(*port) : jyt_int(0))); }
JytValue *jyt_llvm_udp_send_to_value(JytValue *socket_value, JytValue *data, JytValue *host, JytValue *port) { return jyt_llvm_box_value(jyt_udp_send_to_builtin(socket_value ? jyt_value_clone(*socket_value) : jyt_nil(), data ? jyt_value_clone(*data) : jyt_bytes_from_parts(NULL,0), host ? jyt_value_clone(*host) : jyt_string(""), port ? jyt_value_clone(*port) : jyt_int(0))); }
JytValue *jyt_llvm_udp_recv_from_value(JytValue *socket_value, JytValue *maximum, JytValue *timeout) { return jyt_llvm_box_value(jyt_udp_recv_from_builtin(socket_value ? jyt_value_clone(*socket_value) : jyt_nil(), maximum ? jyt_value_clone(*maximum) : jyt_int(0), timeout ? jyt_value_clone(*timeout) : jyt_int(-1))); }
JytValue *jyt_llvm_cancel_token_value(void) { return jyt_llvm_box_value(jyt_cancel_token_builtin()); }
JytValue *jyt_llvm_cancel_value(JytValue *token) { return jyt_llvm_box_value(jyt_cancel_builtin(token ? jyt_value_clone(*token) : jyt_nil())); }
JytValue *jyt_llvm_io_select_value(JytValue *handles, JytValue *timeout) { return jyt_llvm_box_value(jyt_io_select_builtin(handles ? jyt_value_clone(*handles) : jyt_json_empty_array(), timeout ? jyt_value_clone(*timeout) : jyt_int(-1))); }
JytValue *jyt_llvm_io_select_async_value(JytValue *handles, JytValue *timeout, JytValue *watcher, JytValue *tag) { return jyt_llvm_box_value(jyt_io_select_async_builtin(handles ? jyt_value_clone(*handles) : jyt_json_empty_array(), timeout ? jyt_value_clone(*timeout) : jyt_int(-1), watcher ? jyt_value_clone(*watcher) : jyt_nil(), tag ? jyt_value_clone(*tag) : jyt_nil())); }
JytValue *jyt_llvm_io_reactor_backend_value(void) { return jyt_llvm_box_value(jyt_io_reactor_backend_builtin()); }
JytValue *jyt_llvm_tls_available_value(void) { return jyt_llvm_box_value(jyt_tls_available_builtin()); }
JytValue *jyt_llvm_tls_provider_value(void) { return jyt_llvm_box_value(jyt_tls_provider_builtin()); }
JytValue *jyt_llvm_tls_provider_version_value(void) { return jyt_llvm_box_value(jyt_tls_provider_version_builtin()); }
JytValue *jyt_llvm_tls_connect_value(JytValue *host, JytValue *port, JytValue *options) { return jyt_llvm_box_value(jyt_tls_connect_builtin(host ? jyt_value_clone(*host) : jyt_string(""), port ? jyt_value_clone(*port) : jyt_int(443), options ? jyt_value_clone(*options) : jyt_json_empty_object())); }
JytValue *jyt_llvm_tls_listen_value(JytValue *host, JytValue *port, JytValue *options) { return jyt_llvm_box_value(jyt_tls_listen_builtin(host ? jyt_value_clone(*host) : jyt_string(""), port ? jyt_value_clone(*port) : jyt_int(0), options ? jyt_value_clone(*options) : jyt_json_empty_object())); }
JytValue *jyt_llvm_tls_accept_value(JytValue *listener, JytValue *options) { return jyt_llvm_box_value(jyt_tls_accept_builtin(listener ? jyt_value_clone(*listener) : jyt_nil(), options ? jyt_value_clone(*options) : jyt_json_empty_object())); }


