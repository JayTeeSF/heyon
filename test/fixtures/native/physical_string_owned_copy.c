#include "hey_runtime.h"
#include "hey_str.h"
#include <stdint.h>
#include <stdio.h>
#include <string.h>

extern HeyStr hey_parameter_component(HeyStr value);

static int64_t exercise(void) {
  const unsigned lengths[] = {0, 1, 12, 13, 96};
  for (unsigned repeat = 0; repeat < 1000; ++repeat) {
    for (unsigned n = 0; n < sizeof lengths / sizeof lengths[0]; ++n) {
      unsigned length = lengths[n];
      unsigned char bytes[96], expected[96];
      for (unsigned i = 0; i < sizeof bytes; ++i) bytes[i] = (unsigned char)(i * 7 + repeat);
      if (length > 2) bytes[2] = 0;
      memcpy(expected, bytes, length);
      HeyStr borrowed = hey_str_borrow_bytes((const char *)bytes, length);
      HeyStr result = hey_parameter_component(borrowed);
      /* The compiled copy must escape the caller's arbitrary borrowed view. */
      memset(bytes, 0xff, sizeof bytes);
      if (result.length != length || memcmp(hey_str_data(&result), expected, length)) return 1;
      if (length > 12) {
        const char *data = hey_str_data(&result);
        if (hey_sds_refs(data) != 1) return 2;
        hey_str_retain(&result);
        if (hey_sds_refs(data) != 2) return 3;
        hey_str_release(&result);
        if (hey_sds_refs(data) != 1) return 4;
      }
      hey_str_release(&result);
    }
  }
  return 0;
}

int main(void) {
  hey_runtime_init();
  int64_t result = hey_runtime_run_entry(exercise);
  hey_runtime_shutdown();
  if (result) fprintf(stderr, "owned String transport failed: %lld\n", (long long)result);
  return (int)result;
}
