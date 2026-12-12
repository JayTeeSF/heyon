// SPDX-License-Identifier: Apache-2.0
#if !defined(_WIN32)
#error "jyt_windows_component_receipt.c must be compiled on Windows"
#endif

#include "jyt_windows_platform.h"
#include "jyt_windows_process.h"
#include "jyt_windows_iocp.h"
#include "jyt_windows_http.h"
#include "jyt_windows_managed.h"

#define WIN_STD_INPUT_HANDLE ((JytWinDword)-10)
#define WIN_STD_OUTPUT_HANDLE ((JytWinDword)-11)
#define WIN_STD_ERROR_HANDLE ((JytWinDword)-12)
#define WIN_WAIT_OK 0x00000000UL

__declspec(dllimport) JytWinHandle __stdcall GetStdHandle(JytWinDword which);
__declspec(dllimport) int __stdcall WriteFile(JytWinHandle file, const void *buffer, JytWinDword count, JytWinDword *written, void *overlapped);

static unsigned long c_len(const char *value) {
  unsigned long length = 0;
  while (value && value[length]) length++;
  return length;
}

static void out(const char *value) {
  JytWinDword written = 0;
  WriteFile(GetStdHandle(WIN_STD_OUTPUT_HANDLE), value, (JytWinDword)c_len(value), &written, (void *)0);
}

#if defined(JYT_WINDOWS_COMPONENT_PROCESS)
static int quoted_command_line(const char *path, JytWinUtf16 *command, int command_units) {
  int converted;
  if (!path || !command || command_units < 4) return 0;
  command[0] = (JytWinUtf16)'"';
  converted = jyt_win_utf8_to_utf16(path, command + 1, command_units - 2);
  if (converted <= 0) return 0;
  command[converted] = (JytWinUtf16)'"';
  command[converted + 1] = 0;
  return 1;
}

static int run_generated_child(const char *path) {
  JytWinUtf16 command[2048];
  JytWinProcess process;
  JytWinDword exit_code = 0xffffffffUL;
  int ok = 0;
  if (!quoted_command_line(path, command, 2048)) return 0;
  if (!jyt_win_process_start(
        command,
        (const JytWinUtf16 *)0,
        GetStdHandle(WIN_STD_INPUT_HANDLE),
        GetStdHandle(WIN_STD_OUTPUT_HANDLE),
        GetStdHandle(WIN_STD_ERROR_HANDLE),
        1,
        &process)) return 0;
  if (jyt_win_process_wait(&process, 5000) == WIN_WAIT_OK &&
      jyt_win_process_exit_code(&process, &exit_code) &&
      exit_code == 0) ok = 1;
  jyt_win_process_close(&process);
  return ok;
}
#endif

#if defined(JYT_WINDOWS_COMPONENT_CONTROL)
static int run_component(int argc, char **argv) {
  (void)argc;
  (void)argv;
  return 1;
}
#define COMPONENT_NAME "control"
#elif defined(JYT_WINDOWS_COMPONENT_PLATFORM)
static JytWinDword JYT_WIN_CALL component_thread(void *context) {
  return jyt_win_event_set((JytWinHandle)context) ? 0UL : 1UL;
}

static int run_component(int argc, char **argv) {
  JytWinUtf16 executable[1024];
  (void)argc;
  (void)argv;
  JytWinHandle event = jyt_win_event_create(1, 0);
  JytWinDword thread_id = 0;
  JytWinHandle thread;
  if (jyt_win_clock_frequency() <= 0 || jyt_win_clock_now() <= 0) return 0;
  if (jyt_win_executable_path(executable, 1024) <= 0) return 0;
  if (!event) return 0;
  thread = jyt_win_thread_start(component_thread, event, &thread_id);
  if (!thread) return 0;
  if (jyt_win_wait(event, 5000) != WIN_WAIT_OK) return 0;
  if (jyt_win_thread_join(thread, 5000) != WIN_WAIT_OK) return 0;
  jyt_win_handle_close(thread);
  jyt_win_handle_close(event);
  return thread_id != 0;
}
#define COMPONENT_NAME "platform"
#elif defined(JYT_WINDOWS_COMPONENT_PROCESS)
static int run_component(int argc, char **argv) {
  static const JytWinUtf16 library_name[] = {'k','e','r','n','e','l','3','2','.','d','l','l',0};
  JytWinHandle library;
  void *symbol;
  if (argc != 2 || !run_generated_child(argv[1])) return 0;
  library = jyt_win_library_open(library_name);
  if (!library) return 0;
  symbol = jyt_win_library_symbol(library, "GetLastError");
  if (!symbol) return 0;
  return jyt_win_library_close(library);
}
#define COMPONENT_NAME "process"
#elif defined(JYT_WINDOWS_COMPONENT_IOCP)
static int run_component(int argc, char **argv) {
  JytWinRuntimeLifecycle runtime;
  (void)argc;
  (void)argv;
  JytWinCompletion completion;
  if (!jyt_win_runtime_start(&runtime, 1)) return 0;
  if (!jyt_win_iocp_post(&runtime, 19, 23, (JytWinOverlapped *)0)) return 0;
  completion = jyt_win_iocp_wait(&runtime, 5000);
  jyt_win_runtime_stop(&runtime);
  return completion.completed && completion.bytes == 19 && completion.key == 23;
}
#define COMPONENT_NAME "iocp"
#elif defined(JYT_WINDOWS_COMPONENT_HTTP)
static int run_component(int argc, char **argv) {
  static const JytWinUtf16 agent[] = {'H','e','y','/','C','o','m','p','o','n','e','n','t',0};
  (void)argc;
  (void)argv;
  JytWinHttpRuntime runtime;
  if (!jyt_win_http_start(&runtime, agent, 0)) return 0;
  if (!jyt_win_http_set_timeouts(&runtime, 1000, 1000, 1000, 1000)) return 0;
  jyt_win_http_stop(&runtime);
  return 1;
}
#define COMPONENT_NAME "http"
#elif defined(JYT_WINDOWS_COMPONENT_MANAGED)
static int run_component(int argc, char **argv) {
  static const JytWinUtf16 agent[] = {'H','e','y','/','M','a','n','a','g','e','d',0};
  (void)argc;
  (void)argv;
  JytWinManagedRuntime runtime;
  if (!jyt_win_managed_runtime_start(&runtime, 1, agent)) return 0;
  jyt_win_managed_runtime_stop(&runtime);
  return 1;
}
#define COMPONENT_NAME "managed"
#else
#error "define exactly one JYT_WINDOWS_COMPONENT_* receipt"
#endif

int main(int argc, char **argv) {
  if (!run_component(argc, argv)) {
    out("windows native component receipt failed component=" COMPONENT_NAME "\r\n");
    return 1;
  }
  out("windows native component receipt ok component=" COMPONENT_NAME "\r\n");
  return 0;
}
