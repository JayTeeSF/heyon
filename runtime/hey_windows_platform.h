// SPDX-License-Identifier: Apache-2.0
#ifndef HEY_WINDOWS_PLATFORM_H
#define HEY_WINDOWS_PLATFORM_H

/* Deliberately does not include the Windows SDK headers so the contained Clang can cross-compile before the SDK is staged; signatures are revalidated on the host receipt. */

#if defined(_WIN32)
#define HEY_WIN_EXPORT __declspec(dllexport)
#define HEY_WIN_CALL __stdcall
#else
#define HEY_WIN_EXPORT
#define HEY_WIN_CALL
#endif

typedef void *HeyWinHandle;
typedef unsigned short HeyWinUtf16;
typedef unsigned long HeyWinDword;
typedef unsigned long long HeyWinSize;
typedef long long HeyWinI64;
typedef HeyWinDword (HEY_WIN_CALL *HeyWinThreadProc)(void *context);

#define HEY_WIN_WAIT_INFINITE 0xffffffffUL
#define HEY_WIN_WAIT_OBJECT_0 0x00000000UL
#define HEY_WIN_WAIT_TIMEOUT 0x00000102UL
#define HEY_WIN_INVALID_HANDLE ((HeyWinHandle)(-1LL))

HEY_WIN_EXPORT int hey_win_utf8_to_utf16(const char *source, HeyWinUtf16 *destination, int destination_units);
HEY_WIN_EXPORT HeyWinI64 hey_win_clock_frequency(void);
HEY_WIN_EXPORT HeyWinI64 hey_win_clock_now(void);
HEY_WIN_EXPORT int hey_win_executable_path(HeyWinUtf16 *destination, HeyWinDword destination_units);

HEY_WIN_EXPORT HeyWinHandle hey_win_thread_start(HeyWinThreadProc procedure, void *context, HeyWinDword *thread_id);
HEY_WIN_EXPORT HeyWinDword hey_win_thread_join(HeyWinHandle thread, HeyWinDword timeout_ms);
HEY_WIN_EXPORT HeyWinHandle hey_win_mutex_create(void);
HEY_WIN_EXPORT HeyWinDword hey_win_mutex_lock(HeyWinHandle mutex, HeyWinDword timeout_ms);
HEY_WIN_EXPORT int hey_win_mutex_unlock(HeyWinHandle mutex);
HEY_WIN_EXPORT HeyWinHandle hey_win_event_create(int manual_reset, int initially_signaled);
HEY_WIN_EXPORT int hey_win_event_set(HeyWinHandle event);
HEY_WIN_EXPORT int hey_win_event_reset(HeyWinHandle event);
HEY_WIN_EXPORT HeyWinDword hey_win_wait(HeyWinHandle handle, HeyWinDword timeout_ms);
HEY_WIN_EXPORT int hey_win_handle_close(HeyWinHandle handle);
/* stream is 0 stdin, 1 stdout, 2 stderr; nonzero when that standard handle is a Win32 console. An MSYS2 or Cygwin pty is a named pipe to Win32, so it answers 0. */
HEY_WIN_EXPORT int hey_win_standard_stream_is_console(int stream);

HEY_WIN_EXPORT HeyWinHandle hey_win_file_open(const HeyWinUtf16 *path, HeyWinDword access, HeyWinDword creation, HeyWinDword flags);
HEY_WIN_EXPORT int hey_win_file_read(HeyWinHandle file, void *buffer, HeyWinDword count, HeyWinDword *read_count);
HEY_WIN_EXPORT int hey_win_file_write(HeyWinHandle file, const void *buffer, HeyWinDword count, HeyWinDword *written_count);
HEY_WIN_EXPORT int hey_win_file_flush(HeyWinHandle file);
HEY_WIN_EXPORT int hey_win_file_size(HeyWinHandle file, HeyWinI64 *size);
HEY_WIN_EXPORT int hey_win_file_seek(HeyWinHandle file, HeyWinI64 distance, HeyWinDword origin, HeyWinI64 *position);
HEY_WIN_EXPORT int hey_win_directory_create(const HeyWinUtf16 *path);

HEY_WIN_EXPORT HeyWinHandle hey_win_mapping_create(HeyWinHandle file, HeyWinDword protection, HeyWinI64 size);
HEY_WIN_EXPORT void *hey_win_mapping_view(HeyWinHandle mapping, HeyWinDword access, HeyWinI64 offset, HeyWinSize length);
HEY_WIN_EXPORT int hey_win_mapping_unview(const void *address);
HEY_WIN_EXPORT void *hey_win_virtual_alloc(HeyWinSize length, HeyWinDword protection);
HEY_WIN_EXPORT int hey_win_virtual_free(void *address);

#endif
