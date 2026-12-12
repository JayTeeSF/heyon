/* Stack overflow is a clean failure. Linked as the runtime's own source, after jyt_runtime_init:
 *   overflow  unbounded recursion stops with "hey: stack overflow" on stderr and exit status 70, as other
 *             runtime failures do, instead of dying by SIGSEGV
 *   wild      a fault anywhere else keeps its old behaviour: the process dies by SIGSEGV */
#include "../../runtime/jyt_runtime_bundle.c"

#include <stdio.h>

static long recurse(long depth) {
  volatile char frame[256];
  frame[0] = (char)depth;
  return recurse(depth + 1) + frame[0];
}

int main(int argc, char **argv) {
  jyt_runtime_init();
  if (argc > 1 && strcmp(argv[1], "wild") == 0) {
    volatile int *wild = (volatile int *)(uintptr_t)16;
    return *wild;
  }
  return (int)recurse(0);
}
