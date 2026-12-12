#include "jyt_runtime.h"

extern void hey_actor_Sink(JytActor *self, void *arg);
extern void hey_actor_Forward(JytActor *self, void *arg);

int main(void) {
  jyt_runtime_init();
  JytValue *sink = hey_llvm_actor_spawn0_value("Sink", hey_actor_Sink);
  JytValue *args[] = {sink};
  JytValue *forward = hey_llvm_actor_spawn_values("Forward", hey_actor_Forward, 1, args);
  for (long i = 0; i < 3; ++i) {
    JytValue *message = jyt_llvm_int_value(i);
    jyt_llvm_actor_send_value_ptr(forward, message);
    jyt_llvm_release_value_ptr(message);
  }
  jyt_llvm_actor_stop_value_ptr(forward);
  jyt_llvm_actor_join_value_ptr(forward);
  jyt_llvm_release_value_ptr(forward);
  jyt_llvm_actor_stop_value_ptr(sink);
  jyt_llvm_actor_join_value_ptr(sink);
  jyt_llvm_release_value_ptr(sink);
  jyt_runtime_shutdown();
  return 0;
}
