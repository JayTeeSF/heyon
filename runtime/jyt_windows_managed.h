// SPDX-License-Identifier: Apache-2.0
#ifndef JYT_WINDOWS_MANAGED_H
#define JYT_WINDOWS_MANAGED_H

#include "jyt_windows_iocp.h"
#include "jyt_windows_http.h"

typedef struct {
  JytWinRuntimeLifecycle io;
  JytWinHttpRuntime http;
  int started;
} JytWinManagedRuntime;

JYT_WIN_EXPORT int jyt_win_managed_runtime_start(JytWinManagedRuntime *runtime, JytWinDword concurrency, const JytWinUtf16 *user_agent);
JYT_WIN_EXPORT void jyt_win_managed_runtime_stop(JytWinManagedRuntime *runtime);

#endif
