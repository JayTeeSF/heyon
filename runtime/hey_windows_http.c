// SPDX-License-Identifier: Apache-2.0
#if !defined(_WIN32)
#error "hey_windows_http.c must be compiled for a Windows target"
#endif

#include "hey_windows_http.h"

#define HEY_WIN_HTTP_DEFAULT_PROXY 0UL
#define HEY_WIN_HTTP_FLAG_ASYNC 0x10000000UL
#define HEY_WIN_HTTP_FLAG_SECURE 0x00800000UL
#define HEY_WIN_HTTP_QUERY_STATUS_CODE 19UL
#define HEY_WIN_HTTP_QUERY_FLAG_NUMBER 0x20000000UL
#define HEY_WIN_HTTP_OPTION_CONTEXT_VALUE 45UL
#define HEY_WIN_HTTP_OPTION_DECOMPRESSION 118UL
#define HEY_WIN_HTTP_DECOMPRESSION_GZIP 0x00000001UL
#define HEY_WIN_HTTP_DECOMPRESSION_DEFLATE 0x00000002UL

#ifndef HEY_WIN_NULL
#define HEY_WIN_NULL ((void *)0)
#endif

typedef HeyWinHandle (HEY_WIN_CALL *HeyWinHttpOpenFn)(const HeyWinUtf16 *, HeyWinDword, const HeyWinUtf16 *, const HeyWinUtf16 *, HeyWinDword);
typedef int (HEY_WIN_CALL *HeyWinHttpSetTimeoutsFn)(HeyWinHandle, int, int, int, int);
typedef HeyWinHandle (HEY_WIN_CALL *HeyWinHttpConnectFn)(HeyWinHandle, const HeyWinUtf16 *, unsigned short, HeyWinDword);
typedef HeyWinHandle (HEY_WIN_CALL *HeyWinHttpOpenRequestFn)(HeyWinHandle, const HeyWinUtf16 *, const HeyWinUtf16 *, const HeyWinUtf16 *, const HeyWinUtf16 *, const HeyWinUtf16 *const *, HeyWinDword);
typedef int (HEY_WIN_CALL *HeyWinHttpSendRequestFn)(HeyWinHandle, const HeyWinUtf16 *, HeyWinDword, void *, HeyWinDword, HeyWinDword, HeyWinSize);
typedef int (HEY_WIN_CALL *HeyWinHttpReceiveResponseFn)(HeyWinHandle, void *);
typedef int (HEY_WIN_CALL *HeyWinHttpQueryHeadersFn)(HeyWinHandle, HeyWinDword, const HeyWinUtf16 *, void *, HeyWinDword *, HeyWinDword *);
typedef int (HEY_WIN_CALL *HeyWinHttpReadDataFn)(HeyWinHandle, void *, HeyWinDword, HeyWinDword *);
typedef int (HEY_WIN_CALL *HeyWinHttpSetOptionFn)(HeyWinHandle, HeyWinDword, void *, HeyWinDword);
typedef HeyWinHttpStatusCallback (HEY_WIN_CALL *HeyWinHttpSetStatusCallbackFn)(HeyWinHandle, HeyWinHttpStatusCallback, HeyWinDword, HeyWinSize);
typedef int (HEY_WIN_CALL *HeyWinHttpCloseHandleFn)(HeyWinHandle);

typedef struct {
  HeyWinHttpOpenFn open;
  HeyWinHttpSetTimeoutsFn set_timeouts;
  HeyWinHttpConnectFn connect;
  HeyWinHttpOpenRequestFn open_request;
  HeyWinHttpSendRequestFn send_request;
  HeyWinHttpReceiveResponseFn receive_response;
  HeyWinHttpQueryHeadersFn query_headers;
  HeyWinHttpReadDataFn read_data;
  HeyWinHttpSetOptionFn set_option;
  HeyWinHttpSetStatusCallbackFn set_status_callback;
  HeyWinHttpCloseHandleFn close_handle;
} HeyWinHttpApi;

static HeyWinHttpApi hey_win_http_api;

static void hey_win_http_zero(void *target, HeyWinSize count) {
  unsigned char *bytes = (unsigned char *)target;
  HeyWinSize index = 0;
  while (index < count) {
    bytes[index] = 0;
    index += 1;
  }
}

static int hey_win_http_load(HeyWinHttpRuntime *runtime) {
  static const HeyWinUtf16 library_name[] = {
    'w','i','n','h','t','t','p','.','d','l','l',0
  };
  runtime->library = hey_win_library_open(library_name);
  if (!runtime->library) return 0;
#define HEY_WIN_HTTP_SYMBOL(field, type, name) \
  do { \
    hey_win_http_api.field = (type)hey_win_library_symbol(runtime->library, name); \
    if (!hey_win_http_api.field) return 0; \
  } while (0)
  HEY_WIN_HTTP_SYMBOL(open, HeyWinHttpOpenFn, "WinHttpOpen");
  HEY_WIN_HTTP_SYMBOL(set_timeouts, HeyWinHttpSetTimeoutsFn, "WinHttpSetTimeouts");
  HEY_WIN_HTTP_SYMBOL(connect, HeyWinHttpConnectFn, "WinHttpConnect");
  HEY_WIN_HTTP_SYMBOL(open_request, HeyWinHttpOpenRequestFn, "WinHttpOpenRequest");
  HEY_WIN_HTTP_SYMBOL(send_request, HeyWinHttpSendRequestFn, "WinHttpSendRequest");
  HEY_WIN_HTTP_SYMBOL(receive_response, HeyWinHttpReceiveResponseFn, "WinHttpReceiveResponse");
  HEY_WIN_HTTP_SYMBOL(query_headers, HeyWinHttpQueryHeadersFn, "WinHttpQueryHeaders");
  HEY_WIN_HTTP_SYMBOL(read_data, HeyWinHttpReadDataFn, "WinHttpReadData");
  HEY_WIN_HTTP_SYMBOL(set_option, HeyWinHttpSetOptionFn, "WinHttpSetOption");
  HEY_WIN_HTTP_SYMBOL(set_status_callback, HeyWinHttpSetStatusCallbackFn, "WinHttpSetStatusCallback");
  HEY_WIN_HTTP_SYMBOL(close_handle, HeyWinHttpCloseHandleFn, "WinHttpCloseHandle");
#undef HEY_WIN_HTTP_SYMBOL
  return 1;
}

int hey_win_http_start(HeyWinHttpRuntime *runtime, const HeyWinUtf16 *user_agent, int async_mode) {
  HeyWinDword flags = async_mode ? HEY_WIN_HTTP_FLAG_ASYNC : 0UL;
  if (!runtime || !user_agent) return 0;
  hey_win_http_zero(runtime, (HeyWinSize)sizeof(*runtime));
  hey_win_http_zero(&hey_win_http_api, (HeyWinSize)sizeof(hey_win_http_api));
  if (!hey_win_http_load(runtime)) {
    hey_win_http_stop(runtime);
    return 0;
  }
  runtime->session = hey_win_http_api.open(user_agent, HEY_WIN_HTTP_DEFAULT_PROXY, (const HeyWinUtf16 *)0, (const HeyWinUtf16 *)0, flags);
  if (!runtime->session) {
    hey_win_http_stop(runtime);
    return 0;
  }
  runtime->async_mode = async_mode ? 1 : 0;
  runtime->started = 1;
  return 1;
}

void hey_win_http_stop(HeyWinHttpRuntime *runtime) {
  if (!runtime) return;
  if (runtime->session && hey_win_http_api.close_handle) hey_win_http_api.close_handle(runtime->session);
  if (runtime->library) hey_win_library_close(runtime->library);
  hey_win_http_zero(runtime, (HeyWinSize)sizeof(*runtime));
  hey_win_http_zero(&hey_win_http_api, (HeyWinSize)sizeof(hey_win_http_api));
}

int hey_win_http_set_timeouts(HeyWinHttpRuntime *runtime, int resolve_ms, int connect_ms, int send_ms, int receive_ms) {
  if (!runtime || !runtime->session || !hey_win_http_api.set_timeouts) return 0;
  return hey_win_http_api.set_timeouts(runtime->session, resolve_ms, connect_ms, send_ms, receive_ms);
}

int hey_win_http_open(HeyWinHttpRuntime *runtime, const HeyWinUtf16 *host, unsigned short port, const HeyWinUtf16 *method, const HeyWinUtf16 *path, int secure, HeyWinHttpRequest *request) {
  HeyWinDword flags = secure ? HEY_WIN_HTTP_FLAG_SECURE : 0UL;
  HeyWinDword decompression = HEY_WIN_HTTP_DECOMPRESSION_GZIP | HEY_WIN_HTTP_DECOMPRESSION_DEFLATE;
  if (!runtime || !runtime->session || !host || !method || !path || !request) return 0;
  hey_win_http_zero(request, (HeyWinSize)sizeof(*request));
  request->runtime = runtime;
  request->connection = hey_win_http_api.connect(runtime->session, host, port, 0UL);
  if (!request->connection) return 0;
  request->request = hey_win_http_api.open_request(request->connection, method, path, (const HeyWinUtf16 *)0, (const HeyWinUtf16 *)0, (const HeyWinUtf16 *const *)0, flags);
  if (!request->request) {
    hey_win_http_close(request);
    return 0;
  }
  request->secure = secure ? 1 : 0;
  /* System trust validation remains enabled: no certificate-ignore flags exist. */
  hey_win_http_api.set_option(request->request, HEY_WIN_HTTP_OPTION_DECOMPRESSION, &decompression, (HeyWinDword)sizeof(decompression));
  return 1;
}

int hey_win_http_set_callback(HeyWinHttpRequest *request, HeyWinHttpStatusCallback callback, HeyWinDword notification_flags, HeyWinSize context) {
  if (!request || !request->request || !callback) return 0;
  if (!hey_win_http_api.set_option(request->request, HEY_WIN_HTTP_OPTION_CONTEXT_VALUE, &context, (HeyWinDword)sizeof(context))) return 0;
  return hey_win_http_api.set_status_callback(request->request, callback, notification_flags, 0UL) != (HeyWinHttpStatusCallback)(-1LL);
}

int hey_win_http_send(HeyWinHttpRequest *request, const HeyWinUtf16 *headers, HeyWinDword headers_length, const void *body, HeyWinDword body_length) {
  if (!request || !request->request) return 0;
  return hey_win_http_api.send_request(request->request, headers, headers_length, (void *)body, body_length, body_length, 0UL);
}

int hey_win_http_receive(HeyWinHttpRequest *request) {
  if (!request || !request->request) return 0;
  return hey_win_http_api.receive_response(request->request, HEY_WIN_NULL);
}

int hey_win_http_status(HeyWinHttpRequest *request, HeyWinDword *status_code) {
  HeyWinDword length = (HeyWinDword)sizeof(*status_code);
  HeyWinDword index = 0UL;
  if (!request || !request->request || !status_code) return 0;
  return hey_win_http_api.query_headers(request->request, HEY_WIN_HTTP_QUERY_STATUS_CODE | HEY_WIN_HTTP_QUERY_FLAG_NUMBER, (const HeyWinUtf16 *)0, status_code, &length, &index);
}

int hey_win_http_read(HeyWinHttpRequest *request, void *buffer, HeyWinDword capacity, HeyWinDword *read_count) {
  if (!request || !request->request || !buffer || !read_count) return 0;
  return hey_win_http_api.read_data(request->request, buffer, capacity, read_count);
}

void hey_win_http_cancel(HeyWinHttpRequest *request) {
  if (!request || !request->request) return;
  hey_win_http_api.close_handle(request->request);
  request->request = (HeyWinHandle)0;
}

void hey_win_http_close(HeyWinHttpRequest *request) {
  if (!request) return;
  if (request->request && hey_win_http_api.close_handle) hey_win_http_api.close_handle(request->request);
  if (request->connection && hey_win_http_api.close_handle) hey_win_http_api.close_handle(request->connection);
  hey_win_http_zero(request, (HeyWinSize)sizeof(*request));
}
