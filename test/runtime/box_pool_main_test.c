/* Which box list a thread uses, without thread-local storage (Darwin), linked as the runtime's own source.
 *   main     boxing and dropping values on the main thread finds the main thread's list without asking the
 *            thread-specific key (a library call per box)
 *   agree    the main thread's answer is always the list its key holds
 *   thread   another thread still gets its own list from its key, never the main thread's */
#include <pthread.h>
static unsigned long box_key_lookups;
static pthread_key_t *box_key_watched;
static void *counting_getspecific(pthread_key_t key) {
  if (box_key_watched && key == *box_key_watched) box_key_lookups++;
  return pthread_getspecific(key);
}
#define pthread_getspecific counting_getspecific
#include "../../runtime/jyt_runtime_bundle.c"
#undef pthread_getspecific

#include <stdio.h>

static int failures = 0;
#define CHECK(cond, ...) do { if (!(cond)) { printf("box_pool_main=RED "); printf(__VA_ARGS__); putchar('\n'); failures++; } } while (0)

static void box_and_drop(int count) {
  for (int i = 0; i < count; i++) {
    JytValue value;
    value.kind = JYT_INT;
    value.as.int_value = i;
    jyt_llvm_release_value_ptr(jyt_llvm_box_value(value));
  }
}

static void *other_thread(void *arg) {
  (void)arg;
  box_and_drop(16);
  JytBoxPool *pool = jyt_box_pool_current(0);
  CHECK(pool != NULL && pool != &jyt_box_pool_main, "case=thread pool=%p main=%p", (void *)pool, (void *)&jyt_box_pool_main);
  CHECK(pool == pthread_getspecific(jyt_box_pool_key), "case=thread pool differs from its key");
  return NULL;
}

int main(void) {
  jyt_runtime_init();
  if (!jyt_box_pool_current(1)) { puts("box_pool_main=SKIP reason=box-reuse-off"); return 0; }
  box_key_watched = &jyt_box_pool_key;
  box_and_drop(16);
  CHECK(jyt_box_pool_current(0) == pthread_getspecific(jyt_box_pool_key), "case=agree main answer differs from its key");
  int cases = 2;
#if defined(__APPLE__)
  box_key_lookups = 0;
  box_and_drop(1000);
  CHECK(box_key_lookups == 0, "case=main key_lookups=%lu for 1000 boxes", box_key_lookups);
  cases++;
#endif
  pthread_t thread;
  pthread_create(&thread, NULL, other_thread, NULL);
  pthread_join(thread, NULL);
  CHECK(jyt_box_pool_current(0) == &jyt_box_pool_main, "case=agree main lost its list");
  jyt_runtime_shutdown();
  if (failures) return 1;
  printf("box_pool_main=PASS cases=%d\n", cases);
  return 0;
}
