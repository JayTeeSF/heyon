// SPDX-License-Identifier: Apache-2.0
#ifndef HEY_WINDOWS_MANAGED_H
#define HEY_WINDOWS_MANAGED_H

#include "hey_windows_iocp.h"
#include "hey_windows_http.h"

typedef struct {
  HeyWinRuntimeLifecycle io;
  HeyWinHttpRuntime http;
  int started;
} HeyWinManagedRuntime;

HEY_WIN_EXPORT int hey_win_managed_runtime_start(HeyWinManagedRuntime *runtime, HeyWinDword concurrency, const HeyWinUtf16 *user_agent);
HEY_WIN_EXPORT void hey_win_managed_runtime_stop(HeyWinManagedRuntime *runtime);

#endif
