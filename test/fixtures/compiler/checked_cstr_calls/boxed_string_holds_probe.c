#include "hey_runtime.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern HeyValue *gate_hold_concat(HeyValue *);
extern HeyValue *gate_hold_record(HeyValue *);
extern HeyValue *gate_hold_interpolation(HeyValue *);
extern HeyValue *gate_hold_interpolation_argument(HeyValue *);
static HeyValue *caller;
static void fail(const char *message) { fprintf(stderr, "RED: %s\n", message); exit(1); }

/* Only emitted releases are redirected here; the caller retains its own owner. */
void gate_hold_release_box(HeyValue *value) {
  if (value && value == caller) fail("held String retired borrowed caller box");
  hey_llvm_release_value_ptr(value);
}
HeyValue *gate_hold_escape_guard(HeyValue *value, const char *context) {
  if (value && value == caller) fail("held String consumed borrowed caller box");
  return hey_llvm_compiler_node_borrow_escape_guard_value(value, context);
}
static void string_is(HeyValue value, const char *expected) {
  size_t length = strlen(expected);
  if (value.kind != HEY_STRING || value.as.str.length != length ||
      memcmp(value.as.str.data, expected, length)) fail("held String changed value or alias");
}
static long live_boxes(void) {
  HeyValue stats = hey_allocations_value();
  HeyValue live = hey_json_get_key(stats, "boxes_live");
  if (live.kind != HEY_INT) fail("missing live-box accounting");
  long result = live.as.int_value;
  hey_value_release(live);
  return result;
}
int main(int argc, char **argv) {
  hey_runtime_init();
  if (argc == 2 && (!strcmp(argv[1], "nul") || !strcmp(argv[1], "interpolation-nul") || !strcmp(argv[1], "interpolation-argument-nul"))) {
    caller = hey_llvm_string_range_value("a\0b", 3);
    long before = live_boxes();
    if (before <= 0) fail("live-box accounting is disabled");
    int probe = hey_runtime_error_probe_begin();
    HeyValue *result = !strcmp(argv[1], "interpolation-nul")
      ? gate_hold_interpolation(caller) : !strcmp(argv[1], "interpolation-argument-nul")
      ? gate_hold_interpolation_argument(caller) : gate_hold_record(caller);
    int errors = hey_runtime_error_probe_end(probe);
    if (result || errors != 1) fail("invalid raw boundary did not refuse once");
    if (caller->kind != HEY_STRING || caller->as.str.length != 3 ||
        memcmp(caller->as.str.data, "a\0b", 3)) fail("failed preflight changed borrowed alias");
    if (live_boxes() != before) fail("failed preflight retained its earlier String hold");
    hey_llvm_release_value_ptr(caller);
    caller = NULL;
    hey_runtime_shutdown();
    puts("boxed_string_holds_failure=PASS earlier hold retired borrowed-alias preserved");
    return 0;
  }
  caller = hey_llvm_string_range_value("seed", 4);
  long before = live_boxes();
  if (before <= 0) fail("live-box accounting is disabled");
  for (int iteration = 0; iteration < 100; ++iteration) {
    HeyValue *concat = gate_hold_concat(caller);
    if (!concat) fail("concat returned physical NULL");
    string_is(*concat, "seedseed");
    hey_llvm_release_value_ptr(concat);
    HeyValue *record = gate_hold_record(caller);
    if (!record || record->kind != HEY_JSON) fail("record result missing");
    HeyValue left = hey_json_get_key(hey_value_clone(*record), "left");
    HeyValue right = hey_json_get_key(hey_value_clone(*record), "right");
    string_is(left, "seed"); string_is(right, "seed");
    hey_value_release(left); hey_value_release(right);
    hey_llvm_release_value_ptr(record);
    HeyValue *interpolation = gate_hold_interpolation(caller);
    if (!interpolation) fail("interpolation returned physical NULL");
    string_is(*interpolation, "seed:seed");
    hey_llvm_release_value_ptr(interpolation);
    HeyValue *argument = gate_hold_interpolation_argument(caller);
    if (!argument) fail("interpolation argument returned physical NULL");
    string_is(*argument, "seed");
    hey_llvm_release_value_ptr(argument);
    string_is(*caller, "seed");
    if (live_boxes() != before) fail("held String retained an owned box");
  }
  hey_llvm_release_value_ptr(caller);
  caller = NULL;
  hey_runtime_shutdown();
  puts("boxed_string_holds=PASS concat/record/interpolation borrowed-alias preserved owners balanced 100 iterations");
  return 0;
}
