/* The callee half of the JytStr target C ABI test (test/gate_hey_str.sh). Compiled on its own, by a different C
 * compiler when one is installed, and linked with jyt_str_abi_caller.c: a JytStr passed or returned by value must
 * arrive intact across separately compiled code, in registers and, once the argument registers run out, on the
 * stack. Only the header's inline helpers are used, so no runtime is linked. */
#include "jyt_str.h"
#include "jyt_runtime.h"

JytStr hey_str_abi_echo(JytStr s) { return s; }

/* Nine JytStr arguments (18 eightbytes) and a double between them: the later ones go on the stack. */
uint64_t hey_str_abi_mix(JytStr a, JytStr b, JytStr c, double scale, JytStr d, JytStr e, JytStr f, JytStr g,
                         JytStr h, JytStr i) {
  const JytStr all[9] = {a, b, c, d, e, f, g, h, i};
  uint64_t total = (uint64_t)scale;
  for (int k = 0; k < 9; k++) {
    total = total * 31u + jyt_str_length(&all[k]);
    total = total * 31u + jyt_str_prefix(&all[k]);
    total = total * 31u + (uint64_t)jyt_str_class(&all[k]);
    total = total * 31u + (unsigned char)jyt_str_data(&all[k])[jyt_str_length(&all[k]) - 1];
  }
  return total;
}

/* Returns its second String when WHICH is odd, else its first, after an int and before a float. */
JytStr hey_str_abi_pick(int which, JytStr first, float weight, JytStr second) {
  (void)weight;
  return (which & 1) ? second : first;
}
