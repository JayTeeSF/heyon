#include "hey_runtime.h"

extern void hey_actor_Sink(HeyActor *self, void *arg);
extern void hey_actor_Forward(HeyActor *self, void *arg);

int main(void) {
  hey_runtime_init();
  HeyValue *sink = hey_llvm_actor_spawn0_value("Sink", hey_actor_Sink);
  HeyValue *args[] = {sink};
  HeyValue *forward = hey_llvm_actor_spawn_values("Forward", hey_actor_Forward, 1, args);
  for (long i = 0; i < 3; ++i) {
    HeyValue *message = hey_llvm_int_value(i);
    hey_llvm_actor_send_value_ptr(forward, message);
    hey_llvm_release_value_ptr(message);
  }
  hey_llvm_actor_stop_value_ptr(forward);
  hey_llvm_actor_join_value_ptr(forward);
  hey_llvm_release_value_ptr(forward);
  hey_llvm_actor_stop_value_ptr(sink);
  hey_llvm_actor_join_value_ptr(sink);
  hey_llvm_release_value_ptr(sink);
  hey_runtime_shutdown();
  return 0;
}
