// SPDX-License-Identifier: Apache-2.0
#if !defined(_WIN32)
#error "jyt_windows_platform.c must be compiled for a Windows target"
#endif

#include "jyt_windows_platform.h"

#define JYT_WIN_DLLIMPORT __declspec(dllimport)
#define JYT_WIN_API __stdcall
#define JYT_WIN_UTF8_CODE_PAGE 65001UL
#define JYT_WIN_MB_ERR_INVALID_CHARS 0x00000008UL
#define JYT_WIN_FILE_SHARE_READ 0x00000001UL
#define JYT_WIN_FILE_SHARE_WRITE 0x00000002UL
#define JYT_WIN_FILE_SHARE_DELETE 0x00000004UL
#define JYT_WIN_MEMORY_COMMIT 0x00001000UL
#define JYT_WIN_MEMORY_RESERVE 0x00002000UL
#define JYT_WIN_MEMORY_RELEASE 0x00008000UL
#define JYT_WIN_STD_INPUT_HANDLE 0xfffffff6UL
#define JYT_WIN_STD_OUTPUT_HANDLE 0xfffffff5UL
#define JYT_WIN_STD_ERROR_HANDLE 0xfffffff4UL

JYT_WIN_DLLIMPORT int JYT_WIN_API MultiByteToWideChar(JytWinDword code_page, JytWinDword flags, const char *source, int source_bytes, JytWinUtf16 *destination, int destination_units);
JYT_WIN_DLLIMPORT int JYT_WIN_API QueryPerformanceFrequency(JytWinI64 *frequency);
JYT_WIN_DLLIMPORT int JYT_WIN_API QueryPerformanceCounter(JytWinI64 *counter);
JYT_WIN_DLLIMPORT JytWinDword JYT_WIN_API GetModuleFileNameW(JytWinHandle module, JytWinUtf16 *destination, JytWinDword destination_units);

JYT_WIN_DLLIMPORT JytWinHandle JYT_WIN_API GetStdHandle(JytWinDword standard_handle);
JYT_WIN_DLLIMPORT int JYT_WIN_API GetConsoleMode(JytWinHandle console, JytWinDword *mode);

JYT_WIN_DLLIMPORT JytWinHandle JYT_WIN_API CreateThread(void *attributes, JytWinSize stack_size, JytWinThreadProc procedure, void *context, JytWinDword flags, JytWinDword *thread_id);
JYT_WIN_DLLIMPORT JytWinHandle JYT_WIN_API CreateMutexW(void *attributes, int initial_owner, const JytWinUtf16 *name);
JYT_WIN_DLLIMPORT int JYT_WIN_API ReleaseMutex(JytWinHandle mutex);
JYT_WIN_DLLIMPORT JytWinHandle JYT_WIN_API CreateEventW(void *attributes, int manual_reset, int initial_state, const JytWinUtf16 *name);
JYT_WIN_DLLIMPORT int JYT_WIN_API SetEvent(JytWinHandle event);
JYT_WIN_DLLIMPORT int JYT_WIN_API ResetEvent(JytWinHandle event);
JYT_WIN_DLLIMPORT JytWinDword JYT_WIN_API WaitForSingleObject(JytWinHandle handle, JytWinDword timeout_ms);
JYT_WIN_DLLIMPORT int JYT_WIN_API CloseHandle(JytWinHandle handle);

JYT_WIN_DLLIMPORT JytWinHandle JYT_WIN_API CreateFileW(const JytWinUtf16 *path, JytWinDword access, JytWinDword share_mode, void *security, JytWinDword creation, JytWinDword flags, JytWinHandle template_file);
JYT_WIN_DLLIMPORT int JYT_WIN_API ReadFile(JytWinHandle file, void *buffer, JytWinDword count, JytWinDword *read_count, void *overlapped);
JYT_WIN_DLLIMPORT int JYT_WIN_API WriteFile(JytWinHandle file, const void *buffer, JytWinDword count, JytWinDword *written_count, void *overlapped);
JYT_WIN_DLLIMPORT int JYT_WIN_API FlushFileBuffers(JytWinHandle file);
JYT_WIN_DLLIMPORT int JYT_WIN_API GetFileSizeEx(JytWinHandle file, JytWinI64 *size);
JYT_WIN_DLLIMPORT int JYT_WIN_API SetFilePointerEx(JytWinHandle file, JytWinI64 distance, JytWinI64 *position, JytWinDword origin);
JYT_WIN_DLLIMPORT int JYT_WIN_API CreateDirectoryW(const JytWinUtf16 *path, void *security);

JYT_WIN_DLLIMPORT JytWinHandle JYT_WIN_API CreateFileMappingW(JytWinHandle file, void *attributes, JytWinDword protection, JytWinDword size_high, JytWinDword size_low, const JytWinUtf16 *name);
JYT_WIN_DLLIMPORT void *JYT_WIN_API MapViewOfFile(JytWinHandle mapping, JytWinDword access, JytWinDword offset_high, JytWinDword offset_low, JytWinSize length);
JYT_WIN_DLLIMPORT int JYT_WIN_API UnmapViewOfFile(const void *address);
JYT_WIN_DLLIMPORT void *JYT_WIN_API VirtualAlloc(void *address, JytWinSize length, JytWinDword allocation_type, JytWinDword protection);
JYT_WIN_DLLIMPORT int JYT_WIN_API VirtualFree(void *address, JytWinSize length, JytWinDword free_type);

int jyt_win_utf8_to_utf16(const char *source, JytWinUtf16 *destination, int destination_units) {
  if (!source) return -1;
  return MultiByteToWideChar(JYT_WIN_UTF8_CODE_PAGE, JYT_WIN_MB_ERR_INVALID_CHARS, source, -1, destination, destination_units);
}

JytWinI64 jyt_win_clock_frequency(void) {
  JytWinI64 value = 0;
  if (!QueryPerformanceFrequency(&value)) return 0;
  return value;
}

JytWinI64 jyt_win_clock_now(void) {
  JytWinI64 value = 0;
  if (!QueryPerformanceCounter(&value)) return 0;
  return value;
}

int jyt_win_executable_path(JytWinUtf16 *destination, JytWinDword destination_units) {
  JytWinDword length = GetModuleFileNameW((JytWinHandle)0, destination, destination_units);
  if (length == 0 || length >= destination_units) return -1;
  return (int)length;
}

JytWinHandle jyt_win_thread_start(JytWinThreadProc procedure, void *context, JytWinDword *thread_id) {
  if (!procedure) return (JytWinHandle)0;
  return CreateThread((void *)0, 0, procedure, context, 0, thread_id);
}

JytWinDword jyt_win_thread_join(JytWinHandle thread, JytWinDword timeout_ms) {
  return WaitForSingleObject(thread, timeout_ms);
}

JytWinHandle jyt_win_mutex_create(void) {
  return CreateMutexW((void *)0, 0, (const JytWinUtf16 *)0);
}

JytWinDword jyt_win_mutex_lock(JytWinHandle mutex, JytWinDword timeout_ms) {
  return WaitForSingleObject(mutex, timeout_ms);
}

int jyt_win_mutex_unlock(JytWinHandle mutex) {
  return ReleaseMutex(mutex);
}

JytWinHandle jyt_win_event_create(int manual_reset, int initially_signaled) {
  return CreateEventW((void *)0, manual_reset, initially_signaled, (const JytWinUtf16 *)0);
}

int jyt_win_event_set(JytWinHandle event) {
  return SetEvent(event);
}

int jyt_win_event_reset(JytWinHandle event) {
  return ResetEvent(event);
}

JytWinDword jyt_win_wait(JytWinHandle handle, JytWinDword timeout_ms) {
  return WaitForSingleObject(handle, timeout_ms);
}

int jyt_win_handle_close(JytWinHandle handle) {
  if (!handle || handle == JYT_WIN_INVALID_HANDLE) return 1;
  return CloseHandle(handle);
}

int jyt_win_standard_stream_is_console(int stream) {
  JytWinDword selector = stream == 0 ? JYT_WIN_STD_INPUT_HANDLE : stream == 1 ? JYT_WIN_STD_OUTPUT_HANDLE : JYT_WIN_STD_ERROR_HANDLE;
  JytWinDword mode = 0;
  if (stream < 0 || stream > 2) return 0;
  JytWinHandle handle = GetStdHandle(selector);
  if (!handle || handle == JYT_WIN_INVALID_HANDLE) return 0;
  return GetConsoleMode(handle, &mode) != 0;
}

JytWinHandle jyt_win_file_open(const JytWinUtf16 *path, JytWinDword access, JytWinDword creation, JytWinDword flags) {
  return CreateFileW(path, access, JYT_WIN_FILE_SHARE_READ | JYT_WIN_FILE_SHARE_WRITE | JYT_WIN_FILE_SHARE_DELETE, (void *)0, creation, flags, (JytWinHandle)0);
}

int jyt_win_file_read(JytWinHandle file, void *buffer, JytWinDword count, JytWinDword *read_count) {
  return ReadFile(file, buffer, count, read_count, (void *)0);
}

int jyt_win_file_write(JytWinHandle file, const void *buffer, JytWinDword count, JytWinDword *written_count) {
  return WriteFile(file, buffer, count, written_count, (void *)0);
}

int jyt_win_file_flush(JytWinHandle file) {
  return FlushFileBuffers(file);
}

int jyt_win_file_size(JytWinHandle file, JytWinI64 *size) {
  return GetFileSizeEx(file, size);
}

int jyt_win_file_seek(JytWinHandle file, JytWinI64 distance, JytWinDword origin, JytWinI64 *position) {
  return SetFilePointerEx(file, distance, position, origin);
}

int jyt_win_directory_create(const JytWinUtf16 *path) {
  return CreateDirectoryW(path, (void *)0);
}

JytWinHandle jyt_win_mapping_create(JytWinHandle file, JytWinDword protection, JytWinI64 size) {
  JytWinDword high = (JytWinDword)(((unsigned long long)size >> 32) & 0xffffffffULL);
  JytWinDword low = (JytWinDword)((unsigned long long)size & 0xffffffffULL);
  return CreateFileMappingW(file, (void *)0, protection, high, low, (const JytWinUtf16 *)0);
}

void *jyt_win_mapping_view(JytWinHandle mapping, JytWinDword access, JytWinI64 offset, JytWinSize length) {
  JytWinDword high = (JytWinDword)(((unsigned long long)offset >> 32) & 0xffffffffULL);
  JytWinDword low = (JytWinDword)((unsigned long long)offset & 0xffffffffULL);
  return MapViewOfFile(mapping, access, high, low, length);
}

int jyt_win_mapping_unview(const void *address) {
  return UnmapViewOfFile(address);
}

void *jyt_win_virtual_alloc(JytWinSize length, JytWinDword protection) {
  return VirtualAlloc((void *)0, length, JYT_WIN_MEMORY_RESERVE | JYT_WIN_MEMORY_COMMIT, protection);
}

int jyt_win_virtual_free(void *address) {
  return VirtualFree(address, 0, JYT_WIN_MEMORY_RELEASE);
}
