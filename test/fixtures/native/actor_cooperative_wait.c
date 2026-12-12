#include "jyt_runtime.h"
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

/* Public pooled-actor ABI regression, not compiler/product qualification.
 * Handles are initialized before the only triggering send; the inbox release
 * publishes them to callbacks. Each non-atomic counter has one actor owner. */
static JytValue source, sink, collect;
static int flush_case;
static unsigned collected;
static atomic_uint joined;

static JytValue spawn_pooled_record(const char *name, JytRecordActorStepFn step) {
  JytValue *box = jyt_llvm_actor_spawn_record_values(name, step, 0, 0, NULL);
  JytValue out = jyt_value_clone(*box);
  jyt_llvm_release_value_ptr(box);
  return out;
}

static long collector_step(JytValue *message) {
  jyt_llvm_release_value_ptr(message);
  if (++collected == 1000) return 0;
  return 1;
}

static long receiver_step(JytValue *message) {
  jyt_llvm_release_value_ptr(message);
  if (!flush_case) {
    jyt_actor_join_value(source);
    atomic_fetch_add(&joined, 1);
  }
  return 0;
}

static long producer_step(JytValue *message) {
  jyt_llvm_release_value_ptr(message);
  if (flush_case) {
    for (unsigned i = 0; i < 1000; i++) jyt_actor_send_value(collect, jyt_int(i));
    for (unsigned i = 0; i < 24; i++) jyt_actor_send_value(sink, jyt_int(i));
    jyt_actor_join_value(sink);
    atomic_fetch_add(&joined, 1);
  } else {
    for (unsigned i = 0; i < 1024; i++) jyt_actor_send_value(sink, jyt_int(i));
  }
  return 0;
}

int main(int argc, char **argv) {
  if (argc != 2 || (strcmp(argv[1], "join_sender") && strcmp(argv[1], "join_flush"))) return 2;
  flush_case = !strcmp(argv[1], "join_flush");
  jyt_runtime_init();
  if (flush_case) collect = spawn_pooled_record("collector", collector_step);
  sink = spawn_pooled_record("receiver", receiver_step);
  source = spawn_pooled_record("producer", producer_step);
  jyt_actor_send_value(source, jyt_int(1));
  jyt_actor_join_value(source);
  jyt_actor_join_value(sink);
  if (flush_case) jyt_actor_join_value(collect);
  int okay = atomic_load(&joined) == 1 && jyt_runtime_error_count() == 0;
  jyt_value_release(source);
  jyt_value_release(sink);
  if (flush_case) jyt_value_release(collect);
  jyt_runtime_shutdown();
  if (!okay) return 1;
  puts(flush_case ? "PASS join flush releases receiver lock" : "PASS joined sender continuation makes progress");
  return 0;
}
