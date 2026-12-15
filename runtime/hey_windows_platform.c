// SPDX-License-Identifier: Apache-2.0
#if !defined(_WIN32)
#error "hey_windows_platform.c must be compiled for a Windows target"
#endif

#include "hey_windows_platform.h"

#define HEY_WIN_DLLIMPORT __declspec(dllimport)
#define HEY_WIN_API __stdcall
#define HEY_WIN_UTF8_CODE_PAGE 65001UL
#define HEY_WIN_MB_ERR_INVALID_CHARS 0x00000008UL
#define HEY_WIN_FILE_SHARE_READ 0x00000001UL
#define HEY_WIN_FILE_SHARE_WRITE 0x00000002UL
#define HEY_WIN_FILE_SHARE_DELETE 0x00000004UL
#define HEY_WIN_MEMORY_COMMIT 0x00001000UL
#define HEY_WIN_MEMORY_RESERVE 0x00002000UL
#define HEY_WIN_MEMORY_RELEASE 0x00008000UL
#define HEY_WIN_STD_INPUT_HANDLE 0xfffffff6UL
#define HEY_WIN_STD_OUTPUT_HANDLE 0xfffffff5UL
#define HEY_WIN_STD_ERROR_HANDLE 0xfffffff4UL

HEY_WIN_DLLIMPORT int HEY_WIN_API MultiByteToWideChar(HeyWinDword code_page, HeyWinDword flags, const char *source, int source_bytes, HeyWinUtf16 *destination, int destination_units);
HEY_WIN_DLLIMPORT int HEY_WIN_API QueryPerformanceFrequency(HeyWinI64 *frequency);
HEY_WIN_DLLIMPORT int HEY_WIN_API QueryPerformanceCounter(HeyWinI64 *counter);
HEY_WIN_DLLIMPORT HeyWinDword HEY_WIN_API GetModuleFileNameW(HeyWinHandle module, HeyWinUtf16 *destination, HeyWinDword destination_units);

HEY_WIN_DLLIMPORT HeyWinHandle HEY_WIN_API GetStdHandle(HeyWinDword standard_handle);
HEY_WIN_DLLIMPORT int HEY_WIN_API GetConsoleMode(HeyWinHandle console, HeyWinDword *mode);

HEY_WIN_DLLIMPORT HeyWinHandle HEY_WIN_API CreateThread(void *attributes, HeyWinSize stack_size, HeyWinThreadProc procedure, void *context, HeyWinDword flags, HeyWinDword *thread_id);
HEY_WIN_DLLIMPORT HeyWinHandle HEY_WIN_API CreateMutexW(void *attributes, int initial_owner, const HeyWinUtf16 *name);
HEY_WIN_DLLIMPORT int HEY_WIN_API ReleaseMutex(HeyWinHandle mutex);
HEY_WIN_DLLIMPORT HeyWinHandle HEY_WIN_API CreateEventW(void *attributes, int manual_reset, int initial_state, const HeyWinUtf16 *name);
HEY_WIN_DLLIMPORT int HEY_WIN_API SetEvent(HeyWinHandle event);
HEY_WIN_DLLIMPORT int HEY_WIN_API ResetEvent(HeyWinHandle event);
HEY_WIN_DLLIMPORT HeyWinDword HEY_WIN_API WaitForSingleObject(HeyWinHandle handle, HeyWinDword timeout_ms);
HEY_WIN_DLLIMPORT int HEY_WIN_API CloseHandle(HeyWinHandle handle);

HEY_WIN_DLLIMPORT HeyWinHandle HEY_WIN_API CreateFileW(const HeyWinUtf16 *path, HeyWinDword access, HeyWinDword share_mode, void *security, HeyWinDword creation, HeyWinDword flags, HeyWinHandle template_file);
HEY_WIN_DLLIMPORT int HEY_WIN_API ReadFile(HeyWinHandle file, void *buffer, HeyWinDword count, HeyWinDword *read_count, void *overlapped);
HEY_WIN_DLLIMPORT int HEY_WIN_API WriteFile(HeyWinHandle file, const void *buffer, HeyWinDword count, HeyWinDword *written_count, void *overlapped);
HEY_WIN_DLLIMPORT int HEY_WIN_API FlushFileBuffers(HeyWinHandle file);
HEY_WIN_DLLIMPORT int HEY_WIN_API GetFileSizeEx(HeyWinHandle file, HeyWinI64 *size);
HEY_WIN_DLLIMPORT int HEY_WIN_API SetFilePointerEx(HeyWinHandle file, HeyWinI64 distance, HeyWinI64 *position, HeyWinDword origin);
HEY_WIN_DLLIMPORT int HEY_WIN_API CreateDirectoryW(const HeyWinUtf16 *path, void *security);

HEY_WIN_DLLIMPORT HeyWinHandle HEY_WIN_API CreateFileMappingW(HeyWinHandle file, void *attributes, HeyWinDword protection, HeyWinDword size_high, HeyWinDword size_low, const HeyWinUtf16 *name);
HEY_WIN_DLLIMPORT void *HEY_WIN_API MapViewOfFile(HeyWinHandle mapping, HeyWinDword access, HeyWinDword offset_high, HeyWinDword offset_low, HeyWinSize length);
HEY_WIN_DLLIMPORT int HEY_WIN_API UnmapViewOfFile(const void *address);
HEY_WIN_DLLIMPORT void *HEY_WIN_API VirtualAlloc(void *address, HeyWinSize length, HeyWinDword allocation_type, HeyWinDword protection);
HEY_WIN_DLLIMPORT int HEY_WIN_API VirtualFree(void *address, HeyWinSize length, HeyWinDword free_type);

int hey_win_utf8_to_utf16(const char *source, HeyWinUtf16 *destination, int destination_units) {
  if (!source) return -1;
  return MultiByteToWideChar(HEY_WIN_UTF8_CODE_PAGE, HEY_WIN_MB_ERR_INVALID_CHARS, source, -1, destination, destination_units);
}

HeyWinI64 hey_win_clock_frequency(void) {
  HeyWinI64 value = 0;
  if (!QueryPerformanceFrequency(&value)) return 0;
  return value;
}

HeyWinI64 hey_win_clock_now(void) {
  HeyWinI64 value = 0;
  if (!QueryPerformanceCounter(&value)) return 0;
  return value;
}

int hey_win_executable_path(HeyWinUtf16 *destination, HeyWinDword destination_units) {
  HeyWinDword length = GetModuleFileNameW((HeyWinHandle)0, destination, destination_units);
  if (length == 0 || length >= destination_units) return -1;
  return (int)length;
}

HeyWinHandle hey_win_thread_start(HeyWinThreadProc procedure, void *context, HeyWinDword *thread_id) {
  if (!procedure) return (HeyWinHandle)0;
  return CreateThread((void *)0, 0, procedure, context, 0, thread_id);
}

HeyWinDword hey_win_thread_join(HeyWinHandle thread, HeyWinDword timeout_ms) {
  return WaitForSingleObject(thread, timeout_ms);
}

HeyWinHandle hey_win_mutex_create(void) {
  return CreateMutexW((void *)0, 0, (const HeyWinUtf16 *)0);
}

HeyWinDword hey_win_mutex_lock(HeyWinHandle mutex, HeyWinDword timeout_ms) {
  return WaitForSingleObject(mutex, timeout_ms);
}

int hey_win_mutex_unlock(HeyWinHandle mutex) {
  return ReleaseMutex(mutex);
}

HeyWinHandle hey_win_event_create(int manual_reset, int initially_signaled) {
  return CreateEventW((void *)0, manual_reset, initially_signaled, (const HeyWinUtf16 *)0);
}

int hey_win_event_set(HeyWinHandle event) {
  return SetEvent(event);
}

int hey_win_event_reset(HeyWinHandle event) {
  return ResetEvent(event);
}

HeyWinDword hey_win_wait(HeyWinHandle handle, HeyWinDword timeout_ms) {
  return WaitForSingleObject(handle, timeout_ms);
}

int hey_win_handle_close(HeyWinHandle handle) {
  if (!handle || handle == HEY_WIN_INVALID_HANDLE) return 1;
  return CloseHandle(handle);
}

int hey_win_standard_stream_is_console(int stream) {
  HeyWinDword selector = stream == 0 ? HEY_WIN_STD_INPUT_HANDLE : stream == 1 ? HEY_WIN_STD_OUTPUT_HANDLE : HEY_WIN_STD_ERROR_HANDLE;
  HeyWinDword mode = 0;
  if (stream < 0 || stream > 2) return 0;
  HeyWinHandle handle = GetStdHandle(selector);
  if (!handle || handle == HEY_WIN_INVALID_HANDLE) return 0;
  return GetConsoleMode(handle, &mode) != 0;
}

HeyWinHandle hey_win_file_open(const HeyWinUtf16 *path, HeyWinDword access, HeyWinDword creation, HeyWinDword flags) {
  return CreateFileW(path, access, HEY_WIN_FILE_SHARE_READ | HEY_WIN_FILE_SHARE_WRITE | HEY_WIN_FILE_SHARE_DELETE, (void *)0, creation, flags, (HeyWinHandle)0);
}

int hey_win_file_read(HeyWinHandle file, void *buffer, HeyWinDword count, HeyWinDword *read_count) {
  return ReadFile(file, buffer, count, read_count, (void *)0);
}

int hey_win_file_write(HeyWinHandle file, const void *buffer, HeyWinDword count, HeyWinDword *written_count) {
  return WriteFile(file, buffer, count, written_count, (void *)0);
}

int hey_win_file_flush(HeyWinHandle file) {
  return FlushFileBuffers(file);
}

int hey_win_file_size(HeyWinHandle file, HeyWinI64 *size) {
  return GetFileSizeEx(file, size);
}

int hey_win_file_seek(HeyWinHandle file, HeyWinI64 distance, HeyWinDword origin, HeyWinI64 *position) {
  return SetFilePointerEx(file, distance, position, origin);
}

int hey_win_directory_create(const HeyWinUtf16 *path) {
  return CreateDirectoryW(path, (void *)0);
}

HeyWinHandle hey_win_mapping_create(HeyWinHandle file, HeyWinDword protection, HeyWinI64 size) {
  HeyWinDword high = (HeyWinDword)(((unsigned long long)size >> 32) & 0xffffffffULL);
  HeyWinDword low = (HeyWinDword)((unsigned long long)size & 0xffffffffULL);
  return CreateFileMappingW(file, (void *)0, protection, high, low, (const HeyWinUtf16 *)0);
}

void *hey_win_mapping_view(HeyWinHandle mapping, HeyWinDword access, HeyWinI64 offset, HeyWinSize length) {
  HeyWinDword high = (HeyWinDword)(((unsigned long long)offset >> 32) & 0xffffffffULL);
  HeyWinDword low = (HeyWinDword)((unsigned long long)offset & 0xffffffffULL);
  return MapViewOfFile(mapping, access, high, low, length);
}

int hey_win_mapping_unview(const void *address) {
  return UnmapViewOfFile(address);
}

void *hey_win_virtual_alloc(HeyWinSize length, HeyWinDword protection) {
  return VirtualAlloc((void *)0, length, HEY_WIN_MEMORY_RESERVE | HEY_WIN_MEMORY_COMMIT, protection);
}

int hey_win_virtual_free(void *address) {
  return VirtualFree(address, 0, HEY_WIN_MEMORY_RELEASE);
}
