// SPDX-License-Identifier: Apache-2.0
#ifndef HEY_WINDOWS_HTTP_H
#define HEY_WINDOWS_HTTP_H

#include "hey_windows_process.h"

typedef void (HEY_WIN_CALL *HeyWinHttpStatusCallback)(HeyWinHandle request, HeyWinSize context, HeyWinDword status, void *status_info, HeyWinDword status_info_length);

typedef struct {
  HeyWinHandle library;
  HeyWinHandle session;
  int async_mode;
  int started;
} HeyWinHttpRuntime;

typedef struct {
  HeyWinHttpRuntime *runtime;
  HeyWinHandle connection;
  HeyWinHandle request;
  int secure;
} HeyWinHttpRequest;

HEY_WIN_EXPORT int hey_win_http_start(HeyWinHttpRuntime *runtime, const HeyWinUtf16 *user_agent, int async_mode);
HEY_WIN_EXPORT void hey_win_http_stop(HeyWinHttpRuntime *runtime);
HEY_WIN_EXPORT int hey_win_http_set_timeouts(HeyWinHttpRuntime *runtime, int resolve_ms, int connect_ms, int send_ms, int receive_ms);
HEY_WIN_EXPORT int hey_win_http_open(HeyWinHttpRuntime *runtime, const HeyWinUtf16 *host, unsigned short port, const HeyWinUtf16 *method, const HeyWinUtf16 *path, int secure, HeyWinHttpRequest *request);
HEY_WIN_EXPORT int hey_win_http_set_callback(HeyWinHttpRequest *request, HeyWinHttpStatusCallback callback, HeyWinDword notification_flags, HeyWinSize context);
HEY_WIN_EXPORT int hey_win_http_send(HeyWinHttpRequest *request, const HeyWinUtf16 *headers, HeyWinDword headers_length, const void *body, HeyWinDword body_length);
HEY_WIN_EXPORT int hey_win_http_receive(HeyWinHttpRequest *request);
HEY_WIN_EXPORT int hey_win_http_status(HeyWinHttpRequest *request, HeyWinDword *status_code);
HEY_WIN_EXPORT int hey_win_http_read(HeyWinHttpRequest *request, void *buffer, HeyWinDword capacity, HeyWinDword *read_count);
HEY_WIN_EXPORT void hey_win_http_cancel(HeyWinHttpRequest *request);
HEY_WIN_EXPORT void hey_win_http_close(HeyWinHttpRequest *request);

#endif
