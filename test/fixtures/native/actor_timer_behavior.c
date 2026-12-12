#define _POSIX_C_SOURCE 200809L
#include "jyt_runtime.h"
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* Real public pooled-actor ABI. This qualifies runtime behavior only.
 * The one-worker overlap control proves 96 suspended turns coexist. Other
 * worker counts prove 96 total parks, without a per-worker occupancy claim. */
enum { N = 96 };
typedef struct {
  unsigned id;
  unsigned delay_ms;
  uint64_t started, due, woke;
  unsigned entry_rank;
  unsigned wake_rank;
  atomic_uint visits;
} Sleep;
static Sleep sleeps[N];
static atomic_uint entered, resumed, flush_seen, failed;
static JytValue flush_target;

static JytValue spawn_pooled_record(const char *name, JytRecordActorStepFn step) {
  JytValue *box = jyt_llvm_actor_spawn_record_values(name, step, 0, 0, NULL);
  JytValue out = jyt_value_clone(*box);
  jyt_llvm_release_value_ptr(box);
  return out;
}

static uint64_t now_ns(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return (uint64_t)t.tv_sec * 1000000000ULL + (uint64_t)t.tv_nsec;
}

static long sleeper(JytValue *boxed_msg) {
  JytValue message = boxed_msg ? *boxed_msg : jyt_nil();
  if (message.kind != JYT_INT || message.as.int_value < 0 || message.as.int_value >= N) {
    atomic_store(&failed, 1);
    jyt_llvm_release_value_ptr(boxed_msg);
    return 0;
  }
  Sleep *s = &sleeps[message.as.int_value];
  jyt_llvm_release_value_ptr(boxed_msg);
  if (atomic_fetch_add(&s->visits, 1) != 0) atomic_store(&failed, 1);
  s->started = now_ns();
  s->due = s->started + (uint64_t)s->delay_ms * 1000000ULL;
  s->entry_rank = atomic_fetch_add(&entered, 1);
  jyt_sleep_ms(jyt_int(s->delay_ms));
  s->woke = now_ns();
  s->wake_rank = atomic_fetch_add(&resumed, 1);
  if (s->woke < s->due) atomic_store(&failed, 1);
  return 0;
}

static long flush_receiver(JytValue *message) {
  jyt_llvm_release_value_ptr(message);
  atomic_store(&flush_seen, 1);
  return 0;
}

static long flush_sender(JytValue *message) {
  jyt_llvm_release_value_ptr(message);
  jyt_actor_send_value(flush_target, jyt_int(1));
  jyt_sleep_ms(jyt_int(200));
  if (!atomic_load(&flush_seen)) atomic_store(&failed, 1);
  return 0;
}

int main(int argc, char **argv) {
  if (argc != 2 || (strcmp(argv[1], "order") && strcmp(argv[1], "stop") &&
                    strcmp(argv[1], "shutdown") && strcmp(argv[1], "flush"))) return 2;
  jyt_runtime_init();
  if (!strcmp(argv[1], "flush")) {
    flush_target = spawn_pooled_record("flush_receiver", flush_receiver);
    JytValue source = spawn_pooled_record("flush_sender", flush_sender);
    jyt_actor_send_value(source, jyt_int(1));
    jyt_actor_join_value(source);
    jyt_actor_join_value(flush_target);
    jyt_value_release(source);
    jyt_value_release(flush_target);
    jyt_runtime_shutdown();
    if (atomic_load(&failed) || !atomic_load(&flush_seen) || jyt_runtime_error_count()) return 1;
    puts("PASS flush before sleeping turn resumes");
    return 0;
  }
  JytValue actors[N];
  for (unsigned i = 0; i < N; i++) {
    sleeps[i].id = i;
    sleeps[i].delay_ms = 150 + ((i * 37) % N) * 3;
    actors[i] = spawn_pooled_record("timer_behavior", sleeper);
  }
  for (unsigned i = 0; i < N; i++) jyt_actor_send_value(actors[i], jyt_int(i));
  uint64_t wait_end = now_ns() + 2000000000ULL;
  while (atomic_load(&entered) < N && now_ns() < wait_end) {
    struct timespec pause = {0, 1000000};
    nanosleep(&pause, NULL);
  }
  if (atomic_load(&entered) != N) {
    fprintf(stderr, "not all sleeping turns entered: %u\n", atomic_load(&entered));
    return 1;
  }
  if (atomic_load(&resumed) != 0) {
    fprintf(stderr, "overlap precondition failed: a turn resumed before all96 entered\n");
    return 1;
  }
  if (!strcmp(argv[1], "stop")) jyt_actor_stop_value(actors[N / 2]);
  if (!strcmp(argv[1], "shutdown")) jyt_runtime_shutdown();
  else {
    for (unsigned i = 0; i < N; i++) jyt_actor_join_value(actors[i]);
    jyt_runtime_shutdown();
  }
  for (unsigned i = 0; i < N; i++) jyt_value_release(actors[i]);
  if (atomic_load(&failed) || atomic_load(&resumed) != N || jyt_runtime_error_count()) {
    fprintf(stderr, "timer checks failed: failed=%u resumed=%u errors=%d\n",
            atomic_load(&failed), atomic_load(&resumed), jyt_runtime_error_count());
    return 1;
  }
  if (!strcmp(argv[1], "order") && atoi(getenv("JYT_WORKERS") ? getenv("JYT_WORKERS") : "0") == 1) {
    unsigned entry_order[N];
    uint64_t first_wake = UINT64_MAX;
    for (unsigned i = 0; i < N; i++) {
      entry_order[sleeps[i].entry_rank] = i;
      if (sleeps[i].woke < first_wake) first_wake = sleeps[i].woke;
    }
    unsigned separated_pairs = 0;
    for (unsigned a = 0; a < N; a++) {
      unsigned rank = sleeps[a].entry_rank;
      uint64_t parked_by = rank + 1 < N ? sleeps[entry_order[rank + 1]].started : first_wake;
      uint64_t upper_due = parked_by + (uint64_t)sleeps[a].delay_ms * 1000000ULL;
      for (unsigned b = 0; b < N; b++) {
        if (upper_due < sleeps[b].due) {
          separated_pairs++;
          if (sleeps[a].wake_rank > sleeps[b].wake_rank) {
            fprintf(stderr, "deadline inversion: actor%u before earlier actor%u\n", b, a);
            return 1;
          }
        }
      }
    }
    if (separated_pairs < N) {
      fprintf(stderr, "insufficient separated deadlines: %u\n", separated_pairs);
      return 1;
    }
  }
  printf("PASS %s:96 turns resumed once without early wake\n", argv[1]);
  return 0;
}
