#include "iteration_runtime.c"
#include "iteration_symbols.h"
extern JytValue *CALL_COUNT(JytValue *);
extern JytValue *CALL_FIRST(JytValue *);
extern JytValue *CALL_LAST(JytValue *);
extern JytValue *CALL_FAULT(JytValue *);
extern JytValue *CALL_BOUNDS_COUNT(JytValue *, JytValue *);
extern JytValue *CALL_BOUNDS_FIRST(JytValue *, JytValue *);
static int failed;
static void expect(int ok, const char *message) {
  if (!ok) { fprintf(stderr, "iteration: %s\n", message); failed = 1; }
}
static void integer(JytValue *value, long expected) {
  expect(value && value->kind == JYT_INT && value->as.int_value == expected, "wrong Int result");
  jyt_llvm_release_value_ptr(value);
}
static void text(JytValue *value, const char *bytes, size_t length) {
  expect(value && value->kind == JYT_STRING && jyt_string_length(value) == length && memcmp(jyt_string_value_data(value), bytes, length) == 0, "wrong counted String result");
  jyt_llvm_release_value_ptr(value);
}
static void failure(JytValue *input, int body, const char *diagnostic) {
  JytFrameCleanup *before = jyt_thread_errors.frames;
  unsigned long long live = iteration_backings_created - iteration_backings_retired;
  JytRuntimeRecovery recovery;
  volatile int continued = 0;
  jyt_runtime_error_silence_push();
  jyt_runtime_recovery_push(&recovery);
  if (JYT_RUNTIME_RECOVERY_MARK(&recovery) == 0) {
    JytValue *result = body ? CALL_FAULT(input) : CALL_COUNT(input);
    jyt_llvm_release_value_ptr(result);
    continued = 1;
  }
  jyt_runtime_recovery_pop(&recovery, continued ? 0 : 1);
  expect(!continued && jyt_thread_errors.count == 1, "failure continued or duplicated diagnostic");
  expect(strcmp(jyt_runtime_last_error_message(), diagnostic) == 0, "first diagnostic changed");
  expect(jyt_thread_errors.frames == before, "frame survived recovery");
  expect(iteration_backings_created - iteration_backings_retired == live, "recovered iteration leaked a backing");
  jyt_runtime_error_silence_pop();jyt_runtime_clear_error();
}
static JytValue parsed(const char *decimal) {
  JytValue value = jyt_nil();
  expect(jyt_bigint_parse_decimal(decimal, strlen(decimal), &value), "invalid Int fixture");
  return value;
}
static void bounds_failure(JytValue *low, JytValue *high) {
  JytFrameCleanup *before = jyt_thread_errors.frames;
  unsigned long long live = iteration_backings_created - iteration_backings_retired;
  JytRuntimeRecovery recovery;
  volatile int continued = 0;
  jyt_runtime_error_silence_push();jyt_runtime_recovery_push(&recovery);
  if (JYT_RUNTIME_RECOVERY_MARK(&recovery) == 0) {
    JytValue *result = CALL_BOUNDS_FIRST(low, high);
    jyt_llvm_release_value_ptr(result);continued = 1;
  }
  jyt_runtime_recovery_pop(&recovery, continued ? 0 : 1);
  expect(!continued && jyt_thread_errors.count == 1, "invalid dynamic bounds continued");
  expect(strcmp(jyt_runtime_last_error_message(), "half-open ranges require integer bounds") == 0, "dynamic bound diagnostic changed");
  expect(jyt_thread_errors.frames == before, "bound frame survived recovery");
  expect(iteration_backings_created - iteration_backings_retired == live, "bound temporary backing leaked");
  jyt_runtime_error_silence_pop();jyt_runtime_clear_error();
}
int main(void) {
  jyt_runtime_init();
  const char payload[] = "a long counted\0String inside an iterable";
  JytValue values[] = {jyt_string_from_range(payload, sizeof payload - 1), jyt_int(19)};
  JytValue *array = jyt_llvm_box_value(jyt_json_array_new_values(2, values));
  JytValue ints[] = {jyt_int(19)};
  JytValue *fault_array = jyt_llvm_box_value(jyt_json_array_new_values(1, ints));
  JytValue *empty = jyt_llvm_box_value(jyt_json_empty_array());
  JytValue *string = jyt_llvm_box_value(jyt_string_from_range("A\xc3\xa9\0Z", 5));
  unsigned char raw[] = {0, 255, 17};
  JytValue *bytes = jyt_llvm_box_value(jyt_bytes_from_parts(raw, sizeof raw));
  JytValue *wrong = jyt_llvm_box_value(jyt_bool(1));
  JytValue *nothing = jyt_llvm_box_value(jyt_nil());
  JytValue *secret = jyt_llvm_box_value(jyt_secret_new_builtin(jyt_string_from_range(payload, sizeof payload - 1)));
  for (int n = 0; n < 100; n++) {
    integer(CALL_COUNT(array), 2); integer(CALL_COUNT(empty), 0);
    text(CALL_FIRST(array), payload, sizeof payload - 1);
    integer(CALL_LAST(array), 19);
    JytValue *nil = CALL_FIRST(empty);expect(nil->kind == JYT_NIL, "empty first not Nil");jyt_llvm_release_value_ptr(nil);
    integer(CALL_COUNT(string), 4);text(CALL_FIRST(string), "A", 1);text(CALL_LAST(string), "Z", 1);
    integer(CALL_COUNT(bytes), 3);integer(CALL_FIRST(bytes), 0);integer(CALL_LAST(bytes), 17);
    failure(wrong, 0, "len expects a JSON object, JSON array, string, or bytes");
    failure(nothing, 0, "len expects a JSON object, JSON array, string, or bytes");
    failure(secret, 0, "len expects a JSON object, JSON array, string, or bytes");
    failure(fault_array, 1, "arithmetic: / by zero");
    expect(array->kind == JYT_ARRAY && array->as.array_value->count == 2, "borrowed source changed");
  }
  JytValue *low = jyt_llvm_box_value(parsed("9223372036854775807"));
  JytValue *high = jyt_llvm_box_value(parsed("9223372036854775810"));
  for (int n = 0; n < 100; n++) {
    integer(CALL_BOUNDS_COUNT(low, high), 3);
    integer(CALL_BOUNDS_COUNT(high, low), 0);
    JytValue *first = CALL_BOUNDS_FIRST(low, high);
    expect(jyt_int_compare_any(*first, *low) == 0, "dynamic Range first lost exact Int");
    jyt_llvm_release_value_ptr(first);
    bounds_failure(low, wrong);bounds_failure(nothing, high);
    bounds_failure(string, high);bounds_failure(low, secret);
  }
  JytValue *wide_low = jyt_llvm_box_value(parsed("-9223372036854775808"));
  JytValue *wide_high = jyt_llvm_box_value(parsed("9223372036854775807"));
  JytValue *first = CALL_BOUNDS_FIRST(wide_low, wide_high);
  expect(jyt_int_compare_any(*first, *wide_low) == 0, "wide lazy Range narrowed its cursor");
  jyt_llvm_release_value_ptr(first);
  JytValue wide = jyt_range_until(jyt_value_clone(*wide_low), jyt_value_clone(*wide_high));
  JytValue length = jyt_json_len(wide), expected_length = parsed("18446744073709551615");
  expect(jyt_int_compare_any(length, expected_length) == 0, "wide Range length was truncated");
  jyt_value_release(length);jyt_value_release(expected_length);
  jyt_llvm_release_value_ptr(wide_low);jyt_llvm_release_value_ptr(wide_high);
  jyt_llvm_release_value_ptr(low);jyt_llvm_release_value_ptr(high);
  /* A compiler-node handle may be peeked while live, but an iterator snapshot
   * is owning storage. Only the existing explicit promotion may cross it. */
  JytValue fields[] = {jyt_string("sample.jyt"), jyt_int(7), jyt_string("ready"), jyt_string("ready")};
  JytValue node = hey_compiler_node_make_builtin(jyt_string("expr"), jyt_json_array_new_values(4, fields));
  JytValue borrow = hey_compiler_node_read_index_borrowed_builtin(jyt_value_clone(node), jyt_int(18));
  JytValue *borrow_box = jyt_llvm_box_value(jyt_value_clone(borrow));
  failure(borrow_box, 0, "compiler-node borrow cannot be stored in an array; promote it to owned first");
  JytValue view = hey_compiler_node_borrow_peek(borrow);
  expect(view.kind == JYT_STRING && jyt_string_length(&view) == 5, "iteration refusal ended caller borrow");
  JytValue *promoted = jyt_llvm_box_value(hey_compiler_node_borrow_to_owned_builtin(jyt_value_clone(borrow)));
  integer(CALL_COUNT(promoted), 5);
  jyt_llvm_release_value_ptr(promoted);jyt_llvm_release_value_ptr(borrow_box);
  hey_compiler_node_borrow_end_builtin(borrow);jyt_value_release(node);
  failure(NULL, 0, "len expects a JSON object, JSON array, string, or bytes");
  JytValue big = jyt_nil();
  expect(jyt_bigint_parse_decimal("9223372036854775808", 19, &big), "BigInt index fixture invalid");
  size_t wide_index = 0;
  expect(jyt_int_index_size_borrowed(&big, &wide_index) && wide_index == UINT64_C(9223372036854775808), "addressable Int index narrowed to long");
  JytValue *out_of_range = jyt_llvm_json_get_value(array, &big);
  expect(out_of_range->kind == JYT_NIL, "large Int collection index did not return Nil");
  jyt_llvm_release_value_ptr(out_of_range);jyt_value_release(big);
  /* A snapshot owns an independent COW credit. Updating the original must not
   * change the iterator's length or its element payloads. */
  JytValue *iterator = jyt_llvm_for_begin_value(array);
  JytValue *changed = jyt_llvm_json_push_value_owned(array, wrong);
  array = changed;
  expect(array->as.array_value->count == 3, "source update failed");
  JytValue zero = jyt_int(0);
  array = jyt_llvm_json_put_value_owned(array, &zero, wrong);
  expect(jyt_llvm_for_advance_i64(iterator) == 1, "snapshot first missing");
  text(jyt_llvm_for_current_value(iterator), payload, sizeof payload - 1);
  expect(jyt_llvm_for_advance_i64(iterator) == 1, "snapshot second missing");
  integer(jyt_llvm_for_current_value(iterator), 19);
  expect(jyt_llvm_for_advance_i64(iterator) == 0, "snapshot saw appended input");
  jyt_llvm_release_value_ptr(iterator);
  jyt_llvm_release_value_ptr(fault_array);
  jyt_llvm_release_value_ptr(array);jyt_llvm_release_value_ptr(empty);jyt_llvm_release_value_ptr(string);jyt_llvm_release_value_ptr(bytes);
  jyt_llvm_release_value_ptr(wrong);jyt_llvm_release_value_ptr(nothing);jyt_llvm_release_value_ptr(secret);
  jyt_runtime_shutdown();
  expect(iteration_backings_created > 0 && iteration_backings_created == iteration_backings_retired, "backing census not balanced");
  printf("iteration %s backings=%llu retired=%llu live=%llu\n",failed ? "FAIL" : "PASS",iteration_backings_created,iteration_backings_retired,iteration_backings_created-iteration_backings_retired);
  return failed ? 91 : 0;
}
