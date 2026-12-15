#include "hey_runtime.h"
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

/* Public pooled-actor ABI regression, not compiler/product qualification.
 * Handles are initialized before the only triggering send; the inbox release
 * publishes them to callbacks. Each non-atomic counter has one actor owner. */
static HeyValue source, sink, collect;
static int flush_case;
static unsigned collected;
static atomic_uint joined;

static HeyValue spawn_pooled_record(const char *name, HeyRecordActorStepFn step) {
  HeyValue *box = hey_llvm_actor_spawn_record_values(name, step, 0, 0, NULL);
  HeyValue out = hey_value_clone(*box);
  hey_llvm_release_value_ptr(box);
  return out;
}

static long collector_step(HeyValue *message) {
  hey_llvm_release_value_ptr(message);
  if (++collected == 1000) return 0;
  return 1;
}

static long receiver_step(HeyValue *message) {
  hey_llvm_release_value_ptr(message);
  if (!flush_case) {
    hey_actor_join_value(source);
    atomic_fetch_add(&joined, 1);
  }
  return 0;
}

static long producer_step(HeyValue *message) {
  hey_llvm_release_value_ptr(message);
  if (flush_case) {
    for (unsigned i = 0; i < 1000; i++) hey_actor_send_value(collect, hey_int(i));
    for (unsigned i = 0; i < 24; i++) hey_actor_send_value(sink, hey_int(i));
    hey_actor_join_value(sink);
    atomic_fetch_add(&joined, 1);
  } else {
    for (unsigned i = 0; i < 1024; i++) hey_actor_send_value(sink, hey_int(i));
  }
  return 0;
}

int main(int argc, char **argv) {
  if (argc != 2 || (strcmp(argv[1], "join_sender") && strcmp(argv[1], "join_flush"))) return 2;
  flush_case = !strcmp(argv[1], "join_flush");
  hey_runtime_init();
  if (flush_case) collect = spawn_pooled_record("collector", collector_step);
  sink = spawn_pooled_record("receiver", receiver_step);
  source = spawn_pooled_record("producer", producer_step);
  hey_actor_send_value(source, hey_int(1));
  hey_actor_join_value(source);
  hey_actor_join_value(sink);
  if (flush_case) hey_actor_join_value(collect);
  int okay = atomic_load(&joined) == 1 && hey_runtime_error_count() == 0;
  hey_value_release(source);
  hey_value_release(sink);
  if (flush_case) hey_value_release(collect);
  hey_runtime_shutdown();
  if (!okay) return 1;
  puts(flush_case ? "PASS join flush releases receiver lock" : "PASS joined sender continuation makes progress");
  return 0;
}
