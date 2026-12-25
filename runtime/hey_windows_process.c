// SPDX-License-Identifier: Apache-2.0
#if !defined(_WIN32)
#error "hey_windows_process.c must be compiled for a Windows target"
#endif

#include "hey_windows_process.h"

#define HEY_WIN_DLLIMPORT __declspec(dllimport)
#define HEY_WIN_API __stdcall
#define HEY_WIN_HANDLE_FLAG_INHERIT 0x00000001UL
#define HEY_WIN_STARTF_USESTDHANDLES 0x00000100UL
#define HEY_WIN_CREATE_UNICODE_ENVIRONMENT 0x00000400UL

#ifndef HEY_WIN_NULL
#define HEY_WIN_NULL ((void *)0)
#endif

typedef struct {
  HeyWinDword length;
  void *security_descriptor;
  int inherit_handle;
} HeyWinSecurityAttributes;

typedef struct {
  HeyWinDword cb;
  HeyWinUtf16 *reserved;
  HeyWinUtf16 *desktop;
  HeyWinUtf16 *title;
  HeyWinDword x;
  HeyWinDword y;
  HeyWinDword x_size;
  HeyWinDword y_size;
  HeyWinDword x_count_chars;
  HeyWinDword y_count_chars;
  HeyWinDword fill_attribute;
  HeyWinDword flags;
  unsigned short show_window;
  unsigned short reserved_bytes;
  unsigned char *reserved2;
  HeyWinHandle stdin_handle;
  HeyWinHandle stdout_handle;
  HeyWinHandle stderr_handle;
} HeyWinStartupInfo;

typedef struct {
  HeyWinHandle process;
  HeyWinHandle thread;
  HeyWinDword process_id;
  HeyWinDword thread_id;
} HeyWinNativeProcessInfo;

HEY_WIN_DLLIMPORT HeyWinDword HEY_WIN_API GetLastError(void);
HEY_WIN_DLLIMPORT int HEY_WIN_API CreatePipe(HeyWinHandle *read_handle, HeyWinHandle *write_handle, HeyWinSecurityAttributes *attributes, HeyWinDword size);
HEY_WIN_DLLIMPORT int HEY_WIN_API SetHandleInformation(HeyWinHandle handle, HeyWinDword mask, HeyWinDword flags);
HEY_WIN_DLLIMPORT int HEY_WIN_API CreateProcessW(const HeyWinUtf16 *application, HeyWinUtf16 *command_line, void *process_attributes, void *thread_attributes, int inherit_handles, HeyWinDword creation_flags, void *environment, const HeyWinUtf16 *cwd, HeyWinStartupInfo *startup, HeyWinNativeProcessInfo *process_info);
HEY_WIN_DLLIMPORT HeyWinDword HEY_WIN_API WaitForSingleObject(HeyWinHandle handle, HeyWinDword timeout_ms);
HEY_WIN_DLLIMPORT int HEY_WIN_API GetExitCodeProcess(HeyWinHandle process, HeyWinDword *exit_code);
HEY_WIN_DLLIMPORT int HEY_WIN_API TerminateProcess(HeyWinHandle process, HeyWinDword exit_code);
HEY_WIN_DLLIMPORT int HEY_WIN_API CloseHandle(HeyWinHandle handle);
HEY_WIN_DLLIMPORT HeyWinHandle HEY_WIN_API LoadLibraryW(const HeyWinUtf16 *path);
HEY_WIN_DLLIMPORT void *HEY_WIN_API GetProcAddress(HeyWinHandle library, const char *name);
HEY_WIN_DLLIMPORT int HEY_WIN_API FreeLibrary(HeyWinHandle library);

static void hey_win_zero(void *target, HeyWinSize size) {
  unsigned char *bytes = (unsigned char *)target;
  HeyWinSize index = 0;
  while (index < size) {
    bytes[index] = 0;
    index += 1;
  }
}

HeyWinDword hey_win_last_error(void) {
  return GetLastError();
}

int hey_win_pipe_create(HeyWinHandle *read_handle, HeyWinHandle *write_handle, int inheritable) {
  HeyWinSecurityAttributes attributes;
  hey_win_zero(&attributes, (HeyWinSize)sizeof(attributes));
  attributes.length = (HeyWinDword)sizeof(attributes);
  attributes.inherit_handle = inheritable ? 1 : 0;
  return CreatePipe(read_handle, write_handle, &attributes, 0);
}

int hey_win_handle_set_inheritable(HeyWinHandle handle, int inheritable) {
  return SetHandleInformation(handle, HEY_WIN_HANDLE_FLAG_INHERIT, inheritable ? HEY_WIN_HANDLE_FLAG_INHERIT : 0);
}

int hey_win_process_start(HeyWinUtf16 *command_line, const HeyWinUtf16 *cwd, HeyWinHandle stdin_handle, HeyWinHandle stdout_handle, HeyWinHandle stderr_handle, int inherit_handles, HeyWinProcess *process) {
  HeyWinStartupInfo startup;
  HeyWinNativeProcessInfo native_process;
  if (!command_line || !process) return 0;
  hey_win_zero(&startup, (HeyWinSize)sizeof(startup));
  hey_win_zero(&native_process, (HeyWinSize)sizeof(native_process));
  startup.cb = (HeyWinDword)sizeof(startup);
  startup.flags = HEY_WIN_STARTF_USESTDHANDLES;
  startup.stdin_handle = stdin_handle;
  startup.stdout_handle = stdout_handle;
  startup.stderr_handle = stderr_handle;
  if (!CreateProcessW((const HeyWinUtf16 *)0, command_line, HEY_WIN_NULL, HEY_WIN_NULL, inherit_handles ? 1 : 0, HEY_WIN_CREATE_UNICODE_ENVIRONMENT, HEY_WIN_NULL, cwd, &startup, &native_process)) {
    return 0;
  }
  process->process = native_process.process;
  process->thread = native_process.thread;
  process->process_id = native_process.process_id;
  process->thread_id = native_process.thread_id;
  return 1;
}

HeyWinDword hey_win_process_wait(HeyWinProcess *process, HeyWinDword timeout_ms) {
  if (!process || !process->process) return 0xffffffffUL;
  return WaitForSingleObject(process->process, timeout_ms);
}

int hey_win_process_exit_code(HeyWinProcess *process, HeyWinDword *exit_code) {
  if (!process || !process->process || !exit_code) return 0;
  return GetExitCodeProcess(process->process, exit_code);
}

int hey_win_process_terminate(HeyWinProcess *process, HeyWinDword exit_code) {
  if (!process || !process->process) return 0;
  return TerminateProcess(process->process, exit_code);
}

void hey_win_process_close(HeyWinProcess *process) {
  if (!process) return;
  if (process->thread) CloseHandle(process->thread);
  if (process->process) CloseHandle(process->process);
  hey_win_zero(process, (HeyWinSize)sizeof(*process));
}

HeyWinHandle hey_win_library_open(const HeyWinUtf16 *path) {
  if (!path) return (HeyWinHandle)0;
  return LoadLibraryW(path);
}

void *hey_win_library_symbol(HeyWinHandle library, const char *name) {
  if (!library || !name) return (void *)0;
  return GetProcAddress(library, name);
}

int hey_win_library_close(HeyWinHandle library) {
  if (!library) return 1;
  return FreeLibrary(library);
}
