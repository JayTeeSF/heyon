// SPDX-License-Identifier: Apache-2.0
#if !defined(_WIN32)
#error "jyt_windows_http.c must be compiled for a Windows target"
#endif

#include "jyt_windows_http.h"

#define JYT_WIN_HTTP_DEFAULT_PROXY 0UL
#define JYT_WIN_HTTP_FLAG_ASYNC 0x10000000UL
#define JYT_WIN_HTTP_FLAG_SECURE 0x00800000UL
#define JYT_WIN_HTTP_QUERY_STATUS_CODE 19UL
#define JYT_WIN_HTTP_QUERY_FLAG_NUMBER 0x20000000UL
#define JYT_WIN_HTTP_OPTION_CONTEXT_VALUE 45UL
#define JYT_WIN_HTTP_OPTION_DECOMPRESSION 118UL
#define JYT_WIN_HTTP_DECOMPRESSION_GZIP 0x00000001UL
#define JYT_WIN_HTTP_DECOMPRESSION_DEFLATE 0x00000002UL

#ifndef JYT_WIN_NULL
#define JYT_WIN_NULL ((void *)0)
#endif

typedef JytWinHandle (JYT_WIN_CALL *JytWinHttpOpenFn)(const JytWinUtf16 *, JytWinDword, const JytWinUtf16 *, const JytWinUtf16 *, JytWinDword);
typedef int (JYT_WIN_CALL *JytWinHttpSetTimeoutsFn)(JytWinHandle, int, int, int, int);
typedef JytWinHandle (JYT_WIN_CALL *JytWinHttpConnectFn)(JytWinHandle, const JytWinUtf16 *, unsigned short, JytWinDword);
typedef JytWinHandle (JYT_WIN_CALL *JytWinHttpOpenRequestFn)(JytWinHandle, const JytWinUtf16 *, const JytWinUtf16 *, const JytWinUtf16 *, const JytWinUtf16 *, const JytWinUtf16 *const *, JytWinDword);
typedef int (JYT_WIN_CALL *JytWinHttpSendRequestFn)(JytWinHandle, const JytWinUtf16 *, JytWinDword, void *, JytWinDword, JytWinDword, JytWinSize);
typedef int (JYT_WIN_CALL *JytWinHttpReceiveResponseFn)(JytWinHandle, void *);
typedef int (JYT_WIN_CALL *JytWinHttpQueryHeadersFn)(JytWinHandle, JytWinDword, const JytWinUtf16 *, void *, JytWinDword *, JytWinDword *);
typedef int (JYT_WIN_CALL *JytWinHttpReadDataFn)(JytWinHandle, void *, JytWinDword, JytWinDword *);
typedef int (JYT_WIN_CALL *JytWinHttpSetOptionFn)(JytWinHandle, JytWinDword, void *, JytWinDword);
typedef JytWinHttpStatusCallback (JYT_WIN_CALL *JytWinHttpSetStatusCallbackFn)(JytWinHandle, JytWinHttpStatusCallback, JytWinDword, JytWinSize);
typedef int (JYT_WIN_CALL *JytWinHttpCloseHandleFn)(JytWinHandle);

typedef struct {
  JytWinHttpOpenFn open;
  JytWinHttpSetTimeoutsFn set_timeouts;
  JytWinHttpConnectFn connect;
  JytWinHttpOpenRequestFn open_request;
  JytWinHttpSendRequestFn send_request;
  JytWinHttpReceiveResponseFn receive_response;
  JytWinHttpQueryHeadersFn query_headers;
  JytWinHttpReadDataFn read_data;
  JytWinHttpSetOptionFn set_option;
  JytWinHttpSetStatusCallbackFn set_status_callback;
  JytWinHttpCloseHandleFn close_handle;
} JytWinHttpApi;

static JytWinHttpApi jyt_win_http_api;

static void jyt_win_http_zero(void *target, JytWinSize count) {
  unsigned char *bytes = (unsigned char *)target;
  JytWinSize index = 0;
  while (index < count) {
    bytes[index] = 0;
    index += 1;
  }
}

static int jyt_win_http_load(JytWinHttpRuntime *runtime) {
  static const JytWinUtf16 library_name[] = {
    'w','i','n','h','t','t','p','.','d','l','l',0
  };
  runtime->library = jyt_win_library_open(library_name);
  if (!runtime->library) return 0;
#define JYT_WIN_HTTP_SYMBOL(field, type, name) \
  do { \
    jyt_win_http_api.field = (type)jyt_win_library_symbol(runtime->library, name); \
    if (!jyt_win_http_api.field) return 0; \
  } while (0)
  JYT_WIN_HTTP_SYMBOL(open, JytWinHttpOpenFn, "WinHttpOpen");
  JYT_WIN_HTTP_SYMBOL(set_timeouts, JytWinHttpSetTimeoutsFn, "WinHttpSetTimeouts");
  JYT_WIN_HTTP_SYMBOL(connect, JytWinHttpConnectFn, "WinHttpConnect");
  JYT_WIN_HTTP_SYMBOL(open_request, JytWinHttpOpenRequestFn, "WinHttpOpenRequest");
  JYT_WIN_HTTP_SYMBOL(send_request, JytWinHttpSendRequestFn, "WinHttpSendRequest");
  JYT_WIN_HTTP_SYMBOL(receive_response, JytWinHttpReceiveResponseFn, "WinHttpReceiveResponse");
  JYT_WIN_HTTP_SYMBOL(query_headers, JytWinHttpQueryHeadersFn, "WinHttpQueryHeaders");
  JYT_WIN_HTTP_SYMBOL(read_data, JytWinHttpReadDataFn, "WinHttpReadData");
  JYT_WIN_HTTP_SYMBOL(set_option, JytWinHttpSetOptionFn, "WinHttpSetOption");
  JYT_WIN_HTTP_SYMBOL(set_status_callback, JytWinHttpSetStatusCallbackFn, "WinHttpSetStatusCallback");
  JYT_WIN_HTTP_SYMBOL(close_handle, JytWinHttpCloseHandleFn, "WinHttpCloseHandle");
#undef JYT_WIN_HTTP_SYMBOL
  return 1;
}

int jyt_win_http_start(JytWinHttpRuntime *runtime, const JytWinUtf16 *user_agent, int async_mode) {
  JytWinDword flags = async_mode ? JYT_WIN_HTTP_FLAG_ASYNC : 0UL;
  if (!runtime || !user_agent) return 0;
  jyt_win_http_zero(runtime, (JytWinSize)sizeof(*runtime));
  jyt_win_http_zero(&jyt_win_http_api, (JytWinSize)sizeof(jyt_win_http_api));
  if (!jyt_win_http_load(runtime)) {
    jyt_win_http_stop(runtime);
    return 0;
  }
  runtime->session = jyt_win_http_api.open(user_agent, JYT_WIN_HTTP_DEFAULT_PROXY, (const JytWinUtf16 *)0, (const JytWinUtf16 *)0, flags);
  if (!runtime->session) {
    jyt_win_http_stop(runtime);
    return 0;
  }
  runtime->async_mode = async_mode ? 1 : 0;
  runtime->started = 1;
  return 1;
}

void jyt_win_http_stop(JytWinHttpRuntime *runtime) {
  if (!runtime) return;
  if (runtime->session && jyt_win_http_api.close_handle) jyt_win_http_api.close_handle(runtime->session);
  if (runtime->library) jyt_win_library_close(runtime->library);
  jyt_win_http_zero(runtime, (JytWinSize)sizeof(*runtime));
  jyt_win_http_zero(&jyt_win_http_api, (JytWinSize)sizeof(jyt_win_http_api));
}

int jyt_win_http_set_timeouts(JytWinHttpRuntime *runtime, int resolve_ms, int connect_ms, int send_ms, int receive_ms) {
  if (!runtime || !runtime->session || !jyt_win_http_api.set_timeouts) return 0;
  return jyt_win_http_api.set_timeouts(runtime->session, resolve_ms, connect_ms, send_ms, receive_ms);
}

int jyt_win_http_open(JytWinHttpRuntime *runtime, const JytWinUtf16 *host, unsigned short port, const JytWinUtf16 *method, const JytWinUtf16 *path, int secure, JytWinHttpRequest *request) {
  JytWinDword flags = secure ? JYT_WIN_HTTP_FLAG_SECURE : 0UL;
  JytWinDword decompression = JYT_WIN_HTTP_DECOMPRESSION_GZIP | JYT_WIN_HTTP_DECOMPRESSION_DEFLATE;
  if (!runtime || !runtime->session || !host || !method || !path || !request) return 0;
  jyt_win_http_zero(request, (JytWinSize)sizeof(*request));
  request->runtime = runtime;
  request->connection = jyt_win_http_api.connect(runtime->session, host, port, 0UL);
  if (!request->connection) return 0;
  request->request = jyt_win_http_api.open_request(request->connection, method, path, (const JytWinUtf16 *)0, (const JytWinUtf16 *)0, (const JytWinUtf16 *const *)0, flags);
  if (!request->request) {
    jyt_win_http_close(request);
    return 0;
  }
  request->secure = secure ? 1 : 0;
  /* System trust validation remains enabled: no certificate-ignore flags exist. */
  jyt_win_http_api.set_option(request->request, JYT_WIN_HTTP_OPTION_DECOMPRESSION, &decompression, (JytWinDword)sizeof(decompression));
  return 1;
}

int jyt_win_http_set_callback(JytWinHttpRequest *request, JytWinHttpStatusCallback callback, JytWinDword notification_flags, JytWinSize context) {
  if (!request || !request->request || !callback) return 0;
  if (!jyt_win_http_api.set_option(request->request, JYT_WIN_HTTP_OPTION_CONTEXT_VALUE, &context, (JytWinDword)sizeof(context))) return 0;
  return jyt_win_http_api.set_status_callback(request->request, callback, notification_flags, 0UL) != (JytWinHttpStatusCallback)(-1LL);
}

int jyt_win_http_send(JytWinHttpRequest *request, const JytWinUtf16 *headers, JytWinDword headers_length, const void *body, JytWinDword body_length) {
  if (!request || !request->request) return 0;
  return jyt_win_http_api.send_request(request->request, headers, headers_length, (void *)body, body_length, body_length, 0UL);
}

int jyt_win_http_receive(JytWinHttpRequest *request) {
  if (!request || !request->request) return 0;
  return jyt_win_http_api.receive_response(request->request, JYT_WIN_NULL);
}

int jyt_win_http_status(JytWinHttpRequest *request, JytWinDword *status_code) {
  JytWinDword length = (JytWinDword)sizeof(*status_code);
  JytWinDword index = 0UL;
  if (!request || !request->request || !status_code) return 0;
  return jyt_win_http_api.query_headers(request->request, JYT_WIN_HTTP_QUERY_STATUS_CODE | JYT_WIN_HTTP_QUERY_FLAG_NUMBER, (const JytWinUtf16 *)0, status_code, &length, &index);
}

int jyt_win_http_read(JytWinHttpRequest *request, void *buffer, JytWinDword capacity, JytWinDword *read_count) {
  if (!request || !request->request || !buffer || !read_count) return 0;
  return jyt_win_http_api.read_data(request->request, buffer, capacity, read_count);
}

void jyt_win_http_cancel(JytWinHttpRequest *request) {
  if (!request || !request->request) return;
  jyt_win_http_api.close_handle(request->request);
  request->request = (JytWinHandle)0;
}

void jyt_win_http_close(JytWinHttpRequest *request) {
  if (!request) return;
  if (request->request && jyt_win_http_api.close_handle) jyt_win_http_api.close_handle(request->request);
  if (request->connection && jyt_win_http_api.close_handle) jyt_win_http_api.close_handle(request->connection);
  jyt_win_http_zero(request, (JytWinSize)sizeof(*request));
}
