// SPDX-License-Identifier: Apache-2.0
#if !defined(_WIN32)
#error "hey_windows_iocp.c must be compiled for a Windows target"
#endif

#include "hey_windows_iocp.h"

#define HEY_WIN_DLLIMPORT __declspec(dllimport)
#define HEY_WIN_API __stdcall
#define HEY_WIN_SOCKET_FLAG_OVERLAPPED 0x00000001UL
#define HEY_WIN_FIONBIO 0x8004667eUL
#define HEY_WIN_SOCKET_ERROR (-1)
#define HEY_WIN_WAIT_TIMEOUT_ERROR 258UL

HEY_WIN_DLLIMPORT int HEY_WIN_API WSAStartup(unsigned short version, void *data);
HEY_WIN_DLLIMPORT int HEY_WIN_API WSACleanup(void);
HEY_WIN_DLLIMPORT int HEY_WIN_API WSAGetLastError(void);
HEY_WIN_DLLIMPORT HeyWinSocket HEY_WIN_API WSASocketW(int family, int type, int protocol, void *protocol_info, HeyWinDword group, HeyWinDword flags);
HEY_WIN_DLLIMPORT int HEY_WIN_API bind(HeyWinSocket socket_value, const void *address, int address_length);
HEY_WIN_DLLIMPORT int HEY_WIN_API listen(HeyWinSocket socket_value, int backlog);
HEY_WIN_DLLIMPORT HeyWinSocket HEY_WIN_API accept(HeyWinSocket socket_value, void *address, int *address_length);
HEY_WIN_DLLIMPORT int HEY_WIN_API connect(HeyWinSocket socket_value, const void *address, int address_length);
HEY_WIN_DLLIMPORT int HEY_WIN_API ioctlsocket(HeyWinSocket socket_value, HeyWinDword command, unsigned long *argument);
HEY_WIN_DLLIMPORT int HEY_WIN_API WSARecv(HeyWinSocket socket_value, HeyWinWsaBuffer *buffers, HeyWinDword buffer_count, HeyWinDword *bytes, HeyWinDword *flags, HeyWinOverlapped *overlapped, void *completion_routine);
HEY_WIN_DLLIMPORT int HEY_WIN_API WSASend(HeyWinSocket socket_value, HeyWinWsaBuffer *buffers, HeyWinDword buffer_count, HeyWinDword *bytes, HeyWinDword flags, HeyWinOverlapped *overlapped, void *completion_routine);
HEY_WIN_DLLIMPORT int HEY_WIN_API closesocket(HeyWinSocket socket_value);

HEY_WIN_DLLIMPORT HeyWinHandle HEY_WIN_API CreateIoCompletionPort(HeyWinHandle file_handle, HeyWinHandle existing_port, HeyWinSize completion_key, HeyWinDword concurrency);
HEY_WIN_DLLIMPORT int HEY_WIN_API GetQueuedCompletionStatus(HeyWinHandle port, HeyWinDword *bytes, HeyWinSize *completion_key, HeyWinOverlapped **overlapped, HeyWinDword timeout_ms);
HEY_WIN_DLLIMPORT int HEY_WIN_API PostQueuedCompletionStatus(HeyWinHandle port, HeyWinDword bytes, HeyWinSize completion_key, HeyWinOverlapped *overlapped);
HEY_WIN_DLLIMPORT int HEY_WIN_API CancelIoEx(HeyWinHandle handle, HeyWinOverlapped *overlapped);
HEY_WIN_DLLIMPORT int HEY_WIN_API CloseHandle(HeyWinHandle handle);
HEY_WIN_DLLIMPORT HeyWinDword HEY_WIN_API GetLastError(void);

static void hey_win_zero_bytes(void *target, HeyWinSize count) {
  unsigned char *bytes = (unsigned char *)target;
  HeyWinSize index = 0;
  while (index < count) {
    bytes[index] = 0;
    index += 1;
  }
}

int hey_win_runtime_start(HeyWinRuntimeLifecycle *runtime, HeyWinDword concurrency) {
  unsigned char winsock_data[512];
  if (!runtime) return 0;
  hey_win_zero_bytes(runtime, (HeyWinSize)sizeof(*runtime));
  hey_win_zero_bytes(winsock_data, (HeyWinSize)sizeof(winsock_data));
  if (WSAStartup(0x0202U, winsock_data) != 0) return 0;
  runtime->winsock_started = 1;
  runtime->completion_port = CreateIoCompletionPort(HEY_WIN_INVALID_HANDLE, (HeyWinHandle)0, 0, concurrency);
  if (!runtime->completion_port) {
    WSACleanup();
    runtime->winsock_started = 0;
    return 0;
  }
  return 1;
}

void hey_win_runtime_stop(HeyWinRuntimeLifecycle *runtime) {
  if (!runtime) return;
  if (runtime->completion_port) CloseHandle(runtime->completion_port);
  if (runtime->winsock_started) WSACleanup();
  hey_win_zero_bytes(runtime, (HeyWinSize)sizeof(*runtime));
}

int hey_win_iocp_associate(HeyWinRuntimeLifecycle *runtime, HeyWinHandle handle, HeyWinSize key) {
  if (!runtime || !runtime->completion_port || !handle) return 0;
  return CreateIoCompletionPort(handle, runtime->completion_port, key, 0) == runtime->completion_port;
}

int hey_win_iocp_post(HeyWinRuntimeLifecycle *runtime, HeyWinDword bytes, HeyWinSize key, HeyWinOverlapped *overlapped) {
  if (!runtime || !runtime->completion_port) return 0;
  return PostQueuedCompletionStatus(runtime->completion_port, bytes, key, overlapped);
}

HeyWinCompletion hey_win_iocp_wait(HeyWinRuntimeLifecycle *runtime, HeyWinDword timeout_ms) {
  HeyWinCompletion completion;
  int ok;
  hey_win_zero_bytes(&completion, (HeyWinSize)sizeof(completion));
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
  if (completion.error == HEY_WIN_WAIT_TIMEOUT_ERROR) completion.completed = 0;
  return completion;
}

int hey_win_cancel_io(HeyWinHandle handle, HeyWinOverlapped *overlapped) {
  if (!handle) return 0;
  return CancelIoEx(handle, overlapped);
}

HeyWinSocket hey_win_socket_open(int family, int type, int protocol, HeyWinDword flags) {
  return WSASocketW(family, type, protocol, (void *)0, 0, flags | HEY_WIN_SOCKET_FLAG_OVERLAPPED);
}

int hey_win_socket_bind(HeyWinSocket socket_value, const void *address, int address_length) {
  return bind(socket_value, address, address_length);
}

int hey_win_socket_listen(HeyWinSocket socket_value, int backlog) {
  return listen(socket_value, backlog);
}

HeyWinSocket hey_win_socket_accept(HeyWinSocket socket_value, void *address, int *address_length) {
  return accept(socket_value, address, address_length);
}

int hey_win_socket_connect(HeyWinSocket socket_value, const void *address, int address_length) {
  return connect(socket_value, address, address_length);
}

int hey_win_socket_nonblocking(HeyWinSocket socket_value, int enabled) {
  unsigned long value = enabled ? 1UL : 0UL;
  return ioctlsocket(socket_value, HEY_WIN_FIONBIO, &value);
}

int hey_win_socket_recv(HeyWinSocket socket_value, HeyWinWsaBuffer *buffers, HeyWinDword buffer_count, HeyWinDword *bytes, HeyWinDword *flags, HeyWinOverlapped *overlapped) {
  return WSARecv(socket_value, buffers, buffer_count, bytes, flags, overlapped, (void *)0);
}

int hey_win_socket_send(HeyWinSocket socket_value, HeyWinWsaBuffer *buffers, HeyWinDword buffer_count, HeyWinDword *bytes, HeyWinDword flags, HeyWinOverlapped *overlapped) {
  return WSASend(socket_value, buffers, buffer_count, bytes, flags, overlapped, (void *)0);
}

int hey_win_socket_close(HeyWinSocket socket_value) {
  if (socket_value == HEY_WIN_INVALID_SOCKET) return 0;
  return closesocket(socket_value) != HEY_WIN_SOCKET_ERROR;
}

int hey_win_socket_last_error(void) {
  return WSAGetLastError();
}
