// SPDX-License-Identifier: Apache-2.0
#ifndef HEY_WINDOWS_IOCP_H
#define HEY_WINDOWS_IOCP_H

#include "hey_windows_platform.h"

typedef unsigned long long HeyWinSocket;

typedef struct {
  HeyWinSize internal;
  HeyWinSize internal_high;
  union {
    struct {
      HeyWinDword offset;
      HeyWinDword offset_high;
    } position;
    void *pointer;
  } value;
  HeyWinHandle event;
} HeyWinOverlapped;

typedef struct {
  HeyWinDword length;
  char *buffer;
} HeyWinWsaBuffer;

typedef struct {
  HeyWinHandle completion_port;
  int winsock_started;
} HeyWinRuntimeLifecycle;

typedef struct {
  HeyWinDword bytes;
  HeyWinSize key;
  HeyWinOverlapped *overlapped;
  HeyWinDword error;
  int completed;
} HeyWinCompletion;

#define HEY_WIN_INVALID_SOCKET ((HeyWinSocket)(~0ULL))

HEY_WIN_EXPORT int hey_win_runtime_start(HeyWinRuntimeLifecycle *runtime, HeyWinDword concurrency);
HEY_WIN_EXPORT void hey_win_runtime_stop(HeyWinRuntimeLifecycle *runtime);
HEY_WIN_EXPORT int hey_win_iocp_associate(HeyWinRuntimeLifecycle *runtime, HeyWinHandle handle, HeyWinSize key);
HEY_WIN_EXPORT int hey_win_iocp_post(HeyWinRuntimeLifecycle *runtime, HeyWinDword bytes, HeyWinSize key, HeyWinOverlapped *overlapped);
HEY_WIN_EXPORT HeyWinCompletion hey_win_iocp_wait(HeyWinRuntimeLifecycle *runtime, HeyWinDword timeout_ms);
HEY_WIN_EXPORT int hey_win_cancel_io(HeyWinHandle handle, HeyWinOverlapped *overlapped);

HEY_WIN_EXPORT HeyWinSocket hey_win_socket_open(int family, int type, int protocol, HeyWinDword flags);
HEY_WIN_EXPORT int hey_win_socket_bind(HeyWinSocket socket_value, const void *address, int address_length);
HEY_WIN_EXPORT int hey_win_socket_listen(HeyWinSocket socket_value, int backlog);
HEY_WIN_EXPORT HeyWinSocket hey_win_socket_accept(HeyWinSocket socket_value, void *address, int *address_length);
HEY_WIN_EXPORT int hey_win_socket_connect(HeyWinSocket socket_value, const void *address, int address_length);
HEY_WIN_EXPORT int hey_win_socket_nonblocking(HeyWinSocket socket_value, int enabled);
HEY_WIN_EXPORT int hey_win_socket_recv(HeyWinSocket socket_value, HeyWinWsaBuffer *buffers, HeyWinDword buffer_count, HeyWinDword *bytes, HeyWinDword *flags, HeyWinOverlapped *overlapped);
HEY_WIN_EXPORT int hey_win_socket_send(HeyWinSocket socket_value, HeyWinWsaBuffer *buffers, HeyWinDword buffer_count, HeyWinDword *bytes, HeyWinDword flags, HeyWinOverlapped *overlapped);
HEY_WIN_EXPORT int hey_win_socket_close(HeyWinSocket socket_value);
HEY_WIN_EXPORT int hey_win_socket_last_error(void);

#endif
