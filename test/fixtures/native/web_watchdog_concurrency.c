/* Repeated handler transitions and thread exits exercise watchdog snapshots and slot reuse.
 * This translation unit delays label copies to exercise a handler transition during a snapshot;
 * it adds no synchronization edge and makes TSan observe the former check-then-copy race. */
#if defined(__APPLE__)
#define _DARWIN_C_SOURCE 1
#endif
#if defined(__linux__)
#define _DEFAULT_SOURCE 1
#endif
#define _POSIX_C_SOURCE 200809L
#include <string.h>
#include <sched.h>
#include <stdio.h>
#include <stdarg.h>
static void *snapshot_copy(void *destination, const void *source, size_t length);
static int label_format(char *destination, size_t size, const char *format, ...);
#pragma push_macro("memcpy")
#undef memcpy
#define memcpy snapshot_copy
#pragma push_macro("snprintf")
#undef snprintf
#define snprintf label_format
#include "hey_runtime_bundle.c"
#undef snprintf
#pragma pop_macro("snprintf")
#undef memcpy
#pragma pop_macro("memcpy")
#include <assert.h>

static _Atomic unsigned int snapshot_copies;

static int is_label(const void *pointer) {
  for (HeyWebWatchSlot *slot = atomic_load_explicit(&hey_web_watch_slots, memory_order_acquire); slot; slot = slot->next)
    if (pointer == slot->label) return 1;
  return 0;
}

/* Keep the same formatting/write boundary while making libc's label writes visible to TSan. */
static int label_format(char *destination, size_t size, const char *format, ...) {
  va_list arguments;
  va_start(arguments, format);
  int result;
  if (!strcmp(format, "%s %s") && is_label(destination)) {
    char label[128];
    assert(size == sizeof(label));
    result = vsnprintf(label, sizeof(label), format, arguments);
    volatile char *output = destination;
    for (size_t i = 0; i <= strlen(label); ++i) output[i] = label[i];
  } else result = vsnprintf(destination, size, format, arguments);
  va_end(arguments);
  return result;
}

static void *snapshot_copy(void *destination, const void *source, size_t length) {
  if (is_label(source)) {
    atomic_fetch_add_explicit(&snapshot_copies, 1, memory_order_relaxed);
    struct timespec pause = {0, 1000000};
    nanosleep(&pause, NULL);
    const volatile unsigned char *input = source;
    unsigned char *output = destination;
    for (size_t i = 0; i < length; ++i) output[i] = input[i];
    return destination;
  }
  return memcpy(destination, source, length);
}

static _Atomic int start_workers;

static void *worker(void *argument) {
  long id = (long)(intptr_t)argument;
  char text[128];
  snprintf(text, sizeof(text), "{\"method\":\"GET\",\"path\":\"/worker-%ld-a\"}", id);
  HeyValue a = hey_json_parse(hey_string(text));
  snprintf(text, sizeof(text), "{\"method\":\"POST\",\"path\":\"/worker-%ld-b\"}", id);
  HeyValue b = hey_json_parse(hey_string(text));
  while (!atomic_load_explicit(&start_workers, memory_order_acquire)) sched_yield();
  for (int iteration = 0; iteration < 80; ++iteration) {
    HeyWebWatchSlot *slot = hey_web_watch_begin(iteration & 1 ? a : b);
    assert(slot);
    /* Keep some handlers above the 1 ms test threshold; transition others immediately. */
    if (iteration % 3 == 0) {
      struct timespec pause = {0, 2000000};
      nanosleep(&pause, NULL);
    } else sched_yield();
    hey_web_watch_end(slot);
  }
  hey_value_release(a); hey_value_release(b);
  return NULL;
}

int main(void) {
  hey_runtime_init();
  pthread_t watcher;
  assert(hey_web_watchdog_start(&watcher));
  for (long batch = 0; batch < 12; ++batch) {
    pthread_t threads[4];
    atomic_store_explicit(&start_workers, 0, memory_order_release);
    for (long i = 0; i < 4; ++i) assert(!pthread_create(&threads[i], NULL, worker, (void *)(intptr_t)(batch * 4 + i)));
    atomic_store_explicit(&start_workers, 1, memory_order_release);
    for (int i = 0; i < 4; ++i) assert(!pthread_join(threads[i], NULL));
  }
  hey_web_watchdog_stop(watcher);
  assert(atomic_load_explicit(&snapshot_copies, memory_order_relaxed) > 0);
  hey_runtime_shutdown();
  puts("web_watchdog_concurrency=PASS threads=48 transitions=3840");
  return 0;
}
