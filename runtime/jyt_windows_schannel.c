// SPDX-License-Identifier: Apache-2.0
#if !defined(_WIN32)
#error "jyt_windows_schannel.c must be compiled for a Windows target"
#endif

#include "jyt_windows_schannel.h"
#include "jyt_windows_iocp.h"

#include <stdint.h>

#define JYT_WIN_DLLIMPORT __declspec(dllimport)
#define JYT_WIN_API __stdcall

/* Schannel / SSPI ABI constants (Windows x64) */
#define JYT_SECPKG_CRED_OUTBOUND 0x00000002UL
#define JYT_SECURITY_NATIVE_DREP 0x00000010UL
#define JYT_SCHANNEL_CRED_VERSION 4UL
#define JYT_SP_PROT_TLS1_2_CLIENT 0x00000800UL
#define JYT_SP_PROT_TLS1_3_CLIENT 0x00002000UL
#define JYT_SCH_CRED_NO_DEFAULT_CREDS 0x00000010UL
#define JYT_SCH_CRED_AUTO_CRED_VALIDATION 0x00000020UL
#define JYT_SCH_CRED_REVOCATION_CHECK_CHAIN 0x00000200UL

#define JYT_ISC_REQ_REPLAY_DETECT 0x00000004UL
#define JYT_ISC_REQ_SEQUENCE_DETECT 0x00000008UL
#define JYT_ISC_REQ_CONFIDENTIALITY 0x00000010UL
#define JYT_ISC_REQ_ALLOCATE_MEMORY 0x00000100UL
#define JYT_ISC_REQ_STREAM 0x00008000UL

#define JYT_SEC_E_OK ((int32_t)0x00000000L)
#define JYT_SEC_I_CONTINUE_NEEDED ((int32_t)0x00090312L)
#define JYT_SEC_I_CONTEXT_EXPIRED ((int32_t)0x00090317L)
#define JYT_SEC_I_RENEGOTIATE ((int32_t)0x00090321L)
#define JYT_SEC_E_INCOMPLETE_MESSAGE ((int32_t)0x80090318L)

#define JYT_SECBUFFER_VERSION 0UL
#define JYT_SECBUFFER_EMPTY 0UL
#define JYT_SECBUFFER_DATA 1UL
#define JYT_SECBUFFER_TOKEN 2UL
#define JYT_SECBUFFER_EXTRA 5UL
#define JYT_SECBUFFER_STREAM_TRAILER 6UL
#define JYT_SECBUFFER_STREAM_HEADER 7UL
#define JYT_SECPKG_ATTR_STREAM_SIZES 4UL
#define JYT_SCHANNEL_SHUTDOWN 1UL

#define JYT_AF_INET 2
#define JYT_SOCK_STREAM 1
#define JYT_IPPROTO_TCP 6
#define JYT_HEAP_ZERO_MEMORY 0x00000008UL

typedef struct {
  uintptr_t dwLower;
  uintptr_t dwUpper;
} JytSecHandle;

typedef struct {
  uint32_t cbBuffer;
  uint32_t BufferType;
  void *pvBuffer;
} JytSecBuffer;

typedef struct {
  uint32_t ulVersion;
  uint32_t cBuffers;
  JytSecBuffer *pBuffers;
} JytSecBufferDesc;

typedef struct {
  uint32_t dwVersion;
  uint32_t cCreds;
  void *paCred;
  void *hRootStore;
  uint32_t cMappers;
  void *aphMappers;
  uint32_t cSupportedAlgs;
  void *palgSupportedAlgs;
  uint32_t grbitEnabledProtocols;
  uint32_t dwMinimumCipherStrength;
  uint32_t dwMaximumCipherStrength;
  uint32_t dwSessionLifespan;
  uint32_t dwFlags;
  uint32_t dwCredFormat;
} JytSchannelCred;

typedef struct {
  uint32_t cbHeader;
  uint32_t cbTrailer;
  uint32_t cbMaximumMessage;
  uint32_t cBuffers;
  uint32_t cbBlockSize;
} JytSecPkgStreamSizes;

typedef struct {
  int32_t ai_flags;
  int32_t ai_family;
  int32_t ai_socktype;
  int32_t ai_protocol;
  size_t ai_addrlen;
  char *ai_canonname;
  void *ai_addr;
  void *ai_next;
} JytWinAddrInfoA;

typedef int32_t (JYT_WIN_API *JytAcquireCredsAFn)(
    const char *, const char *, uint32_t, void *, void *, void *, void *, JytSecHandle *, uint64_t *);
typedef int32_t (JYT_WIN_API *JytInitSecCtxAFn)(
    JytSecHandle *, JytSecHandle *, const char *, uint32_t, uint32_t, uint32_t,
    JytSecBufferDesc *, uint32_t, JytSecHandle *, JytSecBufferDesc *, uint32_t *, uint64_t *);
typedef int32_t (JYT_WIN_API *JytQueryCtxAttrsAFn)(JytSecHandle *, uint32_t, void *);
typedef int32_t (JYT_WIN_API *JytEncryptMsgFn)(JytSecHandle *, uint32_t, JytSecBufferDesc *, uint32_t);
typedef int32_t (JYT_WIN_API *JytDecryptMsgFn)(JytSecHandle *, JytSecBufferDesc *, uint32_t, uint32_t *);
typedef int32_t (JYT_WIN_API *JytApplyControlTokenFn)(JytSecHandle *, JytSecBufferDesc *);
typedef int32_t (JYT_WIN_API *JytDeleteSecCtxFn)(JytSecHandle *);
typedef int32_t (JYT_WIN_API *JytFreeCredHandleFn)(JytSecHandle *);
typedef int32_t (JYT_WIN_API *JytFreeCtxBufFn)(void *);

JYT_WIN_DLLIMPORT JytWinHandle JYT_WIN_API LoadLibraryA(const char *name);
JYT_WIN_DLLIMPORT void *JYT_WIN_API GetProcAddress(JytWinHandle module, const char *name);
JYT_WIN_DLLIMPORT int JYT_WIN_API FreeLibrary(JytWinHandle module);
JYT_WIN_DLLIMPORT JytWinHandle JYT_WIN_API GetProcessHeap(void);
JYT_WIN_DLLIMPORT void *JYT_WIN_API HeapAlloc(JytWinHandle heap, uint32_t flags, size_t bytes);
JYT_WIN_DLLIMPORT int JYT_WIN_API HeapFree(JytWinHandle heap, uint32_t flags, void *mem);

JYT_WIN_DLLIMPORT int JYT_WIN_API WSAStartup(unsigned short version, void *data);
JYT_WIN_DLLIMPORT int JYT_WIN_API WSACleanup(void);
JYT_WIN_DLLIMPORT int JYT_WIN_API getaddrinfo(const char *node, const char *service, const JytWinAddrInfoA *hints, JytWinAddrInfoA **res);
JYT_WIN_DLLIMPORT void JYT_WIN_API freeaddrinfo(JytWinAddrInfoA *res);
JYT_WIN_DLLIMPORT int JYT_WIN_API recv(JytWinSocket s, char *buf, int len, int flags);
JYT_WIN_DLLIMPORT int JYT_WIN_API send(JytWinSocket s, const char *buf, int len, int flags);

typedef struct {
  JytWinHandle secur32;
  JytAcquireCredsAFn acquire_creds;
  JytInitSecCtxAFn init_ctx;
  JytQueryCtxAttrsAFn query_attrs;
  JytEncryptMsgFn encrypt_msg;
  JytDecryptMsgFn decrypt_msg;
  JytApplyControlTokenFn apply_ctrl;
  JytDeleteSecCtxFn delete_ctx;
  JytFreeCredHandleFn free_creds;
  JytFreeCtxBufFn free_buf;
  JytWinSocket sock;
  JytSecHandle cred;
  JytSecHandle ctxt;
  int has_cred;
  int has_ctxt;
  int wsa_started;
  char target_name[256];
  JytSecPkgStreamSizes sizes;
  unsigned char *enc_buf;
  size_t enc_cap;
  size_t enc_len;
  unsigned char *dec_buf;
  size_t dec_cap;
  size_t dec_pos;
  size_t dec_len;
  int eof;
} JytWinSchannelSession;

static void jyt_sch_zero(void *dst, size_t n) {
  unsigned char *p = (unsigned char *)dst;
  for (size_t i = 0; i < n; i++) p[i] = 0;
}

static void jyt_sch_copy(void *dst, const void *src, size_t n) {
  unsigned char *d = (unsigned char *)dst;
  const unsigned char *s = (const unsigned char *)src;
  for (size_t i = 0; i < n; i++) d[i] = s[i];
}

static void jyt_sch_set_err(char *error, size_t error_len, const char *msg) {
  if (!error || error_len == 0) return;
  size_t i = 0;
  while (msg && msg[i] != '\0' && i + 1 < error_len) {
    error[i] = msg[i];
    i++;
  }
  error[i] = '\0';
}

static void jyt_sch_format_port(long port, char *buf, size_t cap) {
  if (cap < 2) return;
  char rev[16];
  size_t n = 0;
  long v = port;
  if (v <= 0) {
    buf[0] = '0';
    buf[1] = '\0';
    return;
  }
  while (v > 0 && n < sizeof(rev)) {
    rev[n++] = (char)('0' + (v % 10));
    v /= 10;
  }
  size_t out = 0;
  while (n > 0 && out + 1 < cap) {
    buf[out++] = rev[--n];
  }
  buf[out] = '\0';
}

static int jyt_sch_send_all(JytWinSocket sock, const unsigned char *data, size_t len) {
  size_t sent = 0;
  while (sent < len) {
    int chunk = (len - sent) > 65536U ? 65536 : (int)(len - sent);
    int n = send(sock, (const char *)(data + sent), chunk, 0);
    if (n <= 0) return 0;
    sent += (size_t)n;
  }
  return 1;
}

static int jyt_sch_load_sspi(JytWinSchannelSession *s, char *error, size_t error_len) {
  s->secur32 = LoadLibraryA("secur32.dll");
  if (!s->secur32) {
    jyt_sch_set_err(error, error_len, "Windows Schannel failed to load secur32.dll");
    return 0;
  }
  s->acquire_creds = (JytAcquireCredsAFn)GetProcAddress(s->secur32, "AcquireCredentialsHandleA");
  s->init_ctx = (JytInitSecCtxAFn)GetProcAddress(s->secur32, "InitializeSecurityContextA");
  s->query_attrs = (JytQueryCtxAttrsAFn)GetProcAddress(s->secur32, "QueryContextAttributesA");
  s->encrypt_msg = (JytEncryptMsgFn)GetProcAddress(s->secur32, "EncryptMessage");
  s->decrypt_msg = (JytDecryptMsgFn)GetProcAddress(s->secur32, "DecryptMessage");
  s->apply_ctrl = (JytApplyControlTokenFn)GetProcAddress(s->secur32, "ApplyControlToken");
  s->delete_ctx = (JytDeleteSecCtxFn)GetProcAddress(s->secur32, "DeleteSecurityContext");
  s->free_creds = (JytFreeCredHandleFn)GetProcAddress(s->secur32, "FreeCredentialsHandle");
  s->free_buf = (JytFreeCtxBufFn)GetProcAddress(s->secur32, "FreeContextBuffer");
  if (!s->acquire_creds || !s->init_ctx || !s->query_attrs || !s->encrypt_msg ||
      !s->decrypt_msg || !s->delete_ctx || !s->free_creds || !s->free_buf) {
    jyt_sch_set_err(error, error_len, "Windows Schannel missing required SSPI symbols in secur32.dll");
    return 0;
  }
  return 1;
}

const char *jyt_runtime_platform_tls_provider_name(void) {
  return "windows-schannel";
}

void jyt_runtime_platform_tls_release(void *ctx) {
  JytWinSchannelSession *s = (JytWinSchannelSession *)ctx;
  if (!s) return;
  if (s->has_ctxt && s->apply_ctrl && s->sock != JYT_WIN_INVALID_SOCKET) {
    uint32_t shut = JYT_SCHANNEL_SHUTDOWN;
    JytSecBuffer sb;
    sb.cbBuffer = (uint32_t)sizeof(shut);
    sb.BufferType = JYT_SECBUFFER_TOKEN;
    sb.pvBuffer = &shut;
    JytSecBufferDesc desc;
    desc.ulVersion = JYT_SECBUFFER_VERSION;
    desc.cBuffers = 1U;
    desc.pBuffers = &sb;
    (void)s->apply_ctrl(&s->ctxt, &desc);
  }
  if (s->has_ctxt && s->delete_ctx) (void)s->delete_ctx(&s->ctxt);
  if (s->has_cred && s->free_creds) (void)s->free_creds(&s->cred);
  if (s->sock != JYT_WIN_INVALID_SOCKET) (void)jyt_win_socket_close(s->sock);
  if (s->secur32) (void)FreeLibrary(s->secur32);
  int wsa_started = s->wsa_started;
  JytWinHandle heap = GetProcessHeap();
  if (s->enc_buf) (void)HeapFree(heap, 0U, s->enc_buf);
  if (s->dec_buf) (void)HeapFree(heap, 0U, s->dec_buf);
  (void)HeapFree(heap, 0U, s);
  if (wsa_started) (void)WSACleanup();
}

static int jyt_sch_drive_handshake(
    JytWinSchannelSession *s,
    uint32_t req_flags,
    int32_t initial_sc,
    char *error,
    size_t error_len) {
  int32_t sc = initial_sc;
  uint32_t out_flags = 0U;
  uint64_t expiry = 0ULL;
  JytSecBuffer out_buf;
  JytSecBufferDesc out_desc;
  out_desc.ulVersion = JYT_SECBUFFER_VERSION;
  out_desc.cBuffers = 1U;
  out_desc.pBuffers = &out_buf;

  while (sc == JYT_SEC_I_CONTINUE_NEEDED || sc == JYT_SEC_E_INCOMPLETE_MESSAGE) {
    if (s->enc_len == 0U || sc == JYT_SEC_E_INCOMPLETE_MESSAGE) {
      if (s->enc_len >= s->enc_cap) {
        jyt_sch_set_err(error, error_len, "Windows Schannel handshake buffer overflow");
        return 0;
      }
      int n = recv(s->sock, (char *)(s->enc_buf + s->enc_len), (int)(s->enc_cap - s->enc_len), 0);
      if (n <= 0) {
        jyt_sch_set_err(error, error_len, "Windows Schannel connection closed during handshake");
        return 0;
      }
      s->enc_len += (size_t)n;
    }
    JytSecBuffer in_bufs[2];
    jyt_sch_zero(in_bufs, sizeof(in_bufs));
    in_bufs[0].pvBuffer = s->enc_buf;
    in_bufs[0].cbBuffer = (uint32_t)s->enc_len;
    in_bufs[0].BufferType = JYT_SECBUFFER_TOKEN;
    in_bufs[1].BufferType = JYT_SECBUFFER_EMPTY;
    JytSecBufferDesc in_desc;
    in_desc.ulVersion = JYT_SECBUFFER_VERSION;
    in_desc.cBuffers = 2U;
    in_desc.pBuffers = in_bufs;

    jyt_sch_zero(&out_buf, sizeof(out_buf));
    out_buf.BufferType = JYT_SECBUFFER_TOKEN;
    out_desc.cBuffers = 1U;
    out_desc.pBuffers = &out_buf;

    sc = s->init_ctx(&s->cred, &s->ctxt, s->target_name, req_flags, 0U, JYT_SECURITY_NATIVE_DREP,
                     &in_desc, 0U, NULL, &out_desc, &out_flags, &expiry);
    if (sc == JYT_SEC_E_INCOMPLETE_MESSAGE) continue;
    if (out_buf.cbBuffer > 0U && out_buf.pvBuffer) {
      int sent_ok = jyt_sch_send_all(s->sock, (const unsigned char *)out_buf.pvBuffer, out_buf.cbBuffer);
      (void)s->free_buf(out_buf.pvBuffer);
      if (!sent_ok) {
        jyt_sch_set_err(error, error_len, "Windows Schannel failed sending handshake token");
        return 0;
      }
    }
    if (in_bufs[1].BufferType == JYT_SECBUFFER_EXTRA && in_bufs[1].cbBuffer > 0U) {
      size_t extra = in_bufs[1].cbBuffer;
      if (extra <= s->enc_len) {
        jyt_sch_copy(s->enc_buf, s->enc_buf + (s->enc_len - extra), extra);
        s->enc_len = extra;
      } else {
        s->enc_len = 0U;
      }
    } else {
      s->enc_len = 0U;
    }
    if (sc != JYT_SEC_E_OK && sc != JYT_SEC_I_CONTINUE_NEEDED) {
      jyt_sch_set_err(error, error_len, "Windows Schannel certificate verification or handshake failed");
      return 0;
    }
  }
  if (s->query_attrs(&s->ctxt, JYT_SECPKG_ATTR_STREAM_SIZES, &s->sizes) != JYT_SEC_E_OK) {
    jyt_sch_set_err(error, error_len, "Windows Schannel QueryContextAttributesA(STREAM_SIZES) failed");
    return 0;
  }
  return 1;
}

void *jyt_runtime_platform_tls_connect(
    const char *host,
    long port,
    const char *sni,
    const char *ca_file,
    const char *ca_der_file,
    char *error,
    size_t error_len) {
  if ((ca_file && *ca_file) || (ca_der_file && *ca_der_file)) {
    jyt_sch_set_err(error, error_len, "Windows Schannel custom CA file override requires Windows certificate store import");
    return NULL;
  }
  if (!host || !*host || port <= 0 || port > 65535) {
    jyt_sch_set_err(error, error_len, "Windows Schannel invalid host or port");
    return NULL;
  }
  unsigned char wsa_data[512];
  jyt_sch_zero(wsa_data, sizeof(wsa_data));
  if (WSAStartup(0x0202U, wsa_data) != 0) {
    jyt_sch_set_err(error, error_len, "Windows Schannel WSAStartup failed");
    return NULL;
  }

  JytWinHandle heap = GetProcessHeap();
  JytWinSchannelSession *s = (JytWinSchannelSession *)HeapAlloc(heap, JYT_HEAP_ZERO_MEMORY, sizeof(JytWinSchannelSession));
  if (!s) {
    (void)WSACleanup();
    jyt_sch_set_err(error, error_len, "Windows Schannel out of memory");
    return NULL;
  }
  s->wsa_started = 1;
  s->sock = JYT_WIN_INVALID_SOCKET;
  s->enc_cap = 32768U;
  s->dec_cap = 32768U;
  s->enc_buf = (unsigned char *)HeapAlloc(heap, JYT_HEAP_ZERO_MEMORY, s->enc_cap);
  s->dec_buf = (unsigned char *)HeapAlloc(heap, JYT_HEAP_ZERO_MEMORY, s->dec_cap);
  if (!s->enc_buf || !s->dec_buf || !jyt_sch_load_sspi(s, error, error_len)) {
    jyt_runtime_platform_tls_release(s);
    return NULL;
  }

  /* Resolve and connect TCP socket */
  char port_buf[16];
  jyt_sch_format_port(port, port_buf, sizeof(port_buf));
  JytWinAddrInfoA hints;
  jyt_sch_zero(&hints, sizeof(hints));
  hints.ai_family = 0;
  hints.ai_socktype = JYT_SOCK_STREAM;
  hints.ai_protocol = JYT_IPPROTO_TCP;
  JytWinAddrInfoA *addrs = NULL;
  if (getaddrinfo(host, port_buf, &hints, &addrs) != 0 || !addrs) {
    jyt_sch_set_err(error, error_len, "Windows Schannel DNS lookup failed");
    jyt_runtime_platform_tls_release(s);
    return NULL;
  }
  for (JytWinAddrInfoA *cur = addrs; cur != NULL; cur = (JytWinAddrInfoA *)cur->ai_next) {
    JytWinSocket fd = jyt_win_socket_open(cur->ai_family, cur->ai_socktype, cur->ai_protocol, 0UL);
    if (fd == JYT_WIN_INVALID_SOCKET) continue;
    if (jyt_win_socket_connect(fd, cur->ai_addr, (int)cur->ai_addrlen) == 0) {
      s->sock = fd;
      break;
    }
    (void)jyt_win_socket_close(fd);
  }
  freeaddrinfo(addrs);
  if (s->sock == JYT_WIN_INVALID_SOCKET) {
    jyt_sch_set_err(error, error_len, "Windows Schannel TCP connect failed");
    jyt_runtime_platform_tls_release(s);
    return NULL;
  }

  /* Acquire Schannel outbound TLS 1.2/1.3 credentials */
  JytSchannelCred cred_cfg;
  jyt_sch_zero(&cred_cfg, sizeof(cred_cfg));
  cred_cfg.dwVersion = JYT_SCHANNEL_CRED_VERSION;
  cred_cfg.grbitEnabledProtocols = JYT_SP_PROT_TLS1_2_CLIENT | JYT_SP_PROT_TLS1_3_CLIENT;
  cred_cfg.dwFlags = JYT_SCH_CRED_NO_DEFAULT_CREDS | JYT_SCH_CRED_AUTO_CRED_VALIDATION | JYT_SCH_CRED_REVOCATION_CHECK_CHAIN;
  uint64_t expiry = 0ULL;
  if (s->acquire_creds(NULL, "Microsoft Unified Security Protocol Provider", JYT_SECPKG_CRED_OUTBOUND,
                       NULL, &cred_cfg, NULL, NULL, &s->cred, &expiry) != JYT_SEC_E_OK) {
    jyt_sch_set_err(error, error_len, "Windows Schannel AcquireCredentialsHandleA failed");
    jyt_runtime_platform_tls_release(s);
    return NULL;
  }
  s->has_cred = 1;

  const char *target_name = (sni && *sni) ? sni : host;
  jyt_sch_set_err(s->target_name, sizeof(s->target_name), target_name);
  uint32_t req_flags = JYT_ISC_REQ_SEQUENCE_DETECT | JYT_ISC_REQ_REPLAY_DETECT |
                       JYT_ISC_REQ_CONFIDENTIALITY | JYT_ISC_REQ_ALLOCATE_MEMORY | JYT_ISC_REQ_STREAM;
  uint32_t out_flags = 0U;

  JytSecBuffer out_buf;
  jyt_sch_zero(&out_buf, sizeof(out_buf));
  out_buf.BufferType = JYT_SECBUFFER_TOKEN;
  JytSecBufferDesc out_desc;
  out_desc.ulVersion = JYT_SECBUFFER_VERSION;
  out_desc.cBuffers = 1U;
  out_desc.pBuffers = &out_buf;

  int32_t sc = s->init_ctx(&s->cred, NULL, s->target_name, req_flags, 0U, JYT_SECURITY_NATIVE_DREP,
                           NULL, 0U, &s->ctxt, &out_desc, &out_flags, &expiry);
  if (sc != JYT_SEC_I_CONTINUE_NEEDED && sc != JYT_SEC_E_OK) {
    jyt_sch_set_err(error, error_len, "Windows Schannel initial handshake step failed");
    jyt_runtime_platform_tls_release(s);
    return NULL;
  }
  s->has_ctxt = 1;
  if (out_buf.cbBuffer > 0U && out_buf.pvBuffer) {
    int sent_ok = jyt_sch_send_all(s->sock, (const unsigned char *)out_buf.pvBuffer, out_buf.cbBuffer);
    (void)s->free_buf(out_buf.pvBuffer);
    if (!sent_ok) {
      jyt_sch_set_err(error, error_len, "Windows Schannel failed sending ClientHello");
      jyt_runtime_platform_tls_release(s);
      return NULL;
    }
  }

  /* Handshake loop */
  if (!jyt_sch_drive_handshake(s, req_flags, sc, error, error_len)) {
    jyt_runtime_platform_tls_release(s);
    return NULL;
  }
  return s;
}

int jyt_runtime_platform_tls_pending(void *ctx) {
  JytWinSchannelSession *s = (JytWinSchannelSession *)ctx;
  if (!s) return 0;
  return (int)(s->dec_len - s->dec_pos);
}

long jyt_runtime_platform_tls_read(void *ctx, unsigned char *buffer, size_t length) {
  JytWinSchannelSession *s = (JytWinSchannelSession *)ctx;
  if (!s || !buffer || length == 0U) return 0L;
  if (s->dec_pos < s->dec_len) {
    size_t avail = s->dec_len - s->dec_pos;
    size_t take = avail < length ? avail : length;
    jyt_sch_copy(buffer, s->dec_buf + s->dec_pos, take);
    s->dec_pos += take;
    if (s->dec_pos == s->dec_len) {
      s->dec_pos = 0U;
      s->dec_len = 0U;
    }
    return (long)take;
  }
  if (s->eof) return 0L;

  for (;;) {
    if (s->enc_len > 0U) {
      JytSecBuffer bufs[4];
      jyt_sch_zero(bufs, sizeof(bufs));
      bufs[0].pvBuffer = s->enc_buf;
      bufs[0].cbBuffer = (uint32_t)s->enc_len;
      bufs[0].BufferType = JYT_SECBUFFER_DATA;
      bufs[1].BufferType = JYT_SECBUFFER_EMPTY;
      bufs[2].BufferType = JYT_SECBUFFER_EMPTY;
      bufs[3].BufferType = JYT_SECBUFFER_EMPTY;
      JytSecBufferDesc desc;
      desc.ulVersion = JYT_SECBUFFER_VERSION;
      desc.cBuffers = 4U;
      desc.pBuffers = bufs;
      int32_t sc = s->decrypt_msg(&s->ctxt, &desc, 0U, NULL);
      if (sc == JYT_SEC_E_OK || sc == JYT_SEC_I_CONTEXT_EXPIRED || sc == JYT_SEC_I_RENEGOTIATE) {
        JytSecBuffer *data_b = NULL;
        JytSecBuffer *extra_b = NULL;
        for (int i = 1; i < 4; i++) {
          if (bufs[i].BufferType == JYT_SECBUFFER_DATA && !data_b) data_b = &bufs[i];
          if (bufs[i].BufferType == JYT_SECBUFFER_EXTRA && !extra_b) extra_b = &bufs[i];
        }
        size_t out_n = 0U;
        if (data_b && data_b->cbBuffer > 0U && data_b->pvBuffer) {
          size_t dlen = data_b->cbBuffer;
          if (dlen > s->dec_cap) {
            JytWinHandle heap = GetProcessHeap();
            unsigned char *grown = (unsigned char *)HeapAlloc(heap, JYT_HEAP_ZERO_MEMORY, dlen);
            if (!grown) return -1L;
            if (s->dec_buf) (void)HeapFree(heap, 0U, s->dec_buf);
            s->dec_buf = grown;
            s->dec_cap = dlen;
          }
          jyt_sch_copy(s->dec_buf, data_b->pvBuffer, dlen);
          s->dec_pos = 0U;
          s->dec_len = dlen;
          out_n = dlen;
        }
        if (extra_b && extra_b->cbBuffer > 0U && extra_b->pvBuffer) {
          size_t ex = extra_b->cbBuffer;
          jyt_sch_copy(s->enc_buf, extra_b->pvBuffer, ex);
          s->enc_len = ex;
        } else {
          s->enc_len = 0U;
        }
        if (sc == JYT_SEC_I_RENEGOTIATE) {
          uint32_t req_flags = JYT_ISC_REQ_SEQUENCE_DETECT | JYT_ISC_REQ_REPLAY_DETECT |
                               JYT_ISC_REQ_CONFIDENTIALITY | JYT_ISC_REQ_ALLOCATE_MEMORY | JYT_ISC_REQ_STREAM;
          if (!jyt_sch_drive_handshake(s, req_flags, JYT_SEC_I_CONTINUE_NEEDED, NULL, 0U)) {
            return -1L;
          }
        }
        if (sc == JYT_SEC_I_CONTEXT_EXPIRED) s->eof = 1;
        if (out_n > 0U) return jyt_runtime_platform_tls_read(ctx, buffer, length);
        if (s->eof) return 0L;
        continue;
      }
      if (sc != JYT_SEC_E_INCOMPLETE_MESSAGE) return -1L;
    }
    if (s->enc_len >= s->enc_cap) return -1L;
    int n = recv(s->sock, (char *)(s->enc_buf + s->enc_len), (int)(s->enc_cap - s->enc_len), 0);
    if (n == 0) {
      s->eof = 1;
      return 0L;
    }
    if (n < 0) return -1L;
    s->enc_len += (size_t)n;
  }
}

long jyt_runtime_platform_tls_write(void *ctx, const unsigned char *buffer, size_t length) {
  JytWinSchannelSession *s = (JytWinSchannelSession *)ctx;
  if (!s || !buffer || length == 0U) return 0L;
  size_t max_msg = s->sizes.cbMaximumMessage > 0U ? (size_t)s->sizes.cbMaximumMessage : 16384U;
  size_t total_written = 0U;
  JytWinHandle heap = GetProcessHeap();
  size_t frame_cap = (size_t)s->sizes.cbHeader + max_msg + (size_t)s->sizes.cbTrailer;
  unsigned char *frame = (unsigned char *)HeapAlloc(heap, 0U, frame_cap);
  if (!frame) return -1L;

  while (total_written < length) {
    size_t chunk = (length - total_written) < max_msg ? (length - total_written) : max_msg;
    jyt_sch_copy(frame + s->sizes.cbHeader, buffer + total_written, chunk);
    JytSecBuffer bufs[4];
    jyt_sch_zero(bufs, sizeof(bufs));
    bufs[0].pvBuffer = frame;
    bufs[0].cbBuffer = s->sizes.cbHeader;
    bufs[0].BufferType = JYT_SECBUFFER_STREAM_HEADER;
    bufs[1].pvBuffer = frame + s->sizes.cbHeader;
    bufs[1].cbBuffer = (uint32_t)chunk;
    bufs[1].BufferType = JYT_SECBUFFER_DATA;
    bufs[2].pvBuffer = frame + s->sizes.cbHeader + chunk;
    bufs[2].cbBuffer = s->sizes.cbTrailer;
    bufs[2].BufferType = JYT_SECBUFFER_STREAM_TRAILER;
    bufs[3].BufferType = JYT_SECBUFFER_EMPTY;
    JytSecBufferDesc desc;
    desc.ulVersion = JYT_SECBUFFER_VERSION;
    desc.cBuffers = 4U;
    desc.pBuffers = bufs;
    if (s->encrypt_msg(&s->ctxt, 0U, &desc, 0U) != JYT_SEC_E_OK) {
      (void)HeapFree(heap, 0U, frame);
      return -1L;
    }
    size_t send_len = (size_t)bufs[0].cbBuffer + (size_t)bufs[1].cbBuffer + (size_t)bufs[2].cbBuffer;
    if (!jyt_sch_send_all(s->sock, frame, send_len)) {
      (void)HeapFree(heap, 0U, frame);
      return -1L;
    }
    total_written += chunk;
  }
  (void)HeapFree(heap, 0U, frame);
  return (long)total_written;
}
