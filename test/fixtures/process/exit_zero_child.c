#include <stdio.h>

int main(void) {
  if (fputs("inherited-child-ok", stdout) == EOF) return 2;
  return fflush(stdout) == 0 ? 0 : 3;
}
