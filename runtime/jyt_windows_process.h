// SPDX-License-Identifier: Apache-2.0
#ifndef JYT_WINDOWS_PROCESS_H
#define JYT_WINDOWS_PROCESS_H

#include "jyt_windows_platform.h"

typedef struct {
  JytWinHandle process;
  JytWinHandle thread;
  JytWinDword process_id;
  JytWinDword thread_id;
} JytWinProcess;

JYT_WIN_EXPORT JytWinDword jyt_win_last_error(void);
JYT_WIN_EXPORT int jyt_win_pipe_create(JytWinHandle *read_handle, JytWinHandle *write_handle, int inheritable);
JYT_WIN_EXPORT int jyt_win_handle_set_inheritable(JytWinHandle handle, int inheritable);
JYT_WIN_EXPORT int jyt_win_process_start(JytWinUtf16 *command_line, const JytWinUtf16 *cwd, JytWinHandle stdin_handle, JytWinHandle stdout_handle, JytWinHandle stderr_handle, int inherit_handles, JytWinProcess *process);
JYT_WIN_EXPORT JytWinDword jyt_win_process_wait(JytWinProcess *process, JytWinDword timeout_ms);
JYT_WIN_EXPORT int jyt_win_process_exit_code(JytWinProcess *process, JytWinDword *exit_code);
JYT_WIN_EXPORT int jyt_win_process_terminate(JytWinProcess *process, JytWinDword exit_code);
JYT_WIN_EXPORT void jyt_win_process_close(JytWinProcess *process);

JYT_WIN_EXPORT JytWinHandle jyt_win_library_open(const JytWinUtf16 *path);
JYT_WIN_EXPORT void *jyt_win_library_symbol(JytWinHandle library, const char *name);
JYT_WIN_EXPORT int jyt_win_library_close(JytWinHandle library);

#endif
