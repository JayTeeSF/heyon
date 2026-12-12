// SPDX-License-Identifier: Apache-2.0
#if !defined(_WIN32)
#error "jyt_windows_managed.c must be compiled for a Windows target"
#endif

#include "jyt_windows_managed.h"

static void jyt_win_managed_zero(void *target, JytWinSize count) {
  unsigned char *bytes = (unsigned char *)target;
  JytWinSize index = 0;
  while (index < count) {
    bytes[index] = 0;
    index += 1;
  }
}

int jyt_win_managed_runtime_start(JytWinManagedRuntime *runtime, JytWinDword concurrency, const JytWinUtf16 *user_agent) {
  if (!runtime || !user_agent) return 0;
  jyt_win_managed_zero(runtime, (JytWinSize)sizeof(*runtime));
  if (!jyt_win_runtime_start(&runtime->io, concurrency)) return 0;
  if (!jyt_win_http_start(&runtime->http, user_agent, 1)) {
    jyt_win_runtime_stop(&runtime->io);
    return 0;
  }
  runtime->started = 1;
  return 1;
}

void jyt_win_managed_runtime_stop(JytWinManagedRuntime *runtime) {
  if (!runtime) return;
  /* Stop HTTP callbacks/handles before IOCP and Winsock ownership disappear. */
  jyt_win_http_stop(&runtime->http);
  jyt_win_runtime_stop(&runtime->io);
  jyt_win_managed_zero(runtime, (JytWinSize)sizeof(*runtime));
}
