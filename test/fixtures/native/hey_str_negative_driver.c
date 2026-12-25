/* HeyStr negative controls (runtime/hey_str.h, docs/agents/hey-str.md), driven by test/gate_hey_str.sh. Each BAD
 * mode breaks one lifetime or layout rule of the String contract on purpose, and the sanitizer it names must stop
 * the run; its SAFE twin follows the rule and must run clean. A detector that does not catch the bad mode, or flags
 * the safe one, is not a detector for that rule. */
#include "hey_str.h"
#include "hey_runtime.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static volatile char sink;

static void read_all(const HeyStr *s) {
  const char *data = hey_str_data(s);
  for (size_t i = 0; i < hey_str_length(s); i++) sink = data[i];
}

/* A BORROWED view must not outlive its parent: promote it first. */
static int view_after_parent_release(int bad) {
  HeyStr parent = hey_str_from_bytes("a parent String long enough to own a block", 42);
  HeyStr view = hey_str_slice(&parent, 2, 30);
  HeyStr kept = hey_str_to_owned(&view);
  hey_str_release(&parent);
  read_all(bad ? &view : &kept);
  hey_str_release(&kept);
  return 0;
}

/* Growing a unique block in place may move it: a view into it must not be live across the append. */
static int view_after_growth(int bad) {
  HeyStr s = hey_str_from_bytes("a unique String about to grow", 29);
  HeyStr view = hey_str_slice(&s, 1, 20);
  HeyStr kept = hey_str_to_owned(&view);
  char more[4096];
  memset(more, 'g', sizeof more);
  hey_str_append(&s, more, sizeof more);
  read_all(bad ? &view : &kept);
  hey_str_release(&kept);
  hey_str_release(&s);
  return 0;
}

/* A copied value is a new reference only after a retain. */
static int double_release(int bad) {
  HeyStr s = hey_str_from_bytes("a String released one time too many", 36);
  HeyStr copy = s;
  if (!bad) hey_str_retain(&copy);
  hey_str_release(&s);
  hey_str_release(&copy);
  return 0;
}

/* A HeyStr is 8-byte aligned; a value read from a misaligned address is undefined behaviour. */
static int misaligned_value(int bad) {
  _Alignas(16) unsigned char storage[64];
  HeyStr s = hey_str_from_bytes("short", 5);
  unsigned char *at = storage + (bad ? 4 : 8);
  memcpy(at, &s, sizeof s);
  const HeyStr *p = (const HeyStr *)(void *)at;
  sink = (char)hey_str_length(p);
  return 0;
}

/* A String VALUE belongs to one actor; sending one shares the block through a retained copy, never the variable. */
static HeyStr shared_variable;
static void *append_to_shared_variable(void *raw) {
  (void)raw;
  for (int i = 0; i < 200; i++) hey_str_append(&shared_variable, "x", 1);
  return NULL;
}
static void *append_to_own_copy(void *raw) {
  HeyStr mine = *(HeyStr *)raw; /* a reference the sender retained for this receiver */
  for (int i = 0; i < 200; i++) hey_str_append(&mine, "x", 1);
  hey_str_release(&mine);
  return NULL;
}
static int unsynchronized_share(int bad) {
  shared_variable = hey_str_from_bytes("a String two threads will extend", 32);
  HeyStr copies[2] = {shared_variable, shared_variable};
  pthread_t threads[2];
  for (int t = 0; t < 2; t++) {
    if (!bad) hey_str_retain(&copies[t]);
    pthread_create(&threads[t], NULL, bad ? append_to_shared_variable : append_to_own_copy, &copies[t]);
  }
  for (int t = 0; t < 2; t++) pthread_join(threads[t], NULL);
  if (!bad) hey_str_release(&shared_variable);
  return 0;
}

int main(int argc, char **argv) {
  if (argc != 3 || (strcmp(argv[2], "bad") != 0 && strcmp(argv[2], "safe") != 0)) {
    fprintf(stderr, "usage: %s view_after_parent_release|view_after_growth|double_release|misaligned_value|unsynchronized_share bad|safe\n", argv[0]);
    return 2;
  }
  int bad = strcmp(argv[2], "bad") == 0;
  hey_runtime_init();
  if (strcmp(argv[1], "view_after_parent_release") == 0) return view_after_parent_release(bad);
  if (strcmp(argv[1], "view_after_growth") == 0) return view_after_growth(bad);
  if (strcmp(argv[1], "double_release") == 0) return double_release(bad);
  if (strcmp(argv[1], "misaligned_value") == 0) return misaligned_value(bad);
  if (strcmp(argv[1], "unsynchronized_share") == 0) return unsynchronized_share(bad);
  fprintf(stderr, "unknown mode %s\n", argv[1]);
  return 2;
}
