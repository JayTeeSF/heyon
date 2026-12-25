#include "hey_runtime.h"

/* The runtime must know its canonical String value before defining a box.
   This translation unit deliberately does not depend on an include order. */
_Static_assert(sizeof(HeyStr) == 16, "runtime exposes the canonical String carrier");
_Static_assert(_Alignof(HeyStr) == 8, "runtime exposes String alignment");

int main(void) {
  HeyStr empty = hey_str_empty();
  return hey_str_length(&empty) != 0;
}
