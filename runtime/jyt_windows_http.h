// SPDX-License-Identifier: Apache-2.0
#ifndef JYT_WINDOWS_HTTP_H
#define JYT_WINDOWS_HTTP_H

#include "jyt_windows_process.h"

typedef void (JYT_WIN_CALL *JytWinHttpStatusCallback)(JytWinHandle request, JytWinSize context, JytWinDword status, void *status_info, JytWinDword status_info_length);

typedef struct {
  JytWinHandle library;
  JytWinHandle session;
  int async_mode;
  int started;
} JytWinHttpRuntime;

typedef struct {
  JytWinHttpRuntime *runtime;
  JytWinHandle connection;
  JytWinHandle request;
  int secure;
} JytWinHttpRequest;

JYT_WIN_EXPORT int jyt_win_http_start(JytWinHttpRuntime *runtime, const JytWinUtf16 *user_agent, int async_mode);
JYT_WIN_EXPORT void jyt_win_http_stop(JytWinHttpRuntime *runtime);
JYT_WIN_EXPORT int jyt_win_http_set_timeouts(JytWinHttpRuntime *runtime, int resolve_ms, int connect_ms, int send_ms, int receive_ms);
JYT_WIN_EXPORT int jyt_win_http_open(JytWinHttpRuntime *runtime, const JytWinUtf16 *host, unsigned short port, const JytWinUtf16 *method, const JytWinUtf16 *path, int secure, JytWinHttpRequest *request);
JYT_WIN_EXPORT int jyt_win_http_set_callback(JytWinHttpRequest *request, JytWinHttpStatusCallback callback, JytWinDword notification_flags, JytWinSize context);
JYT_WIN_EXPORT int jyt_win_http_send(JytWinHttpRequest *request, const JytWinUtf16 *headers, JytWinDword headers_length, const void *body, JytWinDword body_length);
JYT_WIN_EXPORT int jyt_win_http_receive(JytWinHttpRequest *request);
JYT_WIN_EXPORT int jyt_win_http_status(JytWinHttpRequest *request, JytWinDword *status_code);
JYT_WIN_EXPORT int jyt_win_http_read(JytWinHttpRequest *request, void *buffer, JytWinDword capacity, JytWinDword *read_count);
JYT_WIN_EXPORT void jyt_win_http_cancel(JytWinHttpRequest *request);
JYT_WIN_EXPORT void jyt_win_http_close(JytWinHttpRequest *request);

#endif
