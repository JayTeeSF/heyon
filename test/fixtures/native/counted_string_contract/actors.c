#include "jyt_runtime.h"
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
static _Atomic int received;
static long receiver(JytValue *boxed) {
  int idx = atomic_fetch_add(&received, 1);
  JytValue value = boxed ? *boxed : jyt_nil();
  int okay = idx == 0 ? value.kind == JYT_INT && value.as.int_value == 42 :
    idx == 3 ? value.kind == JYT_NIL : value.kind == JYT_STRING && jyt_string_value_length(&value) == 3 && !memcmp(jyt_string_value_data(&value), "a\0b", 3);
  if (!okay) atomic_store(&received, -100);
  jyt_llvm_release_value_ptr(boxed);
  return idx + 1 >= 4 ? 0 : 1;
}
static long counter(JytValue stats, const char *name) {
  JytValue field = jyt_json_get_key(jyt_value_clone(stats), name);
  long n = field.kind == JYT_INT ? field.as.int_value : -1;
  jyt_value_release(field); return n;
}
int main(int argc, char **argv) {
  if (argc != 2 || strcmp(argv[1], "header")) return 2;
  jyt_runtime_init();
  JytValue *actor_box = jyt_llvm_actor_spawn_record_values("box-header", receiver, 0, 0, NULL);
  JytValue actor = jyt_value_clone(*actor_box);
  jyt_llvm_release_value_ptr(actor_box);
  jyt_allocations_reset();
  JytValue *integer = jyt_llvm_int_value(42); jyt_llvm_actor_send_value_ptr(&actor, integer); jyt_llvm_release_value_ptr(integer);
  JytValue *unique = jyt_llvm_string_range_value("a\0b", 3); jyt_llvm_actor_send_value_ptr(&actor, unique); jyt_llvm_release_value_ptr(unique);
  JytValue *shared = jyt_llvm_string_range_value("a\0b", 3); jyt_llvm_box_retain(shared);
  jyt_llvm_actor_send_value_ptr(&actor, shared); jyt_llvm_release_value_ptr(shared);
  int shared_ok = shared->box_refs == 0 && shared->kind == JYT_STRING && jyt_string_value_length(shared) == 3 && !memcmp(jyt_string_value_data(shared), "a\0b", 3);
  jyt_llvm_release_value_ptr(shared); jyt_llvm_actor_send_value_ptr(&actor, NULL); jyt_actor_join_value(actor);
  JytValue stats = jyt_allocations_value();
  long made = counter(stats, "boxes_made"), retired = counter(stats, "boxes_retired"), live = counter(stats, "boxes_live");
  int okay = atomic_load(&received) == 4 && shared_ok && made >= 3 && made == retired && live == 0;
  jyt_value_release(stats); jyt_value_release(actor); jyt_runtime_shutdown();
  if (!okay) { fputs("actor box accounting or payload contract failed\n", stderr); return 23; }
  puts("actor-box-header=PASS"); return 0;
}
