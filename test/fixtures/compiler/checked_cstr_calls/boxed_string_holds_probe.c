#include "jyt_runtime.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern JytValue *gate_hold_concat(JytValue *);
extern JytValue *gate_hold_record(JytValue *);
extern JytValue *gate_hold_interpolation(JytValue *);
extern JytValue *gate_hold_interpolation_argument(JytValue *);
static JytValue *caller;
static void fail(const char *message) { fprintf(stderr, "RED: %s\n", message); exit(1); }

/* Only emitted releases are redirected here; the caller retains its own owner. */
void gate_hold_release_box(JytValue *value) {
  if (value && value == caller) fail("held String retired borrowed caller box");
  jyt_llvm_release_value_ptr(value);
}
JytValue *gate_hold_escape_guard(JytValue *value, const char *context) {
  if (value && value == caller) fail("held String consumed borrowed caller box");
  return hey_llvm_compiler_node_borrow_escape_guard_value(value, context);
}
static void string_is(JytValue value, const char *expected) {
  size_t length = strlen(expected);
  if (value.kind != JYT_STRING || value.as.str.length != length ||
      memcmp(value.as.str.data, expected, length)) fail("held String changed value or alias");
}
static long live_boxes(void) {
  JytValue stats = jyt_allocations_value();
  JytValue live = jyt_json_get_key(stats, "boxes_live");
  if (live.kind != JYT_INT) fail("missing live-box accounting");
  long result = live.as.int_value;
  jyt_value_release(live);
  return result;
}
int main(int argc, char **argv) {
  jyt_runtime_init();
  if (argc == 2 && (!strcmp(argv[1], "nul") || !strcmp(argv[1], "interpolation-nul") || !strcmp(argv[1], "interpolation-argument-nul"))) {
    caller = jyt_llvm_string_range_value("a\0b", 3);
    long before = live_boxes();
    if (before <= 0) fail("live-box accounting is disabled");
    int probe = hey_runtime_error_probe_begin();
    JytValue *result = !strcmp(argv[1], "interpolation-nul")
      ? gate_hold_interpolation(caller) : !strcmp(argv[1], "interpolation-argument-nul")
      ? gate_hold_interpolation_argument(caller) : gate_hold_record(caller);
    int errors = hey_runtime_error_probe_end(probe);
    if (result || errors != 1) fail("invalid raw boundary did not refuse once");
    if (caller->kind != JYT_STRING || caller->as.str.length != 3 ||
        memcmp(caller->as.str.data, "a\0b", 3)) fail("failed preflight changed borrowed alias");
    if (live_boxes() != before) fail("failed preflight retained its earlier String hold");
    jyt_llvm_release_value_ptr(caller);
    caller = NULL;
    jyt_runtime_shutdown();
    puts("boxed_string_holds_failure=PASS earlier hold retired borrowed-alias preserved");
    return 0;
  }
  caller = jyt_llvm_string_range_value("seed", 4);
  long before = live_boxes();
  if (before <= 0) fail("live-box accounting is disabled");
  for (int iteration = 0; iteration < 100; ++iteration) {
    JytValue *concat = gate_hold_concat(caller);
    if (!concat) fail("concat returned physical NULL");
    string_is(*concat, "seedseed");
    jyt_llvm_release_value_ptr(concat);
    JytValue *record = gate_hold_record(caller);
    if (!record || record->kind != JYT_JSON) fail("record result missing");
    JytValue left = jyt_json_get_key(jyt_value_clone(*record), "left");
    JytValue right = jyt_json_get_key(jyt_value_clone(*record), "right");
    string_is(left, "seed"); string_is(right, "seed");
    jyt_value_release(left); jyt_value_release(right);
    jyt_llvm_release_value_ptr(record);
    JytValue *interpolation = gate_hold_interpolation(caller);
    if (!interpolation) fail("interpolation returned physical NULL");
    string_is(*interpolation, "seed:seed");
    jyt_llvm_release_value_ptr(interpolation);
    JytValue *argument = gate_hold_interpolation_argument(caller);
    if (!argument) fail("interpolation argument returned physical NULL");
    string_is(*argument, "seed");
    jyt_llvm_release_value_ptr(argument);
    string_is(*caller, "seed");
    if (live_boxes() != before) fail("held String retained an owned box");
  }
  jyt_llvm_release_value_ptr(caller);
  caller = NULL;
  jyt_runtime_shutdown();
  puts("boxed_string_holds=PASS concat/record/interpolation borrowed-alias preserved owners balanced 100 iterations");
  return 0;
}
