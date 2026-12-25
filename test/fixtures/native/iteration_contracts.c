#include "iteration_runtime.c"
#include "iteration_symbols.h"
extern HeyValue *CALL_COUNT(HeyValue *);
extern HeyValue *CALL_FIRST(HeyValue *);
extern HeyValue *CALL_LAST(HeyValue *);
extern HeyValue *CALL_FAULT(HeyValue *);
extern HeyValue *CALL_BOUNDS_COUNT(HeyValue *, HeyValue *);
extern HeyValue *CALL_BOUNDS_FIRST(HeyValue *, HeyValue *);
static int failed;
static void expect(int ok, const char *message) {
  if (!ok) { fprintf(stderr, "iteration: %s\n", message); failed = 1; }
}
static void integer(HeyValue *value, long expected) {
  expect(value && value->kind == HEY_INT && value->as.int_value == expected, "wrong Int result");
  hey_llvm_release_value_ptr(value);
}
static void text(HeyValue *value, const char *bytes, size_t length) {
  expect(value && value->kind == HEY_STRING && hey_string_length(value) == length && memcmp(hey_string_value_data(value), bytes, length) == 0, "wrong counted String result");
  hey_llvm_release_value_ptr(value);
}
static void failure(HeyValue *input, int body, const char *diagnostic) {
  HeyFrameCleanup *before = hey_thread_errors.frames;
  unsigned long long live = iteration_backings_created - iteration_backings_retired;
  HeyRuntimeRecovery recovery;
  volatile int continued = 0;
  hey_runtime_error_silence_push();
  hey_runtime_recovery_push(&recovery);
  if (HEY_RUNTIME_RECOVERY_MARK(&recovery) == 0) {
    HeyValue *result = body ? CALL_FAULT(input) : CALL_COUNT(input);
    hey_llvm_release_value_ptr(result);
    continued = 1;
  }
  hey_runtime_recovery_pop(&recovery, continued ? 0 : 1);
  expect(!continued && hey_thread_errors.count == 1, "failure continued or duplicated diagnostic");
  expect(strcmp(hey_runtime_last_error_message(), diagnostic) == 0, "first diagnostic changed");
  expect(hey_thread_errors.frames == before, "frame survived recovery");
  expect(iteration_backings_created - iteration_backings_retired == live, "recovered iteration leaked a backing");
  hey_runtime_error_silence_pop();hey_runtime_clear_error();
}
static HeyValue parsed(const char *decimal) {
  HeyValue value = hey_nil();
  expect(hey_bigint_parse_decimal(decimal, strlen(decimal), &value), "invalid Int fixture");
  return value;
}
static void bounds_failure(HeyValue *low, HeyValue *high) {
  HeyFrameCleanup *before = hey_thread_errors.frames;
  unsigned long long live = iteration_backings_created - iteration_backings_retired;
  HeyRuntimeRecovery recovery;
  volatile int continued = 0;
  hey_runtime_error_silence_push();hey_runtime_recovery_push(&recovery);
  if (HEY_RUNTIME_RECOVERY_MARK(&recovery) == 0) {
    HeyValue *result = CALL_BOUNDS_FIRST(low, high);
    hey_llvm_release_value_ptr(result);continued = 1;
  }
  hey_runtime_recovery_pop(&recovery, continued ? 0 : 1);
  expect(!continued && hey_thread_errors.count == 1, "invalid dynamic bounds continued");
  expect(strcmp(hey_runtime_last_error_message(), "half-open ranges require integer bounds") == 0, "dynamic bound diagnostic changed");
  expect(hey_thread_errors.frames == before, "bound frame survived recovery");
  expect(iteration_backings_created - iteration_backings_retired == live, "bound temporary backing leaked");
  hey_runtime_error_silence_pop();hey_runtime_clear_error();
}
int main(void) {
  hey_runtime_init();
  const char payload[] = "a long counted\0String inside an iterable";
  HeyValue values[] = {hey_string_from_range(payload, sizeof payload - 1), hey_int(19)};
  HeyValue *array = hey_llvm_box_value(hey_json_array_new_values(2, values));
  HeyValue ints[] = {hey_int(19)};
  HeyValue *fault_array = hey_llvm_box_value(hey_json_array_new_values(1, ints));
  HeyValue *empty = hey_llvm_box_value(hey_json_empty_array());
  HeyValue *string = hey_llvm_box_value(hey_string_from_range("A\xc3\xa9\0Z", 5));
  unsigned char raw[] = {0, 255, 17};
  HeyValue *bytes = hey_llvm_box_value(hey_bytes_from_parts(raw, sizeof raw));
  HeyValue *wrong = hey_llvm_box_value(hey_bool(1));
  HeyValue *nothing = hey_llvm_box_value(hey_nil());
  HeyValue *secret = hey_llvm_box_value(hey_secret_new_builtin(hey_string_from_range(payload, sizeof payload - 1)));
  for (int n = 0; n < 100; n++) {
    integer(CALL_COUNT(array), 2); integer(CALL_COUNT(empty), 0);
    text(CALL_FIRST(array), payload, sizeof payload - 1);
    integer(CALL_LAST(array), 19);
    HeyValue *nil = CALL_FIRST(empty);expect(nil->kind == HEY_NIL, "empty first not Nil");hey_llvm_release_value_ptr(nil);
    integer(CALL_COUNT(string), 4);text(CALL_FIRST(string), "A", 1);text(CALL_LAST(string), "Z", 1);
    integer(CALL_COUNT(bytes), 3);integer(CALL_FIRST(bytes), 0);integer(CALL_LAST(bytes), 17);
    failure(wrong, 0, "len expects a JSON object, JSON array, string, or bytes");
    failure(nothing, 0, "len expects a JSON object, JSON array, string, or bytes");
    failure(secret, 0, "len expects a JSON object, JSON array, string, or bytes");
    failure(fault_array, 1, "arithmetic: / by zero");
    expect(array->kind == HEY_ARRAY && array->as.array_value->count == 2, "borrowed source changed");
  }
  HeyValue *low = hey_llvm_box_value(parsed("9223372036854775807"));
  HeyValue *high = hey_llvm_box_value(parsed("9223372036854775810"));
  for (int n = 0; n < 100; n++) {
    integer(CALL_BOUNDS_COUNT(low, high), 3);
    integer(CALL_BOUNDS_COUNT(high, low), 0);
    HeyValue *first = CALL_BOUNDS_FIRST(low, high);
    expect(hey_int_compare_any(*first, *low) == 0, "dynamic Range first lost exact Int");
    hey_llvm_release_value_ptr(first);
    bounds_failure(low, wrong);bounds_failure(nothing, high);
    bounds_failure(string, high);bounds_failure(low, secret);
  }
  HeyValue *wide_low = hey_llvm_box_value(parsed("-9223372036854775808"));
  HeyValue *wide_high = hey_llvm_box_value(parsed("9223372036854775807"));
  HeyValue *first = CALL_BOUNDS_FIRST(wide_low, wide_high);
  expect(hey_int_compare_any(*first, *wide_low) == 0, "wide lazy Range narrowed its cursor");
  hey_llvm_release_value_ptr(first);
  HeyValue wide = hey_range_until(hey_value_clone(*wide_low), hey_value_clone(*wide_high));
  HeyValue length = hey_json_len(wide), expected_length = parsed("18446744073709551615");
  expect(hey_int_compare_any(length, expected_length) == 0, "wide Range length was truncated");
  hey_value_release(length);hey_value_release(expected_length);
  hey_llvm_release_value_ptr(wide_low);hey_llvm_release_value_ptr(wide_high);
  hey_llvm_release_value_ptr(low);hey_llvm_release_value_ptr(high);
  /* A compiler-node handle may be peeked while live, but an iterator snapshot
   * is owning storage. Only the existing explicit promotion may cross it. */
  HeyValue fields[] = {hey_string("sample.hey"), hey_int(7), hey_string("ready"), hey_string("ready")};
  HeyValue node = hey_compiler_node_make_builtin(hey_string("expr"), hey_json_array_new_values(4, fields));
  HeyValue borrow = hey_compiler_node_read_index_borrowed_builtin(hey_value_clone(node), hey_int(18));
  HeyValue *borrow_box = hey_llvm_box_value(hey_value_clone(borrow));
  failure(borrow_box, 0, "compiler-node borrow cannot be stored in an array; promote it to owned first");
  HeyValue view = hey_compiler_node_borrow_peek(borrow);
  expect(view.kind == HEY_STRING && hey_string_length(&view) == 5, "iteration refusal ended caller borrow");
  HeyValue *promoted = hey_llvm_box_value(hey_compiler_node_borrow_to_owned_builtin(hey_value_clone(borrow)));
  integer(CALL_COUNT(promoted), 5);
  hey_llvm_release_value_ptr(promoted);hey_llvm_release_value_ptr(borrow_box);
  hey_compiler_node_borrow_end_builtin(borrow);hey_value_release(node);
  failure(NULL, 0, "len expects a JSON object, JSON array, string, or bytes");
  HeyValue big = hey_nil();
  expect(hey_bigint_parse_decimal("9223372036854775808", 19, &big), "BigInt index fixture invalid");
  size_t wide_index = 0;
  expect(hey_int_index_size_borrowed(&big, &wide_index) && wide_index == UINT64_C(9223372036854775808), "addressable Int index narrowed to long");
  HeyValue *out_of_range = hey_llvm_json_get_value(array, &big);
  expect(out_of_range->kind == HEY_NIL, "large Int collection index did not return Nil");
  hey_llvm_release_value_ptr(out_of_range);hey_value_release(big);
  /* A snapshot owns an independent COW credit. Updating the original must not
   * change the iterator's length or its element payloads. */
  HeyValue *iterator = hey_llvm_for_begin_value(array);
  HeyValue *changed = hey_llvm_json_push_value_owned(array, wrong);
  array = changed;
  expect(array->as.array_value->count == 3, "source update failed");
  HeyValue zero = hey_int(0);
  array = hey_llvm_json_put_value_owned(array, &zero, wrong);
  expect(hey_llvm_for_advance_i64(iterator) == 1, "snapshot first missing");
  text(hey_llvm_for_current_value(iterator), payload, sizeof payload - 1);
  expect(hey_llvm_for_advance_i64(iterator) == 1, "snapshot second missing");
  integer(hey_llvm_for_current_value(iterator), 19);
  expect(hey_llvm_for_advance_i64(iterator) == 0, "snapshot saw appended input");
  hey_llvm_release_value_ptr(iterator);
  hey_llvm_release_value_ptr(fault_array);
  hey_llvm_release_value_ptr(array);hey_llvm_release_value_ptr(empty);hey_llvm_release_value_ptr(string);hey_llvm_release_value_ptr(bytes);
  hey_llvm_release_value_ptr(wrong);hey_llvm_release_value_ptr(nothing);hey_llvm_release_value_ptr(secret);
  hey_runtime_shutdown();
  expect(iteration_backings_created > 0 && iteration_backings_created == iteration_backings_retired, "backing census not balanced");
  printf("iteration %s backings=%llu retired=%llu live=%llu\n",failed ? "FAIL" : "PASS",iteration_backings_created,iteration_backings_retired,iteration_backings_created-iteration_backings_retired);
  return failed ? 91 : 0;
}
