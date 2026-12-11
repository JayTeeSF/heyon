/* The caller half of the HeyStr target C ABI test: see hey_str_abi_callee.c. */
#include "hey_str.h"
#include "hey_runtime.h"

#include <stdio.h>
#include <string.h>

HeyStr hey_str_abi_echo(HeyStr s);
uint64_t hey_str_abi_mix(HeyStr a, HeyStr b, HeyStr c, double scale, HeyStr d, HeyStr e, HeyStr f, HeyStr g,
                         HeyStr h, HeyStr i);
HeyStr hey_str_abi_pick(int which, HeyStr first, float weight, HeyStr second);

static const char text[] = "an ABI test buffer, long enough for BORROWED views of several lengths";

/* Values made by hand from the frozen layout: no runtime is linked. */
static HeyStr make(size_t start, size_t length) {
  HeyStr s = hey_str_empty();
  s.length = (uint32_t)length;
  if (length <= HEY_STR_INLINE_MAX) {
    memcpy(s.bytes, text + start, length);
  } else {
    memcpy(s.bytes, text + start, 4);
    uint64_t word = hey_str_word_pack((uintptr_t)(text + start), HEY_STR_BORROWED);
    memcpy(s.bytes + 4, &word, sizeof word);
  }
  return s;
}

int main(void) {
  int failures = 0;
  static const size_t lengths[] = {1, 11, 12, 13, 40};
  for (size_t k = 0; k < sizeof lengths / sizeof lengths[0]; k++) {
    HeyStr s = make(k, lengths[k]);
    HeyStr back = hey_str_abi_echo(s);
    if (memcmp(&s, &back, sizeof s) != 0) { printf("FAIL echo of %zu bytes\n", lengths[k]); failures++; }
  }
  HeyStr v[9];
  for (int k = 0; k < 9; k++) v[k] = make((size_t)k * 3, k % 2 ? 7u + (size_t)k : 13u + (size_t)k * 4);
  uint64_t expected = 3;
  for (int k = 0; k < 9; k++) {
    expected = expected * 31u + hey_str_length(&v[k]);
    expected = expected * 31u + hey_str_prefix(&v[k]);
    expected = expected * 31u + (uint64_t)hey_str_class(&v[k]);
    expected = expected * 31u + (unsigned char)hey_str_data(&v[k])[hey_str_length(&v[k]) - 1];
  }
  uint64_t got = hey_str_abi_mix(v[0], v[1], v[2], 3.0, v[3], v[4], v[5], v[6], v[7], v[8]);
  if (got != expected) { printf("FAIL nine values across registers and stack: %llx, expected %llx\n", (unsigned long long)got, (unsigned long long)expected); failures++; }
  HeyStr picked = hey_str_abi_pick(1, v[0], 2.5f, v[2]);
  if (memcmp(&picked, &v[2], sizeof picked) != 0) { printf("FAIL pick second\n"); failures++; }
  picked = hey_str_abi_pick(2, v[1], 2.5f, v[2]);
  if (memcmp(&picked, &v[1], sizeof picked) != 0) { printf("FAIL pick first\n"); failures++; }
  printf("hey_str_abi: %s\n", failures ? "FAIL" : "PASS");
  return failures ? 1 : 0;
}
