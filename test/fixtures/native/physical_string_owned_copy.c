#include "jyt_runtime.h"
#include "jyt_str.h"
#include <stdint.h>
#include <stdio.h>
#include <string.h>

extern JytStr hey_parameter_component(JytStr value);

static int64_t exercise(void) {
  const unsigned lengths[] = {0, 1, 12, 13, 96};
  for (unsigned repeat = 0; repeat < 1000; ++repeat) {
    for (unsigned n = 0; n < sizeof lengths / sizeof lengths[0]; ++n) {
      unsigned length = lengths[n];
      unsigned char bytes[96], expected[96];
      for (unsigned i = 0; i < sizeof bytes; ++i) bytes[i] = (unsigned char)(i * 7 + repeat);
      if (length > 2) bytes[2] = 0;
      memcpy(expected, bytes, length);
      JytStr borrowed = jyt_str_borrow_bytes((const char *)bytes, length);
      JytStr result = hey_parameter_component(borrowed);
      /* The compiled copy must escape the caller's arbitrary borrowed view. */
      memset(bytes, 0xff, sizeof bytes);
      if (result.length != length || memcmp(jyt_str_data(&result), expected, length)) return 1;
      if (length > 12) {
        const char *data = jyt_str_data(&result);
        if (jyt_sds_refs(data) != 1) return 2;
        jyt_str_retain(&result);
        if (jyt_sds_refs(data) != 2) return 3;
        jyt_str_release(&result);
        if (jyt_sds_refs(data) != 1) return 4;
      }
      jyt_str_release(&result);
    }
  }
  return 0;
}

int main(void) {
  jyt_runtime_init();
  int64_t result = jyt_runtime_run_entry(exercise);
  jyt_runtime_shutdown();
  if (result) fprintf(stderr, "owned String transport failed: %lld\n", (long long)result);
  return (int)result;
}
