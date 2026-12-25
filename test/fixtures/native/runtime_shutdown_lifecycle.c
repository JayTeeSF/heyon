#include "hey_runtime.h"
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern int hey_test_shutdown_clean(unsigned cycle);
static atomic_uint calls;
static atomic_int distinct = 1;
static HeyValue *worker(HeyValue *message) {
  HeyValue *result = hey_llvm_value_clone_ptr(message);
  if (result == message) atomic_store(&distinct, 0);
  atomic_fetch_add(&calls, 1);
  return result;
}
static int same(HeyValue a, HeyValue b) {
  if (a.kind != b.kind) return 0;
  if (a.kind == HEY_NIL) return 1;
  if (a.kind == HEY_FLOAT) return a.as.float_value == b.as.float_value;
  return a.kind == HEY_STRING && hey_string_value_length(&a) == hey_string_value_length(&b) &&
    !memcmp(hey_string_value_data(&a), hey_string_value_data(&b), hey_string_value_length(&a));
}
static int pools(unsigned cycle, unsigned count) {
  static const char embedded[] = {'x', 0, 'y', (char)0xc3, (char)0xa9};
  int okay = 1;
  for (unsigned pool = 0; okay && pool < count; pool++) {
    char name[64]; snprintf(name, sizeof name, "shutdown-%u-%u", cycle, pool);
    HeyValue *job = hey_llvm_jobs_define_worker_value(name, "fixture-worker", worker,
      2, 0, 0, 0, 128, 0, 1024, 128, 0, 60000, 1024, NULL, 4096, NULL, NULL, 0, 0);
    HeyValue *timeout = hey_llvm_int_value(5000);
    for (unsigned kind = 0; okay && kind < 4; kind++) {
      HeyValue *input = kind == 0 ? hey_llvm_string_range_value("owned string", 12) :
        kind == 3 ? hey_llvm_string_range_value(embedded, sizeof embedded) : hey_llvm_nil_value();
      if (kind == 1) hey_box_store(input, hey_float(0.5));
      HeyValue *receipt = hey_llvm_workers_enqueue_value(job, input);
      HeyValue reply_val = hey_jobs_named_result_builtin(hey_value_clone(*job), hey_value_clone(*receipt), hey_value_clone(*timeout));
      HeyValue *reply = hey_llvm_box_value(reply_val);
      HeyValue accepted = hey_json_get_key(hey_value_clone(*reply), "ok");
      HeyValue value = hey_json_get_key(hey_value_clone(*reply), "value");
      okay &= accepted.kind == HEY_BOOL && accepted.as.bool_value && same(*input, value);
      hey_llvm_release_value_ptr(input);
      HeyValue after = hey_json_get_key(hey_value_clone(*reply), "value");
      okay &= same(value, after);
      hey_value_release(accepted); hey_value_release(value); hey_value_release(after);
      hey_llvm_release_value_ptr(receipt); hey_llvm_release_value_ptr(reply);
    }
    HeyValue stopped = hey_jobs_named_stop_builtin(hey_value_clone(*job));
    okay &= stopped.kind == HEY_BOOL && stopped.as.bool_value;
    hey_value_release(stopped); hey_llvm_release_value_ptr(timeout); hey_llvm_release_value_ptr(job);
  }
  return okay;
}
static long step(HeyValue *message) {
  hey_llvm_release_value_ptr(message);
  atomic_fetch_add(&calls, 1);
  return 1;
}
static HeyValue spawn_record_with_arg(const char *name, HeyRecordActorStepFn fn, HeyValue *arg) {
  HeyValue *argv[1] = {arg};
  HeyValue *box = hey_llvm_actor_spawn_record_values(name, fn, 0, arg ? 1 : 0, arg ? argv : NULL);
  HeyValue out = hey_value_clone(*box);
  hey_llvm_release_value_ptr(box);
  return out;
}
static int actors(void) {
  HeyValue argument = hey_string("actor-owned spawn argument");
  HeyValue pooled = spawn_record_with_arg("retained-pooled", step, &argument);
  hey_value_release(argument);
  HeyValue second = spawn_record_with_arg("retained-second", step, NULL);
  HeyValue message = hey_string("mailbox payload");
  hey_actor_send_value(pooled, message);
  hey_actor_send_value(second, message);
  hey_value_release(message);
  hey_actor_stop_value(pooled); hey_actor_join_value(pooled);
  hey_actor_stop_value(second); hey_actor_join_value(second);
  int okay = hey_actor_done_value(pooled) && hey_actor_done_value(second);
  HeyValue info = hey_actor_info_value(pooled);
  HeyValue name = hey_json_get_key(hey_value_clone(info), "name");
  HeyValue reason = hey_json_get_key(hey_value_clone(info), "exit_reason");
  okay &= name.kind == HEY_STRING && !strcmp(hey_string_value_data(&name), "retained-pooled") &&
    reason.kind == HEY_STRING && !strcmp(hey_string_value_data(&reason), "stopped");
  hey_value_release(name); hey_value_release(reason); hey_value_release(info);
  hey_value_release(pooled); hey_value_release(second);
  /* Runtime drain owns dormant actors and their arguments even without stop/join. */
  argument = hey_string("dormant spawn argument");
  HeyValue dormant = spawn_record_with_arg("dormant", step, &argument);
  hey_value_release(argument);
  hey_value_release(dormant);
  return okay;
}
int main(int argc, char **argv) {
  int use_actors = argc > 1 && !strcmp(argv[1], "actors");
  unsigned count = argc > 2 ? (unsigned)strtoul(argv[2], NULL, 10) : 1;
  for (unsigned cycle = 0; cycle < 3; cycle++) {
    hey_runtime_init();
    int okay = use_actors ? actors() : pools(cycle, count);
    if (!use_actors) okay &= atomic_load(&calls) == (cycle + 1) * count * 4 && atomic_load(&distinct);
    okay &= hey_runtime_error_count() == 0;
    hey_runtime_shutdown();
    if (!hey_test_shutdown_clean(cycle) || !okay) return 1;
    hey_runtime_shutdown();
    if (!hey_test_shutdown_clean(cycle)) return 1;
  }
  puts(use_actors ? "PASS actor handles survive join and all actors retire at shutdown" :
    "PASS repeated pointer-constructor shutdown owns String Float nil NUL callback results");
  return 0;
}
