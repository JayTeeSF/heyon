#include "hey_compiler_nodes.h"
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Only the test runtime object replaces strlen with this wrapper. Count walks
 * of the slice INPUT, not construction or verification of its small result. */
static _Thread_local const char *watched_input;
static _Thread_local size_t input_walks;
static int failures;

size_t hey_test_strlen(const char *text) {
  if (text == watched_input) input_walks++;
  return strlen(text);
}

static void check_slice(const char *label, HeyValue source, long start,
                        long count, const char *expected) {
  HeyValue length_argument = hey_value_clone(source);
  watched_input = length_argument.as.string_value;
  input_walks = 0;
  HeyValue length = hey_json_len(length_argument);
  watched_input = NULL;
  if (length.kind != HEY_INT || length.as.int_value != (long)source.as.str.length || input_walks != 0) {
    fprintf(stderr, "FAIL: %s len changed bytes or rescanned input %zu time(s)\n", label, input_walks);
    failures++;
  }
  hey_value_release(length);
  HeyValue argument = hey_value_clone(source);
  watched_input = argument.as.string_value;
  input_walks = 0;
  HeyValue sliced = hey_slice_builtin(argument, hey_int(start), hey_int(count));
  watched_input = NULL;
  if (sliced.kind != HEY_STRING || strcmp(sliced.as.string_value, expected) != 0 ||
      sliced.as.str.length != strlen(expected)) {
    fprintf(stderr, "FAIL: %s changed sliced bytes or cached result length\n", label);
    failures++;
  }
  if (input_walks != 0) {
    fprintf(stderr, "FAIL: %s rescanned its input %zu time(s)\n", label, input_walks);
    failures++;
  }
  /* The remaining owner must survive release of the argument and result. */
  if (source.as.str.length != strlen(source.as.string_value)) {
    fprintf(stderr, "FAIL: %s damaged the shared source\n", label);
    failures++;
  }
  hey_value_release(sliced);
  hey_value_release(source);
}

static void check_borrowed_field_length(void) {
  HeyValue fields[] = {hey_string("sample.hey"), hey_int(7), hey_string("ready"), hey_string("ready")};
  HeyValue node = hey_compiler_node_make_builtin(hey_string("expr"), hey_json_array_new_values(4, fields));
  HeyValue borrow = hey_compiler_node_read_index_borrowed_builtin(hey_value_clone(node), hey_int(18));
  HeyValue view = hey_compiler_node_borrow_peek(borrow);
  watched_input = view.as.string_value;
  input_walks = 0;
  HeyValue length = hey_json_len(hey_value_clone(borrow));
  watched_input = NULL;
  HeyValue still_live = hey_compiler_node_borrow_peek(borrow);
  if (length.kind != HEY_INT || length.as.int_value != 5 || input_walks != 0 ||
      still_live.kind != HEY_STRING || strcmp(still_live.as.string_value, "ready") != 0) {
    fputs("FAIL: borrowed field length rescanned or invalidated its live owner\n", stderr);
    failures++;
  }
  hey_value_release(length);
  hey_compiler_node_borrow_end_builtin(borrow);
  hey_value_release(node);
}

int main(void) {
  hey_runtime_init();
  check_slice("middle", hey_string("abcdef"), 2, 3, "cde");
  check_slice("whole", hey_string("abcdef"), 0, LONG_MAX, "abcdef");
  check_slice("clipped end", hey_string("abcdef"), 4, LONG_MAX, "ef");
  check_slice("past end", hey_string("abcdef"), LONG_MAX, 1, "");
  check_slice("empty", hey_string(""), 0, LONG_MAX, "");
  check_slice("null constructor", hey_string(NULL), 0, 1, "");
  check_slice("zero count", hey_string("abcdef"), 2, 0, "");
  check_slice("UTF-8 bytes", hey_string("a\xc3\xa9z"), 1, 2, "\xc3\xa9");
  check_slice("byte fragment", hey_string("a\xc3\xa9z"), 2, 1, "\xa9");
  HeyValue suffix = hey_slice_builtin(hey_string("prefix:suffix"), hey_int(7), hey_int(6));
  check_slice("slice of slice", suffix, 1, 3, "uff");
  for (size_t width = 1000; width <= 16000; width *= 4) {
    char *data = malloc(width + 1);
    if (!data) return 2;
    memset(data, 'x', width);
    data[width] = '\0';
    HeyValue source = hey_string(data);
    free(data);
    for (size_t i = 0; i < 5; i++) {
      check_slice("wide source one-byte read", hey_value_clone(source), (long)(width / 2), 1, "x");
    }
    hey_value_release(source);
  }
  check_borrowed_field_length();
  hey_runtime_shutdown();
  if (failures) return 1;
  puts("string_slice_cached_length=ok cases=25 len_cases=26 input_length_walks=0 aliases=preserved");
  return 0;
}
