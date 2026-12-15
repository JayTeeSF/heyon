/* Expose POSIX setenv/nanosleep prototypes under clang -std=c11 on musl too. */
#define _POSIX_C_SOURCE 200809L
#include "hey_runtime.h"
#include <inttypes.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

/* Matches HEY_RUNQ_LINE from the actual runtime. This is a WORKER-only
 * allocation guarantee, not a requirement for ordinary Hey programs. */
#define EXPECT_WORKER_LINE 128u
#define ACTORS 32
#define CELLS 64

static atomic_int observed;
static atomic_int misaligned;

static long measure_worker(HeyValue *boxed_msg) {
  HeyValue message = boxed_msg ? *boxed_msg : hey_nil();
  if (message.kind == HEY_INT) {
    HeyValue *boxes[CELLS];
    for (unsigned i = 0; i < CELLS; i++) {
      boxes[i] = hey_llvm_int_value((long)i);
      if (!boxes[i] || ((uintptr_t)boxes[i] % EXPECT_WORKER_LINE) != 0)
        atomic_fetch_add(&misaligned, 1);
    }
    for (unsigned i = 0; i < CELLS; i++) hey_llvm_release_value_ptr(boxes[i]);
    atomic_fetch_add(&observed, 1);
  }
  hey_llvm_release_value_ptr(boxed_msg);
  return 1;
}

int main(void) {
  if (setenv("HEY_WORKERS", "4", 1) != 0) return 2;
  hey_runtime_init();
  HeyValue actors[ACTORS];
  for (int i = 0; i < ACTORS; i++) {
    HeyValue *box = hey_llvm_actor_spawn_record_values("box-alignment-probe", measure_worker, 0, 0, NULL);
    actors[i] = hey_value_clone(*box);
    hey_llvm_release_value_ptr(box);
    if (actors[i].kind != HEY_ACTOR) return 3;
  }
  for (int i = 0; i < ACTORS; i++) hey_actor_send_value(actors[i], hey_int(i));

  struct timespec pause = {.tv_sec = 0, .tv_nsec = 1000000};
  int attempts = 0;
  while (atomic_load(&observed) != ACTORS && attempts++ < 10000)
    nanosleep(&pause, NULL);
  int actual = atomic_load(&observed);
  int bad = atomic_load(&misaligned);
  for (int i = 0; i < ACTORS; i++) {
    hey_actor_stop_value(actors[i]);
    hey_actor_join_value(actors[i]);
    hey_value_release(actors[i]);
  }
  hey_runtime_shutdown();
  printf("worker_box_callbacks=%d\nworker_box_misaligned=%d\n",
         actual, bad);
  return actual == ACTORS && bad == 0 ? 0 : 4;
}
