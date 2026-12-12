// SPDX-License-Identifier: Apache-2.0
#if !defined(_WIN32)
#error "jyt_windows_iocp.c must be compiled for a Windows target"
#endif

#include "jyt_windows_iocp.h"

#define JYT_WIN_DLLIMPORT __declspec(dllimport)
#define JYT_WIN_API __stdcall
#define JYT_WIN_SOCKET_FLAG_OVERLAPPED 0x00000001UL
#define JYT_WIN_FIONBIO 0x8004667eUL
#define JYT_WIN_SOCKET_ERROR (-1)
#define JYT_WIN_WAIT_TIMEOUT_ERROR 258UL

JYT_WIN_DLLIMPORT int JYT_WIN_API WSAStartup(unsigned short version, void *data);
JYT_WIN_DLLIMPORT int JYT_WIN_API WSACleanup(void);
JYT_WIN_DLLIMPORT int JYT_WIN_API WSAGetLastError(void);
JYT_WIN_DLLIMPORT JytWinSocket JYT_WIN_API WSASocketW(int family, int type, int protocol, void *protocol_info, JytWinDword group, JytWinDword flags);
JYT_WIN_DLLIMPORT int JYT_WIN_API bind(JytWinSocket socket_value, const void *address, int address_length);
JYT_WIN_DLLIMPORT int JYT_WIN_API listen(JytWinSocket socket_value, int backlog);
JYT_WIN_DLLIMPORT JytWinSocket JYT_WIN_API accept(JytWinSocket socket_value, void *address, int *address_length);
JYT_WIN_DLLIMPORT int JYT_WIN_API connect(JytWinSocket socket_value, const void *address, int address_length);
JYT_WIN_DLLIMPORT int JYT_WIN_API ioctlsocket(JytWinSocket socket_value, JytWinDword command, unsigned long *argument);
JYT_WIN_DLLIMPORT int JYT_WIN_API WSARecv(JytWinSocket socket_value, JytWinWsaBuffer *buffers, JytWinDword buffer_count, JytWinDword *bytes, JytWinDword *flags, JytWinOverlapped *overlapped, void *completion_routine);
JYT_WIN_DLLIMPORT int JYT_WIN_API WSASend(JytWinSocket socket_value, JytWinWsaBuffer *buffers, JytWinDword buffer_count, JytWinDword *bytes, JytWinDword flags, JytWinOverlapped *overlapped, void *completion_routine);
JYT_WIN_DLLIMPORT int JYT_WIN_API closesocket(JytWinSocket socket_value);

JYT_WIN_DLLIMPORT JytWinHandle JYT_WIN_API CreateIoCompletionPort(JytWinHandle file_handle, JytWinHandle existing_port, JytWinSize completion_key, JytWinDword concurrency);
JYT_WIN_DLLIMPORT int JYT_WIN_API GetQueuedCompletionStatus(JytWinHandle port, JytWinDword *bytes, JytWinSize *completion_key, JytWinOverlapped **overlapped, JytWinDword timeout_ms);
JYT_WIN_DLLIMPORT int JYT_WIN_API PostQueuedCompletionStatus(JytWinHandle port, JytWinDword bytes, JytWinSize completion_key, JytWinOverlapped *overlapped);
JYT_WIN_DLLIMPORT int JYT_WIN_API CancelIoEx(JytWinHandle handle, JytWinOverlapped *overlapped);
JYT_WIN_DLLIMPORT int JYT_WIN_API CloseHandle(JytWinHandle handle);
JYT_WIN_DLLIMPORT JytWinDword JYT_WIN_API GetLastError(void);

static void jyt_win_zero_bytes(void *target, JytWinSize count) {
  unsigned char *bytes = (unsigned char *)target;
  JytWinSize index = 0;
  while (index < count) {
    bytes[index] = 0;
    index += 1;
  }
}

int jyt_win_runtime_start(JytWinRuntimeLifecycle *runtime, JytWinDword concurrency) {
  unsigned char winsock_data[512];
  if (!runtime) return 0;
  jyt_win_zero_bytes(runtime, (JytWinSize)sizeof(*runtime));
  jyt_win_zero_bytes(winsock_data, (JytWinSize)sizeof(winsock_data));
  if (WSAStartup(0x0202U, winsock_data) != 0) return 0;
  runtime->winsock_started = 1;
  runtime->completion_port = CreateIoCompletionPort(JYT_WIN_INVALID_HANDLE, (JytWinHandle)0, 0, concurrency);
  if (!runtime->completion_port) {
    WSACleanup();
    runtime->winsock_started = 0;
    return 0;
  }
  return 1;
}

void jyt_win_runtime_stop(JytWinRuntimeLifecycle *runtime) {
  if (!runtime) return;
  if (runtime->completion_port) CloseHandle(runtime->completion_port);
  if (runtime->winsock_started) WSACleanup();
  jyt_win_zero_bytes(runtime, (JytWinSize)sizeof(*runtime));
}

int jyt_win_iocp_associate(JytWinRuntimeLifecycle *runtime, JytWinHandle handle, JytWinSize key) {
  if (!runtime || !runtime->completion_port || !handle) return 0;
  return CreateIoCompletionPort(handle, runtime->completion_port, key, 0) == runtime->completion_port;
}

int jyt_win_iocp_post(JytWinRuntimeLifecycle *runtime, JytWinDword bytes, JytWinSize key, JytWinOverlapped *overlapped) {
  if (!runtime || !runtime->completion_port) return 0;
  return PostQueuedCompletionStatus(runtime->completion_port, bytes, key, overlapped);
}

JytWinCompletion jyt_win_iocp_wait(JytWinRuntimeLifecycle *runtime, JytWinDword timeout_ms) {
  JytWinCompletion completion;
  int ok;
  jyt_win_zero_bytes(&completion, (JytWinSize)sizeof(completion));
  if (!runtime || !runtime->completion_port) {
    completion.error = 6UL;
    return completion;
  }
  ok = GetQueuedCompletionStatus(runtime->completion_port, &completion.bytes, &completion.key, &completion.overlapped, timeout_ms);
  if (ok) {
    completion.completed = 1;
    return completion;
  }
  completion.error = GetLastError();
  if (completion.overlapped) completion.completed = 1;
  if (completion.error == JYT_WIN_WAIT_TIMEOUT_ERROR) completion.completed = 0;
  return completion;
}

int jyt_win_cancel_io(JytWinHandle handle, JytWinOverlapped *overlapped) {
  if (!handle) return 0;
  return CancelIoEx(handle, overlapped);
}

JytWinSocket jyt_win_socket_open(int family, int type, int protocol, JytWinDword flags) {
  return WSASocketW(family, type, protocol, (void *)0, 0, flags | JYT_WIN_SOCKET_FLAG_OVERLAPPED);
}

int jyt_win_socket_bind(JytWinSocket socket_value, const void *address, int address_length) {
  return bind(socket_value, address, address_length);
}

int jyt_win_socket_listen(JytWinSocket socket_value, int backlog) {
  return listen(socket_value, backlog);
}

JytWinSocket jyt_win_socket_accept(JytWinSocket socket_value, void *address, int *address_length) {
  return accept(socket_value, address, address_length);
}

int jyt_win_socket_connect(JytWinSocket socket_value, const void *address, int address_length) {
  return connect(socket_value, address, address_length);
}

int jyt_win_socket_nonblocking(JytWinSocket socket_value, int enabled) {
  unsigned long value = enabled ? 1UL : 0UL;
  return ioctlsocket(socket_value, JYT_WIN_FIONBIO, &value);
}

int jyt_win_socket_recv(JytWinSocket socket_value, JytWinWsaBuffer *buffers, JytWinDword buffer_count, JytWinDword *bytes, JytWinDword *flags, JytWinOverlapped *overlapped) {
  return WSARecv(socket_value, buffers, buffer_count, bytes, flags, overlapped, (void *)0);
}

int jyt_win_socket_send(JytWinSocket socket_value, JytWinWsaBuffer *buffers, JytWinDword buffer_count, JytWinDword *bytes, JytWinDword flags, JytWinOverlapped *overlapped) {
  return WSASend(socket_value, buffers, buffer_count, bytes, flags, overlapped, (void *)0);
}

int jyt_win_socket_close(JytWinSocket socket_value) {
  if (socket_value == JYT_WIN_INVALID_SOCKET) return 0;
  return closesocket(socket_value) != JYT_WIN_SOCKET_ERROR;
}

int jyt_win_socket_last_error(void) {
  return WSAGetLastError();
}
