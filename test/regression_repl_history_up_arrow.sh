#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
mkdir -p build
cat > build/repl_history_up_arrow_harness.c <<'C'
#define _XOPEN_SOURCE 600
#define _POSIX_C_SOURCE 200809L
#include <errno.h>
#include <fcntl.h>
#ifdef __APPLE__
#include <util.h>
#else
#include <pty.h>
#endif
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

static int append_some(int fd, char *output, size_t *used, size_t cap) {
  fd_set rfds;
  FD_ZERO(&rfds);
  FD_SET(fd, &rfds);
  struct timeval tv;
  tv.tv_sec = 5;
  tv.tv_usec = 0;
  int ready = select(fd + 1, &rfds, NULL, NULL, &tv);
  if (ready < 0 && errno == EINTR) return 1;
  if (ready <= 0) return 0;
  if (*used + 1 >= cap) return 0;
  ssize_t n = read(fd, output + *used, cap - *used - 1);
  if (n <= 0) return 0;
  *used += (size_t)n;
  output[*used] = '\0';
  return 1;
}

static int count_line_prompts(const char *text) {
  int count = 0;
  const char *p = text;
  while ((p = strstr(p, "hey> ")) != NULL) {
    if (p == text || p[-1] == '\n') count++;
    p += 5;
  }
  return count;
}

static int wait_for_prompt_count(int fd, char *output, size_t *used, size_t cap, int expected) {
  for (;;) {
    if (count_line_prompts(output) >= expected) return 1;
    if (!append_some(fd, output, used, cap)) return 0;
  }
}

static int write_all(int fd, const char *input) {
  size_t len = strlen(input);
  size_t off = 0;
  while (off < len) {
    ssize_t n = write(fd, input + off, len - off);
    if (n < 0 && errno == EINTR) continue;
    if (n <= 0) return 0;
    off += (size_t)n;
  }
  return 1;
}

static int count_exact_output_lines(const char *text, const char *needle) {
  int count = 0;
  size_t needle_len = strlen(needle);
  const char *p = text;
  while ((p = strstr(p, needle)) != NULL) {
    char before = (p == text) ? '\n' : p[-1];
    char after = p[needle_len];
    if ((before == '\n' || before == '\r') && (after == '\n' || after == '\r')) count++;
    p += needle_len;
  }
  return count;
}

int main(void) {
  int master = -1;
  pid_t child = forkpty(&master, NULL, NULL, NULL);
  if (child < 0) { perror("forkpty"); return 2; }
  if (child == 0) {
    execl("./bin/jayotee", "./bin/jayotee", (char *)NULL);
    _exit(127);
  }

  char output[131072];
  size_t used = 0;
  output[0] = '\0';
  int prompts = 1;

  if (!wait_for_prompt_count(master, output, &used, sizeof(output), prompts)) goto fail;
  if (!write_all(master, "let answer = 41\n")) goto fail;
  if (!wait_for_prompt_count(master, output, &used, sizeof(output), ++prompts)) goto fail;
  if (!write_all(master, "says answer\n")) goto fail;
  if (!wait_for_prompt_count(master, output, &used, sizeof(output), ++prompts)) goto fail;
  if (!write_all(master, "\033[A\n")) goto fail;
  if (!wait_for_prompt_count(master, output, &used, sizeof(output), ++prompts)) goto fail;
  if (!write_all(master, "says 13\033[D2\n")) goto fail;
  if (!wait_for_prompt_count(master, output, &used, sizeof(output), ++prompts)) goto fail;
  if (!write_all(master, "says 56\033\033h\033hi4\n")) goto fail;
  if (!wait_for_prompt_count(master, output, &used, sizeof(output), ++prompts)) goto fail;
  if (!write_all(master, "quit\n")) goto fail;

  int status = 0;
  waitpid(child, &status, 0);
  if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) goto fail;
  int forty_ones = count_exact_output_lines(output, "41");
  int one_two_three = count_exact_output_lines(output, "123");
  int four_five_six = count_exact_output_lines(output, "456");
  if (forty_ones < 2 || one_two_three < 1 || four_five_six < 1) {
    fprintf(stderr, "interactive REPL history/editing smoke failed\n41=%d 123=%d 456=%d prompts=%d\n--- output ---\n%s\n", forty_ones, one_two_three, four_five_six, count_line_prompts(output), output);
    return 1;
  }
  printf("repl history and vim line editing smoke ok\n");
  return 0;

fail:
  if (child > 0) kill(child, SIGKILL);
  waitpid(child, NULL, 0);
  fprintf(stderr, "repl history/vim smoke failed\nprompts=%d\n--- output ---\n%s\n", count_line_prompts(output), output);
  return 1;
}

C
libs=""
case "$(uname -s 2>/dev/null || true)" in Linux*) libs="-lutil" ;; esac
cc -O0 -g -Wall -Wextra -Werror -std=c11 build/repl_history_up_arrow_harness.c -o build/repl_history_up_arrow_harness $libs
build/repl_history_up_arrow_harness
