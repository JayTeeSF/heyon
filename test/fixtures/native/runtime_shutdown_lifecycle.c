#include "jyt_runtime.h"
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern int hey_test_shutdown_clean(unsigned cycle);
static atomic_uint calls;
static atomic_int distinct = 1;
static JytValue *worker(JytValue *message) {
  JytValue *result = jyt_llvm_value_clone_ptr(message);
  if (result == message) atomic_store(&distinct, 0);
  atomic_fetch_add(&calls, 1);
  return result;
}
static int same(JytValue a, JytValue b) {
  if (a.kind != b.kind) return 0;
  if (a.kind == JYT_NIL) return 1;
  if (a.kind == JYT_FLOAT) return a.as.float_value == b.as.float_value;
  return a.kind == JYT_STRING && jyt_string_value_length(&a) == jyt_string_value_length(&b) &&
    !memcmp(jyt_string_value_data(&a), jyt_string_value_data(&b), jyt_string_value_length(&a));
}
static int pools(unsigned cycle, unsigned count) {
  static const char embedded[] = {'x', 0, 'y', (char)0xc3, (char)0xa9};
  int okay = 1;
  for (unsigned pool = 0; okay && pool < count; pool++) {
    char name[64]; snprintf(name, sizeof name, "shutdown-%u-%u", cycle, pool);
    JytValue *job = jyt_llvm_jobs_define_worker_value(name, "fixture-worker", worker,
      2, 0, 0, 0, 128, 0, 1024, 128, 0, 60000, 1024, NULL, 4096, NULL, NULL, 0, 0);
    JytValue *timeout = jyt_llvm_int_value(5000);
    for (unsigned kind = 0; okay && kind < 4; kind++) {
      JytValue *input = kind == 0 ? jyt_llvm_string_range_value("owned string", 12) :
        kind == 3 ? jyt_llvm_string_range_value(embedded, sizeof embedded) : jyt_llvm_nil_value();
      if (kind == 1) jyt_box_store(input, jyt_float(0.5));
      JytValue *receipt = jyt_llvm_workers_enqueue_value(job, input);
      JytValue reply_val = jyt_jobs_named_result_builtin(jyt_value_clone(*job), jyt_value_clone(*receipt), jyt_value_clone(*timeout));
      JytValue *reply = jyt_llvm_box_value(reply_val);
      JytValue accepted = jyt_json_get_key(jyt_value_clone(*reply), "ok");
      JytValue value = jyt_json_get_key(jyt_value_clone(*reply), "value");
      okay &= accepted.kind == JYT_BOOL && accepted.as.bool_value && same(*input, value);
      jyt_llvm_release_value_ptr(input);
      JytValue after = jyt_json_get_key(jyt_value_clone(*reply), "value");
      okay &= same(value, after);
      jyt_value_release(accepted); jyt_value_release(value); jyt_value_release(after);
      jyt_llvm_release_value_ptr(receipt); jyt_llvm_release_value_ptr(reply);
    }
    JytValue stopped = jyt_jobs_named_stop_builtin(jyt_value_clone(*job));
    okay &= stopped.kind == JYT_BOOL && stopped.as.bool_value;
    jyt_value_release(stopped); jyt_llvm_release_value_ptr(timeout); jyt_llvm_release_value_ptr(job);
  }
  return okay;
}
static long step(JytValue *message) {
  jyt_llvm_release_value_ptr(message);
  atomic_fetch_add(&calls, 1);
  return 1;
}
static JytValue spawn_record_with_arg(const char *name, JytRecordActorStepFn fn, JytValue *arg) {
  JytValue *argv[1] = {arg};
  JytValue *box = jyt_llvm_actor_spawn_record_values(name, fn, 0, arg ? 1 : 0, arg ? argv : NULL);
  JytValue out = jyt_value_clone(*box);
  jyt_llvm_release_value_ptr(box);
  return out;
}
static int actors(void) {
  JytValue argument = jyt_string("actor-owned spawn argument");
  JytValue pooled = spawn_record_with_arg("retained-pooled", step, &argument);
  jyt_value_release(argument);
  JytValue second = spawn_record_with_arg("retained-second", step, NULL);
  JytValue message = jyt_string("mailbox payload");
  jyt_actor_send_value(pooled, message);
  jyt_actor_send_value(second, message);
  jyt_value_release(message);
  jyt_actor_stop_value(pooled); jyt_actor_join_value(pooled);
  jyt_actor_stop_value(second); jyt_actor_join_value(second);
  int okay = jyt_actor_done_value(pooled) && jyt_actor_done_value(second);
  JytValue info = jyt_actor_info_value(pooled);
  JytValue name = jyt_json_get_key(jyt_value_clone(info), "name");
  JytValue reason = jyt_json_get_key(jyt_value_clone(info), "exit_reason");
  okay &= name.kind == JYT_STRING && !strcmp(jyt_string_value_data(&name), "retained-pooled") &&
    reason.kind == JYT_STRING && !strcmp(jyt_string_value_data(&reason), "stopped");
  jyt_value_release(name); jyt_value_release(reason); jyt_value_release(info);
  jyt_value_release(pooled); jyt_value_release(second);
  /* Runtime drain owns dormant actors and their arguments even without stop/join. */
  argument = jyt_string("dormant spawn argument");
  JytValue dormant = spawn_record_with_arg("dormant", step, &argument);
  jyt_value_release(argument);
  jyt_value_release(dormant);
  return okay;
}
int main(int argc, char **argv) {
  int use_actors = argc > 1 && !strcmp(argv[1], "actors");
  unsigned count = argc > 2 ? (unsigned)strtoul(argv[2], NULL, 10) : 1;
  for (unsigned cycle = 0; cycle < 3; cycle++) {
    jyt_runtime_init();
    int okay = use_actors ? actors() : pools(cycle, count);
    if (!use_actors) okay &= atomic_load(&calls) == (cycle + 1) * count * 4 && atomic_load(&distinct);
    okay &= jyt_runtime_error_count() == 0;
    jyt_runtime_shutdown();
    if (!hey_test_shutdown_clean(cycle) || !okay) return 1;
    jyt_runtime_shutdown();
    if (!hey_test_shutdown_clean(cycle)) return 1;
  }
  puts(use_actors ? "PASS actor handles survive join and all actors retire at shutdown" :
    "PASS repeated pointer-constructor shutdown owns String Float nil NUL callback results");
  return 0;
}
