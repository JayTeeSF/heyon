// SPDX-License-Identifier: Apache-2.0
#ifndef JYT_WINDOWS_IOCP_H
#define JYT_WINDOWS_IOCP_H

#include "jyt_windows_platform.h"

typedef unsigned long long JytWinSocket;

typedef struct {
  JytWinSize internal;
  JytWinSize internal_high;
  union {
    struct {
      JytWinDword offset;
      JytWinDword offset_high;
    } position;
    void *pointer;
  } value;
  JytWinHandle event;
} JytWinOverlapped;

typedef struct {
  JytWinDword length;
  char *buffer;
} JytWinWsaBuffer;

typedef struct {
  JytWinHandle completion_port;
  int winsock_started;
} JytWinRuntimeLifecycle;

typedef struct {
  JytWinDword bytes;
  JytWinSize key;
  JytWinOverlapped *overlapped;
  JytWinDword error;
  int completed;
} JytWinCompletion;

#define JYT_WIN_INVALID_SOCKET ((JytWinSocket)(~0ULL))

JYT_WIN_EXPORT int jyt_win_runtime_start(JytWinRuntimeLifecycle *runtime, JytWinDword concurrency);
JYT_WIN_EXPORT void jyt_win_runtime_stop(JytWinRuntimeLifecycle *runtime);
JYT_WIN_EXPORT int jyt_win_iocp_associate(JytWinRuntimeLifecycle *runtime, JytWinHandle handle, JytWinSize key);
JYT_WIN_EXPORT int jyt_win_iocp_post(JytWinRuntimeLifecycle *runtime, JytWinDword bytes, JytWinSize key, JytWinOverlapped *overlapped);
JYT_WIN_EXPORT JytWinCompletion jyt_win_iocp_wait(JytWinRuntimeLifecycle *runtime, JytWinDword timeout_ms);
JYT_WIN_EXPORT int jyt_win_cancel_io(JytWinHandle handle, JytWinOverlapped *overlapped);

JYT_WIN_EXPORT JytWinSocket jyt_win_socket_open(int family, int type, int protocol, JytWinDword flags);
JYT_WIN_EXPORT int jyt_win_socket_bind(JytWinSocket socket_value, const void *address, int address_length);
JYT_WIN_EXPORT int jyt_win_socket_listen(JytWinSocket socket_value, int backlog);
JYT_WIN_EXPORT JytWinSocket jyt_win_socket_accept(JytWinSocket socket_value, void *address, int *address_length);
JYT_WIN_EXPORT int jyt_win_socket_connect(JytWinSocket socket_value, const void *address, int address_length);
JYT_WIN_EXPORT int jyt_win_socket_nonblocking(JytWinSocket socket_value, int enabled);
JYT_WIN_EXPORT int jyt_win_socket_recv(JytWinSocket socket_value, JytWinWsaBuffer *buffers, JytWinDword buffer_count, JytWinDword *bytes, JytWinDword *flags, JytWinOverlapped *overlapped);
JYT_WIN_EXPORT int jyt_win_socket_send(JytWinSocket socket_value, JytWinWsaBuffer *buffers, JytWinDword buffer_count, JytWinDword *bytes, JytWinDword flags, JytWinOverlapped *overlapped);
JYT_WIN_EXPORT int jyt_win_socket_close(JytWinSocket socket_value);
JYT_WIN_EXPORT int jyt_win_socket_last_error(void);

#endif
