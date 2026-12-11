/* The callee half of the HeyStr target C ABI test (test/gate_hey_str.sh). Compiled on its own, by a different C
 * compiler when one is installed, and linked with hey_str_abi_caller.c: a HeyStr passed or returned by value must
 * arrive intact across separately compiled code, in registers and, once the argument registers run out, on the
 * stack. Only the header's inline helpers are used, so no runtime is linked. */
#include "hey_str.h"
#include "hey_runtime.h"

HeyStr hey_str_abi_echo(HeyStr s) { return s; }

/* Nine HeyStr arguments (18 eightbytes) and a double between them: the later ones go on the stack. */
uint64_t hey_str_abi_mix(HeyStr a, HeyStr b, HeyStr c, double scale, HeyStr d, HeyStr e, HeyStr f, HeyStr g,
                         HeyStr h, HeyStr i) {
  const HeyStr all[9] = {a, b, c, d, e, f, g, h, i};
  uint64_t total = (uint64_t)scale;
  for (int k = 0; k < 9; k++) {
    total = total * 31u + hey_str_length(&all[k]);
    total = total * 31u + hey_str_prefix(&all[k]);
    total = total * 31u + (uint64_t)hey_str_class(&all[k]);
    total = total * 31u + (unsigned char)hey_str_data(&all[k])[hey_str_length(&all[k]) - 1];
  }
  return total;
}

/* Returns its second String when WHICH is odd, else its first, after an int and before a float. */
HeyStr hey_str_abi_pick(int which, HeyStr first, float weight, HeyStr second) {
  (void)weight;
  return (which & 1) ? second : first;
}
