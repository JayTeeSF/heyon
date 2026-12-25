#include "hey_runtime.h"
#include <stdio.h>

extern void hey_actor_Sink(HeyActor *self, void *arg);
extern void hey_actor_Faulty(HeyActor *self, void *arg);

int main(void) {
  hey_runtime_init();
  HeyValue *sink = hey_llvm_actor_spawn0_value("Sink", hey_actor_Sink);
  if (!sink) return 2;
  for (long i = 0; i < 32; ++i) {
    HeyValue *args[] = {sink};
    HeyValue *child = hey_llvm_actor_spawn_values("Faulty", hey_actor_Faulty, 1, args);
    HeyValue *message = hey_llvm_int_value(i);
    hey_llvm_actor_send_value_ptr(child, message);
    hey_llvm_release_value_ptr(message);
    hey_llvm_actor_join_value_ptr(child);
    hey_llvm_release_value_ptr(child);
  }
  hey_llvm_actor_stop_value_ptr(sink);
  hey_llvm_actor_join_value_ptr(sink);
  hey_llvm_release_value_ptr(sink);
  hey_runtime_shutdown();
  puts("unpooled-failures=32");
  return 0;
}
