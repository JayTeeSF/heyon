/* The caller half of the JytStr target C ABI test: see jyt_str_abi_callee.c. */
#include "jyt_str.h"
#include "jyt_runtime.h"

#include <stdio.h>
#include <string.h>

JytStr hey_str_abi_echo(JytStr s);
uint64_t hey_str_abi_mix(JytStr a, JytStr b, JytStr c, double scale, JytStr d, JytStr e, JytStr f, JytStr g,
                         JytStr h, JytStr i);
JytStr hey_str_abi_pick(int which, JytStr first, float weight, JytStr second);

static const char text[] = "an ABI test buffer, long enough for BORROWED views of several lengths";

/* Values made by hand from the frozen layout: no runtime is linked. */
static JytStr make(size_t start, size_t length) {
  JytStr s = jyt_str_empty();
  s.length = (uint32_t)length;
  if (length <= JYT_STR_INLINE_MAX) {
    memcpy(s.bytes, text + start, length);
  } else {
    memcpy(s.bytes, text + start, 4);
    uint64_t word = jyt_str_word_pack((uintptr_t)(text + start), JYT_STR_BORROWED);
    memcpy(s.bytes + 4, &word, sizeof word);
  }
  return s;
}

int main(void) {
  int failures = 0;
  static const size_t lengths[] = {1, 11, 12, 13, 40};
  for (size_t k = 0; k < sizeof lengths / sizeof lengths[0]; k++) {
    JytStr s = make(k, lengths[k]);
    JytStr back = hey_str_abi_echo(s);
    if (memcmp(&s, &back, sizeof s) != 0) { printf("FAIL echo of %zu bytes\n", lengths[k]); failures++; }
  }
  JytStr v[9];
  for (int k = 0; k < 9; k++) v[k] = make((size_t)k * 3, k % 2 ? 7u + (size_t)k : 13u + (size_t)k * 4);
  uint64_t expected = 3;
  for (int k = 0; k < 9; k++) {
    expected = expected * 31u + jyt_str_length(&v[k]);
    expected = expected * 31u + jyt_str_prefix(&v[k]);
    expected = expected * 31u + (uint64_t)jyt_str_class(&v[k]);
    expected = expected * 31u + (unsigned char)jyt_str_data(&v[k])[jyt_str_length(&v[k]) - 1];
  }
  uint64_t got = hey_str_abi_mix(v[0], v[1], v[2], 3.0, v[3], v[4], v[5], v[6], v[7], v[8]);
  if (got != expected) { printf("FAIL nine values across registers and stack: %llx, expected %llx\n", (unsigned long long)got, (unsigned long long)expected); failures++; }
  JytStr picked = hey_str_abi_pick(1, v[0], 2.5f, v[2]);
  if (memcmp(&picked, &v[2], sizeof picked) != 0) { printf("FAIL pick second\n"); failures++; }
  picked = hey_str_abi_pick(2, v[1], 2.5f, v[2]);
  if (memcmp(&picked, &v[1], sizeof picked) != 0) { printf("FAIL pick first\n"); failures++; }
  printf("hey_str_abi: %s\n", failures ? "FAIL" : "PASS");
  return failures ? 1 : 0;
}
