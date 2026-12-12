// SPDX-License-Identifier: Apache-2.0
#ifndef JYT_WINDOWS_PLATFORM_H
#define JYT_WINDOWS_PLATFORM_H

/* Deliberately does not include the Windows SDK headers so the contained Clang can cross-compile before the SDK is staged; signatures are revalidated on the host receipt. */

#if defined(_WIN32)
#define JYT_WIN_EXPORT __declspec(dllexport)
#define JYT_WIN_CALL __stdcall
#else
#define JYT_WIN_EXPORT
#define JYT_WIN_CALL
#endif

typedef void *JytWinHandle;
typedef unsigned short JytWinUtf16;
typedef unsigned long JytWinDword;
typedef unsigned long long JytWinSize;
typedef long long JytWinI64;
typedef JytWinDword (JYT_WIN_CALL *JytWinThreadProc)(void *context);

#define JYT_WIN_WAIT_INFINITE 0xffffffffUL
#define JYT_WIN_WAIT_OBJECT_0 0x00000000UL
#define JYT_WIN_WAIT_TIMEOUT 0x00000102UL
#define JYT_WIN_INVALID_HANDLE ((JytWinHandle)(-1LL))

JYT_WIN_EXPORT int jyt_win_utf8_to_utf16(const char *source, JytWinUtf16 *destination, int destination_units);
JYT_WIN_EXPORT JytWinI64 jyt_win_clock_frequency(void);
JYT_WIN_EXPORT JytWinI64 jyt_win_clock_now(void);
JYT_WIN_EXPORT int jyt_win_executable_path(JytWinUtf16 *destination, JytWinDword destination_units);

JYT_WIN_EXPORT JytWinHandle jyt_win_thread_start(JytWinThreadProc procedure, void *context, JytWinDword *thread_id);
JYT_WIN_EXPORT JytWinDword jyt_win_thread_join(JytWinHandle thread, JytWinDword timeout_ms);
JYT_WIN_EXPORT JytWinHandle jyt_win_mutex_create(void);
JYT_WIN_EXPORT JytWinDword jyt_win_mutex_lock(JytWinHandle mutex, JytWinDword timeout_ms);
JYT_WIN_EXPORT int jyt_win_mutex_unlock(JytWinHandle mutex);
JYT_WIN_EXPORT JytWinHandle jyt_win_event_create(int manual_reset, int initially_signaled);
JYT_WIN_EXPORT int jyt_win_event_set(JytWinHandle event);
JYT_WIN_EXPORT int jyt_win_event_reset(JytWinHandle event);
JYT_WIN_EXPORT JytWinDword jyt_win_wait(JytWinHandle handle, JytWinDword timeout_ms);
JYT_WIN_EXPORT int jyt_win_handle_close(JytWinHandle handle);
/* stream is 0 stdin, 1 stdout, 2 stderr; nonzero when that standard handle is a Win32 console. An MSYS2 or Cygwin pty is a named pipe to Win32, so it answers 0. */
JYT_WIN_EXPORT int jyt_win_standard_stream_is_console(int stream);

JYT_WIN_EXPORT JytWinHandle jyt_win_file_open(const JytWinUtf16 *path, JytWinDword access, JytWinDword creation, JytWinDword flags);
JYT_WIN_EXPORT int jyt_win_file_read(JytWinHandle file, void *buffer, JytWinDword count, JytWinDword *read_count);
JYT_WIN_EXPORT int jyt_win_file_write(JytWinHandle file, const void *buffer, JytWinDword count, JytWinDword *written_count);
JYT_WIN_EXPORT int jyt_win_file_flush(JytWinHandle file);
JYT_WIN_EXPORT int jyt_win_file_size(JytWinHandle file, JytWinI64 *size);
JYT_WIN_EXPORT int jyt_win_file_seek(JytWinHandle file, JytWinI64 distance, JytWinDword origin, JytWinI64 *position);
JYT_WIN_EXPORT int jyt_win_directory_create(const JytWinUtf16 *path);

JYT_WIN_EXPORT JytWinHandle jyt_win_mapping_create(JytWinHandle file, JytWinDword protection, JytWinI64 size);
JYT_WIN_EXPORT void *jyt_win_mapping_view(JytWinHandle mapping, JytWinDword access, JytWinI64 offset, JytWinSize length);
JYT_WIN_EXPORT int jyt_win_mapping_unview(const void *address);
JYT_WIN_EXPORT void *jyt_win_virtual_alloc(JytWinSize length, JytWinDword protection);
JYT_WIN_EXPORT int jyt_win_virtual_free(void *address);

#endif
