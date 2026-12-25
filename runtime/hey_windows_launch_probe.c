// SPDX-License-Identifier: Apache-2.0
#if !defined(_WIN32)
#error "hey_windows_launch_probe.c must be compiled on Windows"
#endif

/* Deliberately tiny launch-policy probe linking only kernel32: if it cannot enter main, the host is blocking newly generated native programs. */
typedef void *HeyProbeHandle;
typedef unsigned long HeyProbeDword;
typedef int HeyProbeBool;

#define HEY_PROBE_STD_OUTPUT_HANDLE ((HeyProbeDword)-11)
#define HEY_PROBE_INVALID_HANDLE ((HeyProbeHandle)(long long)-1)

__declspec(dllimport) HeyProbeHandle __stdcall GetStdHandle(HeyProbeDword which);
__declspec(dllimport) HeyProbeBool __stdcall WriteFile(
  HeyProbeHandle file,
  const void *buffer,
  HeyProbeDword bytes,
  HeyProbeDword *written,
  void *overlapped
);

static HeyProbeDword hey_probe_len(const char *value) {
  HeyProbeDword length = 0;
  while (value && value[length]) length++;
  return length;
}

int main(void) {
  static const char message[] = "windows native launch probe ok\r\n";
  HeyProbeDword written = 0;
  HeyProbeDword length = hey_probe_len(message);
  HeyProbeHandle stream = GetStdHandle(HEY_PROBE_STD_OUTPUT_HANDLE);
  if (!stream || stream == HEY_PROBE_INVALID_HANDLE) return 21;
  if (!WriteFile(stream, message, length, &written, 0)) return 22;
  return written == length ? 0 : 23;
}
