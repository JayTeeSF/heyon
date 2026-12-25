#include <signal.h>
#include <stdio.h>
#include <unistd.h>

int main(int argc, char **argv) {
  if (argc < 2) {
    fprintf(stderr, "usage: ignore_sigchld_exec APP [ARG...]\n");
    return 2;
  }
  if (signal(SIGCHLD, SIG_IGN) == SIG_ERR) {
    perror("signal");
    return 3;
  }
  execv(argv[1], &argv[1]);
  perror("execv");
  return 4;
}
