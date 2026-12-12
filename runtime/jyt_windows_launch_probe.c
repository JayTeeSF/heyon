// SPDX-License-Identifier: Apache-2.0
#if !defined(_WIN32)
#error "jyt_windows_launch_probe.c must be compiled on Windows"
#endif

/* Deliberately tiny launch-policy probe linking only kernel32: if it cannot enter main, the host is blocking newly generated native programs. */
typedef void *JytProbeHandle;
typedef unsigned long JytProbeDword;
typedef int JytProbeBool;

#define JYT_PROBE_STD_OUTPUT_HANDLE ((JytProbeDword)-11)
#define JYT_PROBE_INVALID_HANDLE ((JytProbeHandle)(long long)-1)

__declspec(dllimport) JytProbeHandle __stdcall GetStdHandle(JytProbeDword which);
__declspec(dllimport) JytProbeBool __stdcall WriteFile(
  JytProbeHandle file,
  const void *buffer,
  JytProbeDword bytes,
  JytProbeDword *written,
  void *overlapped
);

static JytProbeDword jyt_probe_len(const char *value) {
  JytProbeDword length = 0;
  while (value && value[length]) length++;
  return length;
}

int main(void) {
  static const char message[] = "windows native launch probe ok\r\n";
  JytProbeDword written = 0;
  JytProbeDword length = jyt_probe_len(message);
  JytProbeHandle stream = GetStdHandle(JYT_PROBE_STD_OUTPUT_HANDLE);
  if (!stream || stream == JYT_PROBE_INVALID_HANDLE) return 21;
  if (!WriteFile(stream, message, length, &written, 0)) return 22;
  return written == length ? 0 : 23;
}
