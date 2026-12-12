/* C8, the mailbox ceiling, driven through the pooled record-actor ABI. A flood to a slow actor whose ceiling is 100
 * ends that actor with reason `budget: mailbox_ceiling`; every send still succeeds, the sender continues, a
 * sibling keeps answering, and an actor with the default ceiling takes the same flood without failing. */
#include "jyt_runtime.h"
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#define FLOOD 20000

static atomic_uint slow_handled, fast_handled, sibling_handled, second_slow_handled;

static JytValue spawn_pooled_record(const char *name, JytRecordActorStepFn step) {
  JytValue *box = jyt_llvm_actor_spawn_record_values(name, step, 0, 0, NULL);
  JytValue out = jyt_value_clone(*box);
  jyt_llvm_release_value_ptr(box);
  return out;
}

static long slow_step(JytValue *message) {
  jyt_llvm_release_value_ptr(message);
  struct timespec pause = {0, 200000L};
  nanosleep(&pause, NULL);
  if (atomic_fetch_add(&slow_handled, 1) + 1 >= 2000) return 0;
  return 1;
}

static long second_slow_step(JytValue *message) {
  jyt_llvm_release_value_ptr(message);
  struct timespec pause = {0, 200000L};
  nanosleep(&pause, NULL);
  if (atomic_fetch_add(&second_slow_handled, 1) + 1 >= 2000) return 0;
  return 1;
}

static long fast_step(JytValue *message) {
  jyt_llvm_release_value_ptr(message);
  if (atomic_fetch_add(&fast_handled, 1) + 1 == FLOOD) return 0;
  return 1;
}

static long sibling_step(JytValue *message) {
  jyt_llvm_release_value_ptr(message);
  if (atomic_fetch_add(&sibling_handled, 1) + 1 == 10) return 0;
  return 1;
}

static int exit_reason_has(JytValue actor, const char *text) {
  JytValue info = jyt_actor_info_value(jyt_value_clone(actor));
  JytValue reason = jyt_json_get_key(info, "exit_reason");
  int found = reason.kind == JYT_STRING && jyt_string_value_data(&reason) && strstr(jyt_string_value_data(&reason), text) != NULL;
  if (!found) fprintf(stderr, "exit_reason: %s\n", reason.kind == JYT_STRING && jyt_string_value_data(&reason) ? jyt_string_value_data(&reason) : "(none)");
  jyt_value_release(reason);
  return found;
}

int main(void) {
  jyt_runtime_init();
  jyt_runtime_error_silence_push();
  JytValue slow = spawn_pooled_record("slow", slow_step);
  jyt_actor_set_mailbox_ceiling(slow, 100);
  JytValue fast = spawn_pooled_record("fast", fast_step);
  JytValue sibling = spawn_pooled_record("sibling", sibling_step);
  for (int i = 0; i < FLOOD; i++) jyt_actor_send_value(slow, jyt_int(i));
  for (int i = 0; i < FLOOD; i++) jyt_actor_send_value(fast, jyt_int(i));
  for (int i = 0; i < 10; i++) jyt_actor_send_value(sibling, jyt_int(i));
  JytValue second_slow = spawn_pooled_record("second_slow", second_slow_step);
  jyt_actor_set_mailbox_ceiling(second_slow, 100);
  for (int i = 0; i < FLOOD; i++) jyt_actor_send_value(second_slow, jyt_int(i));
  jyt_actor_join_value(sibling);
  jyt_actor_join_value(fast);
  jyt_actor_join_value(slow);
  jyt_actor_join_value(second_slow);
  int over = exit_reason_has(slow, "budget: mailbox_ceiling");
  unsigned slow_count = atomic_load(&slow_handled);
  int second_over = exit_reason_has(second_slow, "budget: mailbox_ceiling");
  unsigned second_count = atomic_load(&second_slow_handled);
  int okay = over && slow_count < 2000 && second_over && second_count < 2000 && atomic_load(&fast_handled) == FLOOD && atomic_load(&sibling_handled) == 10;
  if (!okay) fprintf(stderr, "ceiling=%d slow=%u second_ceiling=%d second=%u fast=%u sibling=%u\n", over, slow_count, second_over, second_count, atomic_load(&fast_handled), atomic_load(&sibling_handled));
  jyt_runtime_error_silence_pop();
  jyt_value_release(slow);
  jyt_value_release(fast);
  jyt_value_release(sibling);
  jyt_value_release(second_slow);
  jyt_runtime_shutdown();
  if (!okay) return 1;
  printf("actor_mailbox_ceiling=PASS reason=budget:mailbox_ceiling slow_handled=%u threaded_handled=%u default_ceiling=took_%d sibling=answered\n", slow_count, second_count, FLOOD);
  return 0;
}
