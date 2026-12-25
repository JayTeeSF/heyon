// SPDX-License-Identifier: Apache-2.0
#ifndef HEY_WINDOWS_PROCESS_H
#define HEY_WINDOWS_PROCESS_H

#include "hey_windows_platform.h"

typedef struct {
  HeyWinHandle process;
  HeyWinHandle thread;
  HeyWinDword process_id;
  HeyWinDword thread_id;
} HeyWinProcess;

HEY_WIN_EXPORT HeyWinDword hey_win_last_error(void);
HEY_WIN_EXPORT int hey_win_pipe_create(HeyWinHandle *read_handle, HeyWinHandle *write_handle, int inheritable);
HEY_WIN_EXPORT int hey_win_handle_set_inheritable(HeyWinHandle handle, int inheritable);
HEY_WIN_EXPORT int hey_win_process_start(HeyWinUtf16 *command_line, const HeyWinUtf16 *cwd, HeyWinHandle stdin_handle, HeyWinHandle stdout_handle, HeyWinHandle stderr_handle, int inherit_handles, HeyWinProcess *process);
HEY_WIN_EXPORT HeyWinDword hey_win_process_wait(HeyWinProcess *process, HeyWinDword timeout_ms);
HEY_WIN_EXPORT int hey_win_process_exit_code(HeyWinProcess *process, HeyWinDword *exit_code);
HEY_WIN_EXPORT int hey_win_process_terminate(HeyWinProcess *process, HeyWinDword exit_code);
HEY_WIN_EXPORT void hey_win_process_close(HeyWinProcess *process);

HEY_WIN_EXPORT HeyWinHandle hey_win_library_open(const HeyWinUtf16 *path);
HEY_WIN_EXPORT void *hey_win_library_symbol(HeyWinHandle library, const char *name);
HEY_WIN_EXPORT int hey_win_library_close(HeyWinHandle library);

#endif
