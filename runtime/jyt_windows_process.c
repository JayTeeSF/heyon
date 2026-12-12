// SPDX-License-Identifier: Apache-2.0
#if !defined(_WIN32)
#error "jyt_windows_process.c must be compiled for a Windows target"
#endif

#include "jyt_windows_process.h"

#define JYT_WIN_DLLIMPORT __declspec(dllimport)
#define JYT_WIN_API __stdcall
#define JYT_WIN_HANDLE_FLAG_INHERIT 0x00000001UL
#define JYT_WIN_STARTF_USESTDHANDLES 0x00000100UL
#define JYT_WIN_CREATE_UNICODE_ENVIRONMENT 0x00000400UL

#ifndef JYT_WIN_NULL
#define JYT_WIN_NULL ((void *)0)
#endif

typedef struct {
  JytWinDword length;
  void *security_descriptor;
  int inherit_handle;
} JytWinSecurityAttributes;

typedef struct {
  JytWinDword cb;
  JytWinUtf16 *reserved;
  JytWinUtf16 *desktop;
  JytWinUtf16 *title;
  JytWinDword x;
  JytWinDword y;
  JytWinDword x_size;
  JytWinDword y_size;
  JytWinDword x_count_chars;
  JytWinDword y_count_chars;
  JytWinDword fill_attribute;
  JytWinDword flags;
  unsigned short show_window;
  unsigned short reserved_bytes;
  unsigned char *reserved2;
  JytWinHandle stdin_handle;
  JytWinHandle stdout_handle;
  JytWinHandle stderr_handle;
} JytWinStartupInfo;

typedef struct {
  JytWinHandle process;
  JytWinHandle thread;
  JytWinDword process_id;
  JytWinDword thread_id;
} JytWinNativeProcessInfo;

JYT_WIN_DLLIMPORT JytWinDword JYT_WIN_API GetLastError(void);
JYT_WIN_DLLIMPORT int JYT_WIN_API CreatePipe(JytWinHandle *read_handle, JytWinHandle *write_handle, JytWinSecurityAttributes *attributes, JytWinDword size);
JYT_WIN_DLLIMPORT int JYT_WIN_API SetHandleInformation(JytWinHandle handle, JytWinDword mask, JytWinDword flags);
JYT_WIN_DLLIMPORT int JYT_WIN_API CreateProcessW(const JytWinUtf16 *application, JytWinUtf16 *command_line, void *process_attributes, void *thread_attributes, int inherit_handles, JytWinDword creation_flags, void *environment, const JytWinUtf16 *cwd, JytWinStartupInfo *startup, JytWinNativeProcessInfo *process_info);
JYT_WIN_DLLIMPORT JytWinDword JYT_WIN_API WaitForSingleObject(JytWinHandle handle, JytWinDword timeout_ms);
JYT_WIN_DLLIMPORT int JYT_WIN_API GetExitCodeProcess(JytWinHandle process, JytWinDword *exit_code);
JYT_WIN_DLLIMPORT int JYT_WIN_API TerminateProcess(JytWinHandle process, JytWinDword exit_code);
JYT_WIN_DLLIMPORT int JYT_WIN_API CloseHandle(JytWinHandle handle);
JYT_WIN_DLLIMPORT JytWinHandle JYT_WIN_API LoadLibraryW(const JytWinUtf16 *path);
JYT_WIN_DLLIMPORT void *JYT_WIN_API GetProcAddress(JytWinHandle library, const char *name);
JYT_WIN_DLLIMPORT int JYT_WIN_API FreeLibrary(JytWinHandle library);

static void jyt_win_zero(void *target, JytWinSize size) {
  unsigned char *bytes = (unsigned char *)target;
  JytWinSize index = 0;
  while (index < size) {
    bytes[index] = 0;
    index += 1;
  }
}

JytWinDword jyt_win_last_error(void) {
  return GetLastError();
}

int jyt_win_pipe_create(JytWinHandle *read_handle, JytWinHandle *write_handle, int inheritable) {
  JytWinSecurityAttributes attributes;
  jyt_win_zero(&attributes, (JytWinSize)sizeof(attributes));
  attributes.length = (JytWinDword)sizeof(attributes);
  attributes.inherit_handle = inheritable ? 1 : 0;
  return CreatePipe(read_handle, write_handle, &attributes, 0);
}

int jyt_win_handle_set_inheritable(JytWinHandle handle, int inheritable) {
  return SetHandleInformation(handle, JYT_WIN_HANDLE_FLAG_INHERIT, inheritable ? JYT_WIN_HANDLE_FLAG_INHERIT : 0);
}

int jyt_win_process_start(JytWinUtf16 *command_line, const JytWinUtf16 *cwd, JytWinHandle stdin_handle, JytWinHandle stdout_handle, JytWinHandle stderr_handle, int inherit_handles, JytWinProcess *process) {
  JytWinStartupInfo startup;
  JytWinNativeProcessInfo native_process;
  if (!command_line || !process) return 0;
  jyt_win_zero(&startup, (JytWinSize)sizeof(startup));
  jyt_win_zero(&native_process, (JytWinSize)sizeof(native_process));
  startup.cb = (JytWinDword)sizeof(startup);
  startup.flags = JYT_WIN_STARTF_USESTDHANDLES;
  startup.stdin_handle = stdin_handle;
  startup.stdout_handle = stdout_handle;
  startup.stderr_handle = stderr_handle;
  if (!CreateProcessW((const JytWinUtf16 *)0, command_line, JYT_WIN_NULL, JYT_WIN_NULL, inherit_handles ? 1 : 0, JYT_WIN_CREATE_UNICODE_ENVIRONMENT, JYT_WIN_NULL, cwd, &startup, &native_process)) {
    return 0;
  }
  process->process = native_process.process;
  process->thread = native_process.thread;
  process->process_id = native_process.process_id;
  process->thread_id = native_process.thread_id;
  return 1;
}

JytWinDword jyt_win_process_wait(JytWinProcess *process, JytWinDword timeout_ms) {
  if (!process || !process->process) return 0xffffffffUL;
  return WaitForSingleObject(process->process, timeout_ms);
}

int jyt_win_process_exit_code(JytWinProcess *process, JytWinDword *exit_code) {
  if (!process || !process->process || !exit_code) return 0;
  return GetExitCodeProcess(process->process, exit_code);
}

int jyt_win_process_terminate(JytWinProcess *process, JytWinDword exit_code) {
  if (!process || !process->process) return 0;
  return TerminateProcess(process->process, exit_code);
}

void jyt_win_process_close(JytWinProcess *process) {
  if (!process) return;
  if (process->thread) CloseHandle(process->thread);
  if (process->process) CloseHandle(process->process);
  jyt_win_zero(process, (JytWinSize)sizeof(*process));
}

JytWinHandle jyt_win_library_open(const JytWinUtf16 *path) {
  if (!path) return (JytWinHandle)0;
  return LoadLibraryW(path);
}

void *jyt_win_library_symbol(JytWinHandle library, const char *name) {
  if (!library || !name) return (void *)0;
  return GetProcAddress(library, name);
}

int jyt_win_library_close(JytWinHandle library) {
  if (!library) return 1;
  return FreeLibrary(library);
}
