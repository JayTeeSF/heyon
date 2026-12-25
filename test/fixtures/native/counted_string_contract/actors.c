#include "hey_runtime.h"
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
static _Atomic int received;
static long receiver(HeyValue *boxed) {
  int idx = atomic_fetch_add(&received, 1);
  HeyValue value = boxed ? *boxed : hey_nil();
  int okay = idx == 0 ? value.kind == HEY_INT && value.as.int_value == 42 :
    idx == 3 ? value.kind == HEY_NIL : value.kind == HEY_STRING && hey_string_value_length(&value) == 3 && !memcmp(hey_string_value_data(&value), "a\0b", 3);
  if (!okay) atomic_store(&received, -100);
  hey_llvm_release_value_ptr(boxed);
  return idx + 1 >= 4 ? 0 : 1;
}
static long counter(HeyValue stats, const char *name) {
  HeyValue field = hey_json_get_key(hey_value_clone(stats), name);
  long n = field.kind == HEY_INT ? field.as.int_value : -1;
  hey_value_release(field); return n;
}
int main(int argc, char **argv) {
  if (argc != 2 || strcmp(argv[1], "header")) return 2;
  hey_runtime_init();
  HeyValue *actor_box = hey_llvm_actor_spawn_record_values("box-header", receiver, 0, 0, NULL);
  HeyValue actor = hey_value_clone(*actor_box);
  hey_llvm_release_value_ptr(actor_box);
  hey_allocations_reset();
  HeyValue *integer = hey_llvm_int_value(42); hey_llvm_actor_send_value_ptr(&actor, integer); hey_llvm_release_value_ptr(integer);
  HeyValue *unique = hey_llvm_string_range_value("a\0b", 3); hey_llvm_actor_send_value_ptr(&actor, unique); hey_llvm_release_value_ptr(unique);
  HeyValue *shared = hey_llvm_string_range_value("a\0b", 3); hey_llvm_box_retain(shared);
  hey_llvm_actor_send_value_ptr(&actor, shared); hey_llvm_release_value_ptr(shared);
  int shared_ok = shared->box_refs == 0 && shared->kind == HEY_STRING && hey_string_value_length(shared) == 3 && !memcmp(hey_string_value_data(shared), "a\0b", 3);
  hey_llvm_release_value_ptr(shared); hey_llvm_actor_send_value_ptr(&actor, NULL); hey_actor_join_value(actor);
  HeyValue stats = hey_allocations_value();
  long made = counter(stats, "boxes_made"), retired = counter(stats, "boxes_retired"), live = counter(stats, "boxes_live");
  int okay = atomic_load(&received) == 4 && shared_ok && made >= 3 && made == retired && live == 0;
  hey_value_release(stats); hey_value_release(actor); hey_runtime_shutdown();
  if (!okay) { fputs("actor box accounting or payload contract failed\n", stderr); return 23; }
  puts("actor-box-header=PASS"); return 0;
}
