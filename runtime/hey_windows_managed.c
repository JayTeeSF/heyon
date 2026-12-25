// SPDX-License-Identifier: Apache-2.0
#if !defined(_WIN32)
#error "hey_windows_managed.c must be compiled for a Windows target"
#endif

#include "hey_windows_managed.h"

static void hey_win_managed_zero(void *target, HeyWinSize count) {
  unsigned char *bytes = (unsigned char *)target;
  HeyWinSize index = 0;
  while (index < count) {
    bytes[index] = 0;
    index += 1;
  }
}

int hey_win_managed_runtime_start(HeyWinManagedRuntime *runtime, HeyWinDword concurrency, const HeyWinUtf16 *user_agent) {
  if (!runtime || !user_agent) return 0;
  hey_win_managed_zero(runtime, (HeyWinSize)sizeof(*runtime));
  if (!hey_win_runtime_start(&runtime->io, concurrency)) return 0;
  if (!hey_win_http_start(&runtime->http, user_agent, 1)) {
    hey_win_runtime_stop(&runtime->io);
    return 0;
  }
  runtime->started = 1;
  return 1;
}

void hey_win_managed_runtime_stop(HeyWinManagedRuntime *runtime) {
  if (!runtime) return;
  /* Stop HTTP callbacks/handles before IOCP and Winsock ownership disappear. */
  hey_win_http_stop(&runtime->http);
  hey_win_runtime_stop(&runtime->io);
  hey_win_managed_zero(runtime, (HeyWinSize)sizeof(*runtime));
}
