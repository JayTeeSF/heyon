/* C8, the mailbox ceiling, driven through the pooled record-actor ABI. A flood to a slow actor whose ceiling is 100
 * ends that actor with reason `budget: mailbox_ceiling`; every send still succeeds, the sender continues, a
 * sibling keeps answering, and an actor with the default ceiling takes the same flood without failing. */
#include "hey_runtime.h"
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#define FLOOD 20000

static atomic_uint slow_handled, fast_handled, sibling_handled, second_slow_handled;

static HeyValue spawn_pooled_record(const char *name, HeyRecordActorStepFn step) {
  HeyValue *box = hey_llvm_actor_spawn_record_values(name, step, 0, 0, NULL);
  HeyValue out = hey_value_clone(*box);
  hey_llvm_release_value_ptr(box);
  return out;
}

static long slow_step(HeyValue *message) {
  hey_llvm_release_value_ptr(message);
  struct timespec pause = {0, 200000L};
  nanosleep(&pause, NULL);
  if (atomic_fetch_add(&slow_handled, 1) + 1 >= 2000) return 0;
  return 1;
}

static long second_slow_step(HeyValue *message) {
  hey_llvm_release_value_ptr(message);
  struct timespec pause = {0, 200000L};
  nanosleep(&pause, NULL);
  if (atomic_fetch_add(&second_slow_handled, 1) + 1 >= 2000) return 0;
  return 1;
}

static long fast_step(HeyValue *message) {
  hey_llvm_release_value_ptr(message);
  if (atomic_fetch_add(&fast_handled, 1) + 1 == FLOOD) return 0;
  return 1;
}

static long sibling_step(HeyValue *message) {
  hey_llvm_release_value_ptr(message);
  if (atomic_fetch_add(&sibling_handled, 1) + 1 == 10) return 0;
  return 1;
}

static int exit_reason_has(HeyValue actor, const char *text) {
  HeyValue info = hey_actor_info_value(hey_value_clone(actor));
  HeyValue reason = hey_json_get_key(info, "exit_reason");
  int found = reason.kind == HEY_STRING && hey_string_value_data(&reason) && strstr(hey_string_value_data(&reason), text) != NULL;
  if (!found) fprintf(stderr, "exit_reason: %s\n", reason.kind == HEY_STRING && hey_string_value_data(&reason) ? hey_string_value_data(&reason) : "(none)");
  hey_value_release(reason);
  return found;
}

int main(void) {
  hey_runtime_init();
  hey_runtime_error_silence_push();
  HeyValue slow = spawn_pooled_record("slow", slow_step);
  hey_actor_set_mailbox_ceiling(slow, 100);
  HeyValue fast = spawn_pooled_record("fast", fast_step);
  HeyValue sibling = spawn_pooled_record("sibling", sibling_step);
  for (int i = 0; i < FLOOD; i++) hey_actor_send_value(slow, hey_int(i));
  for (int i = 0; i < FLOOD; i++) hey_actor_send_value(fast, hey_int(i));
  for (int i = 0; i < 10; i++) hey_actor_send_value(sibling, hey_int(i));
  HeyValue second_slow = spawn_pooled_record("second_slow", second_slow_step);
  hey_actor_set_mailbox_ceiling(second_slow, 100);
  for (int i = 0; i < FLOOD; i++) hey_actor_send_value(second_slow, hey_int(i));
  hey_actor_join_value(sibling);
  hey_actor_join_value(fast);
  hey_actor_join_value(slow);
  hey_actor_join_value(second_slow);
  int over = exit_reason_has(slow, "budget: mailbox_ceiling");
  unsigned slow_count = atomic_load(&slow_handled);
  int second_over = exit_reason_has(second_slow, "budget: mailbox_ceiling");
  unsigned second_count = atomic_load(&second_slow_handled);
  int okay = over && slow_count < 2000 && second_over && second_count < 2000 && atomic_load(&fast_handled) == FLOOD && atomic_load(&sibling_handled) == 10;
  if (!okay) fprintf(stderr, "ceiling=%d slow=%u second_ceiling=%d second=%u fast=%u sibling=%u\n", over, slow_count, second_over, second_count, atomic_load(&fast_handled), atomic_load(&sibling_handled));
  hey_runtime_error_silence_pop();
  hey_value_release(slow);
  hey_value_release(fast);
  hey_value_release(sibling);
  hey_value_release(second_slow);
  hey_runtime_shutdown();
  if (!okay) return 1;
  printf("actor_mailbox_ceiling=PASS reason=budget:mailbox_ceiling slow_handled=%u threaded_handled=%u default_ceiling=took_%d sibling=answered\n", slow_count, second_count, FLOOD);
  return 0;
}
