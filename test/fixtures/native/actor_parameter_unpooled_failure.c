#include "jyt_runtime.h"
#include <stdio.h>

extern void hey_actor_Sink(JytActor *self, void *arg);
extern void hey_actor_Faulty(JytActor *self, void *arg);

int main(void) {
  jyt_runtime_init();
  JytValue *sink = hey_llvm_actor_spawn0_value("Sink", hey_actor_Sink);
  if (!sink) return 2;
  for (long i = 0; i < 32; ++i) {
    JytValue *args[] = {sink};
    JytValue *child = hey_llvm_actor_spawn_values("Faulty", hey_actor_Faulty, 1, args);
    JytValue *message = jyt_llvm_int_value(i);
    jyt_llvm_actor_send_value_ptr(child, message);
    jyt_llvm_release_value_ptr(message);
    jyt_llvm_actor_join_value_ptr(child);
    jyt_llvm_release_value_ptr(child);
  }
  jyt_llvm_actor_stop_value_ptr(sink);
  jyt_llvm_actor_join_value_ptr(sink);
  jyt_llvm_release_value_ptr(sink);
  jyt_runtime_shutdown();
  puts("unpooled-failures=32");
  return 0;
}
