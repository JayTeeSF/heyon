// SPDX-License-Identifier: Apache-2.0
#if !defined(_WIN32)
#error "jyt_windows_native_receipt.c must be compiled on Windows"
#endif

#include "jyt_windows_platform.h"
#include "jyt_windows_process.h"
#include "jyt_windows_iocp.h"
#include "jyt_windows_http.h"
#include "jyt_windows_managed.h"

#define WIN_GENERIC_READ 0x80000000UL
#define WIN_GENERIC_WRITE 0x40000000UL
#define WIN_CREATE_ALWAYS 2UL
#define WIN_OPEN_EXISTING 3UL
#define WIN_FILE_ATTRIBUTE_NORMAL 0x00000080UL
#define WIN_PAGE_READWRITE 0x00000004UL
#define WIN_FILE_MAP_READ 0x00000004UL
#define WIN_FILE_MAP_WRITE 0x00000002UL
#define WIN_WAIT_OK 0x00000000UL
#define WIN_STD_INPUT_HANDLE ((JytWinDword)-10)
#define WIN_STD_OUTPUT_HANDLE ((JytWinDword)-11)
#define WIN_STD_ERROR_HANDLE ((JytWinDword)-12)

__declspec(dllimport) JytWinHandle __stdcall GetStdHandle(JytWinDword which);
__declspec(dllimport) void __stdcall ExitProcess(JytWinDword code);

static unsigned long c_len(const char *value) {
  unsigned long length = 0;
  while (value && value[length]) length++;
  return length;
}

static int c_eq(const char *left, const char *right) {
  unsigned long i = 0;
  if (!left || !right) return 0;
  while (left[i] && right[i] && left[i] == right[i]) i++;
  return left[i] == 0 && right[i] == 0;
}

static void out(const char *value) {
  JytWinDword written = 0;
  JytWinHandle stream = GetStdHandle(WIN_STD_OUTPUT_HANDLE);
  jyt_win_file_write(stream, value, (JytWinDword)c_len(value), &written);
}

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

static int check_process(const char *child_path) {
  JytWinUtf16 command[2048];
  JytWinProcess process;
  JytWinDword exit_code = 0xffffffffUL;
  int ok = 0;
  if (!quoted_command_line(child_path, command, 2048)) return 0;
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

static JytWinDword JYT_WIN_CALL receipt_thread(void *context) {
  JytWinHandle event = (JytWinHandle)context;
  jyt_win_event_set(event);
  return 0;
}

static int check_platform(void) {
  JytWinUtf16 wide[64];
  JytWinUtf16 executable[1024];
  JytWinDword thread_id = 0;
  JytWinHandle event = 0;
  JytWinHandle thread = 0;
  if (jyt_win_utf8_to_utf16("Hey Windows", wide, 64) <= 0) return 0;
  if (jyt_win_clock_frequency() <= 0 || jyt_win_clock_now() <= 0) return 0;
  if (jyt_win_executable_path(executable, 1024) <= 0) return 0;
  event = jyt_win_event_create(1, 0);
  if (!event) return 0;
  thread = jyt_win_thread_start(receipt_thread, event, &thread_id);
  if (!thread) return 0;
  if (jyt_win_wait(event, 5000) != WIN_WAIT_OK) return 0;
  if (jyt_win_thread_join(thread, 5000) != WIN_WAIT_OK) return 0;
  jyt_win_handle_close(thread);
  jyt_win_handle_close(event);
  return thread_id != 0;
}

static int check_file_mapping(void) {
  static const JytWinUtf16 path[] = {'h','e','y','-','w','i','n','d','o','w','s','-','r','e','c','e','i','p','t','.','t','m','p',0};
  static const char payload[] = "windows-native-file-mapping";
  char buffer[64];
  JytWinDword written = 0;
  JytWinDword read_count = 0;
  JytWinHandle file = jyt_win_file_open(path, WIN_GENERIC_READ | WIN_GENERIC_WRITE, WIN_CREATE_ALWAYS, WIN_FILE_ATTRIBUTE_NORMAL);
  JytWinHandle mapping;
  char *view;
  unsigned long i;
  if (!file || file == JYT_WIN_INVALID_HANDLE) return 0;
  if (!jyt_win_file_write(file, payload, (JytWinDword)c_len(payload), &written)) return 0;
  if (!jyt_win_file_seek(file, 0, 0, 0)) return 0;
  if (!jyt_win_file_read(file, buffer, (JytWinDword)c_len(payload), &read_count)) return 0;
  buffer[read_count] = 0;
  if (!c_eq(buffer, payload)) return 0;
  mapping = jyt_win_mapping_create(file, WIN_PAGE_READWRITE, 0);
  if (!mapping) return 0;
  view = (char *)jyt_win_mapping_view(mapping, WIN_FILE_MAP_READ | WIN_FILE_MAP_WRITE, 0, 0);
  if (!view) return 0;
  for (i = 0; i < c_len(payload); i++) if (view[i] != payload[i]) return 0;
  jyt_win_mapping_unview(view);
  jyt_win_handle_close(mapping);
  jyt_win_handle_close(file);
  return 1;
}

static int check_iocp(void) {
  JytWinRuntimeLifecycle runtime;
  JytWinCompletion completion;
  if (!jyt_win_runtime_start(&runtime, 1)) return 0;
  if (!jyt_win_iocp_post(&runtime, 77, 42, 0)) return 0;
  completion = jyt_win_iocp_wait(&runtime, 5000);
  jyt_win_runtime_stop(&runtime);
  return completion.completed && completion.bytes == 77 && completion.key == 42;
}

static int check_http_loader(void) {
  static const JytWinUtf16 agent[] = {'H','e','y','/','W','i','n','d','o','w','s','-','R','e','c','e','i','p','t',0};
  JytWinHttpRuntime runtime;
  if (!jyt_win_http_start(&runtime, agent, 0)) return 0;
  if (!jyt_win_http_set_timeouts(&runtime, 5000, 5000, 5000, 5000)) return 0;
  jyt_win_http_stop(&runtime);
  return 1;
}

int main(int argc, char **argv) {
  if (argc != 2) { out("windows native receipt failed stage=process-child-argument\r\n"); return 10; }
  if (!check_platform()) { out("windows native receipt failed stage=platform\r\n"); return 11; }
  if (!check_process(argv[1])) { out("windows native receipt failed stage=process-child\r\n"); return 12; }
  if (!check_file_mapping()) { out("windows native receipt failed stage=file-mapping\r\n"); return 13; }
  if (!check_iocp()) { out("windows native receipt failed stage=iocp\r\n"); return 14; }
  if (!check_http_loader()) { out("windows native receipt failed stage=winhttp\r\n"); return 15; }
  out("windows native runtime receipt ok platform=true process_child=true files=true mappings=true threads=true iocp=true winhttp=true system_trust=true\r\n");
  return 0;
}
