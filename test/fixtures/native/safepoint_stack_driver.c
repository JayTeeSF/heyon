/* Owner B's half of the safepoint contract, driven the way owner G's lowering will call it: every function
 * entry compares its frame address with the thread's jyt_unit_guard and takes jyt_safepoint_slow(site) when
 * below it. A stack about to overflow becomes an ordinary runtime error at that safe point.
 *   unit      a thread with a small stack recurses inside a recovery point: the overflow comes back as the
 *             error "stack overflow", only that unit ends, and the thread keeps working afterwards.
 *   main      the main thread recurses with no recovery point: the process fails fast (hey error, exit 70).
 *   spurious  a slow-path call with nothing to report returns.
 *   timeout   a unit whose deadline passes fails with "timeout" at its next safepoint (the watchdog sets the
 *             reason and raises the guard); a sibling thread polling the same safepoints is untouched; the
 *             thread runs a unit that finishes inside its deadline, and a deadline that passes after its unit
 *             ended flags nothing. */
#define _POSIX_C_SOURCE 200809L
#include "jyt_runtime.h"
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <stdatomic.h>
#include <time.h>

static long depth_reached = 0;

static __attribute__((noinline)) long recurse(long depth) {
  volatile char frame[256];
  frame[0] = (char)depth;
  if ((uintptr_t)__builtin_frame_address(0) < jyt_unit_guard) jyt_safepoint_slow(7);
  depth_reached = depth;
  if (depth > 100000000) return frame[0];
  return recurse(depth + 1) + frame[0];
}

static __attribute__((noinline)) long recurse_bounded(long depth, long limit) {
  volatile signed char frame[256];
  frame[0] = (signed char)depth;
  if ((uintptr_t)__builtin_frame_address(0) < jyt_unit_guard) jyt_safepoint_slow(7);
  if (depth >= limit) return frame[0];
  return recurse_bounded(depth + 1, limit) + frame[0];
}

static int recurse_in_unit(void) {
  JytRuntimeRecovery recovery;
  jyt_runtime_recovery_push(&recovery);
  if (JYT_RUNTIME_RECOVERY_MARK(&recovery) != 0) {
    jyt_runtime_recovery_pop(&recovery, 1);
    const char *message = jyt_runtime_last_error_message();
    return message && strstr(message, "stack overflow") ? 1 : 2;
  }
  recurse(0);
  jyt_runtime_recovery_pop(&recovery, 0);
  return 0;
}

static void *unit_thread(void *arg) {
  int *result = (int *)arg;
  jyt_safepoint_thread_start();
  jyt_runtime_error_silence_push();
  int first = recurse_in_unit();
  long first_depth = depth_reached;
  int second = recurse_in_unit();
  jyt_runtime_error_silence_pop();
  *result = (first == 1 && second == 1 && first_depth > 100) ? 0 : 1;
  if (*result) fprintf(stderr, "unit: first=%d second=%d depth=%ld\n", first, second, first_depth);
  return NULL;
}

/* A loop with one back-edge safepoint, as G lowers it. Gives up after 5 s so a missing watchdog fails. */
static long now_ms(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (long)ts.tv_sec * 1000L + ts.tv_nsec / 1000000L;
}

static __attribute__((noinline)) long spin(long iterations) {
  volatile long count = 0;
  long start = now_ms();
  for (long i = 0; iterations < 0 || i < iterations; i++) {
    if ((uintptr_t)__builtin_frame_address(0) < jyt_unit_guard) jyt_safepoint_slow(9);
    count++;
    if ((i & 0xfffff) == 0 && now_ms() - start > 5000) return -1;
  }
  return count;
}

/* 1: failed with timeout; 0: finished; 2: another error; 3: never stopped. */
static int timed_unit(unsigned long long timeout_ns, long iterations, long *elapsed_ms) {
  JytRuntimeRecovery recovery;
  void *volatile deadline = NULL;
  long start = now_ms();
  jyt_runtime_recovery_push(&recovery);
  if (JYT_RUNTIME_RECOVERY_MARK(&recovery) != 0) {
    jyt_runtime_recovery_pop(&recovery, 1);
    jyt_unit_deadline_end(deadline);
    if (elapsed_ms) *elapsed_ms = now_ms() - start;
    const char *message = jyt_runtime_last_error_message();
    return message && strstr(message, "timeout") ? 1 : 2;
  }
  deadline = jyt_unit_deadline_begin(timeout_ns);
  long done = spin(iterations);
  jyt_unit_deadline_end(deadline);
  jyt_runtime_recovery_pop(&recovery, 0);
  if (elapsed_ms) *elapsed_ms = now_ms() - start;
  return done < 0 ? 3 : 0;
}

static volatile int sibling_stop = 0;

static void *sibling_thread(void *arg) {
  long *polls = (long *)arg;
  jyt_safepoint_thread_start();
  while (!sibling_stop) *polls += spin(100000) > 0;
  return NULL;
}

static void *timeout_thread(void *arg) {
  int *result = (int *)arg;
  jyt_safepoint_thread_start();
  jyt_runtime_error_silence_push();
  long elapsed = 0;
  int runaway = timed_unit(50000000ULL, -1, &elapsed);
  int within = timed_unit(10000000000ULL, 1000000, NULL);
  int quick = timed_unit(20000000ULL, 1000, NULL);
  struct timespec pause = {0, 80000000L};
  nanosleep(&pause, NULL);
  int after = timed_unit(0, 1000000, NULL);
  jyt_runtime_error_silence_pop();
  *result = (runaway == 1 && elapsed >= 50 && elapsed < 2000 && within == 0 && quick == 0 && after == 0 &&
             atomic_load(&jyt_unit_reason) == JYT_UNIT_REASON_NONE) ? 0 : 1;
  if (*result) fprintf(stderr, "timeout: runaway=%d elapsed=%ldms within=%d quick=%d after=%d\n", runaway, elapsed, within, quick, after);
  return NULL;
}

int main(int argc, char **argv) {
  jyt_runtime_init();
  const char *mode = argc > 1 ? argv[1] : "unit";
  if (strcmp(mode, "unit") == 0) {
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 512 * 1024);
    pthread_t thread;
    int result = 1;
    if (pthread_create(&thread, &attr, unit_thread, &result) != 0) return 3;
    pthread_join(thread, NULL);
    if (result != 0) return 1;
    puts("safepoint_unit=PASS overflow=stack overflow recovered=2 thread=continued");
    return 0;
  }
  if (strcmp(mode, "main") == 0) {
    puts("before");
    recurse(0);
    puts("unreachable");
    return 0;
  }
  if (strcmp(mode, "spurious") == 0) {
    jyt_safepoint_slow(1);
    puts("safepoint_spurious=PASS");
    return 0;
  }
  if (strcmp(mode, "main_headroom") == 0) {
    uintptr_t frame = (uintptr_t)__builtin_frame_address(0);
    uintptr_t guard = atomic_load(&jyt_unit_guard);
    if (guard != 0 && (frame <= guard || frame - guard < (uintptr_t)(2 * 1024 * 1024))) {
      fprintf(stderr, "main_headroom: guard too close frame=%p guard=%p\n", (void *)frame, (void *)guard);
      return 1;
    }
    long acc = recurse_bounded(0, 2000);
    printf("safepoint_main_headroom=PASS acc=%ld\n", acc);
    return 0;
  }
if (strcmp(mode, "timeout") == 0) {
  pthread_t sibling, unit;
  long polls = 0;
  int result = 1;
  if (pthread_create(&sibling, NULL, sibling_thread, &polls) != 0) return 3;
  if (pthread_create(&unit, NULL, timeout_thread, &result) != 0) return 3;
  pthread_join(unit, NULL);
  sibling_stop = 1;
  pthread_join(sibling, NULL);
  if (result != 0 || polls == 0) return 1;
  puts("safepoint_timeout=PASS unit=timeout sibling=untouched late_deadline=ignored");
  return 0;
}
  return 2;
}
