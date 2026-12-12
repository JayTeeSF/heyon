#include "jyt_runtime.h"

/* The runtime must know its canonical String value before defining a box.
   This translation unit deliberately does not depend on an include order. */
_Static_assert(sizeof(JytStr) == 16, "runtime exposes the canonical String carrier");
_Static_assert(_Alignof(JytStr) == 8, "runtime exposes String alignment");

int main(void) {
  JytStr empty = jyt_str_empty();
  return jyt_str_length(&empty) != 0;
}
