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

static void check_slice(const char *label, JytValue source, long start,
                        long count, const char *expected) {
  JytValue length_argument = jyt_value_clone(source);
  watched_input = length_argument.as.string_value;
  input_walks = 0;
  JytValue length = jyt_json_len(length_argument);
  watched_input = NULL;
  if (length.kind != JYT_INT || length.as.int_value != (long)source.as.str.length || input_walks != 0) {
    fprintf(stderr, "FAIL: %s len changed bytes or rescanned input %zu time(s)\n", label, input_walks);
    failures++;
  }
  jyt_value_release(length);
  JytValue argument = jyt_value_clone(source);
  watched_input = argument.as.string_value;
  input_walks = 0;
  JytValue sliced = jyt_slice_builtin(argument, jyt_int(start), jyt_int(count));
  watched_input = NULL;
  if (sliced.kind != JYT_STRING || strcmp(sliced.as.string_value, expected) != 0 ||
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
  jyt_value_release(sliced);
  jyt_value_release(source);
}

static void check_borrowed_field_length(void) {
  JytValue fields[] = {jyt_string("sample.jyt"), jyt_int(7), jyt_string("ready"), jyt_string("ready")};
  JytValue node = hey_compiler_node_make_builtin(jyt_string("expr"), jyt_json_array_new_values(4, fields));
  JytValue borrow = hey_compiler_node_read_index_borrowed_builtin(jyt_value_clone(node), jyt_int(18));
  JytValue view = hey_compiler_node_borrow_peek(borrow);
  watched_input = view.as.string_value;
  input_walks = 0;
  JytValue length = jyt_json_len(jyt_value_clone(borrow));
  watched_input = NULL;
  JytValue still_live = hey_compiler_node_borrow_peek(borrow);
  if (length.kind != JYT_INT || length.as.int_value != 5 || input_walks != 0 ||
      still_live.kind != JYT_STRING || strcmp(still_live.as.string_value, "ready") != 0) {
    fputs("FAIL: borrowed field length rescanned or invalidated its live owner\n", stderr);
    failures++;
  }
  jyt_value_release(length);
  hey_compiler_node_borrow_end_builtin(borrow);
  jyt_value_release(node);
}

int main(void) {
  jyt_runtime_init();
  check_slice("middle", jyt_string("abcdef"), 2, 3, "cde");
  check_slice("whole", jyt_string("abcdef"), 0, LONG_MAX, "abcdef");
  check_slice("clipped end", jyt_string("abcdef"), 4, LONG_MAX, "ef");
  check_slice("past end", jyt_string("abcdef"), LONG_MAX, 1, "");
  check_slice("empty", jyt_string(""), 0, LONG_MAX, "");
  check_slice("null constructor", jyt_string(NULL), 0, 1, "");
  check_slice("zero count", jyt_string("abcdef"), 2, 0, "");
  check_slice("UTF-8 bytes", jyt_string("a\xc3\xa9z"), 1, 2, "\xc3\xa9");
  check_slice("byte fragment", jyt_string("a\xc3\xa9z"), 2, 1, "\xa9");
  JytValue suffix = jyt_slice_builtin(jyt_string("prefix:suffix"), jyt_int(7), jyt_int(6));
  check_slice("slice of slice", suffix, 1, 3, "uff");
  for (size_t width = 1000; width <= 16000; width *= 4) {
    char *data = malloc(width + 1);
    if (!data) return 2;
    memset(data, 'x', width);
    data[width] = '\0';
    JytValue source = jyt_string(data);
    free(data);
    for (size_t i = 0; i < 5; i++) {
      check_slice("wide source one-byte read", jyt_value_clone(source), (long)(width / 2), 1, "x");
    }
    jyt_value_release(source);
  }
  check_borrowed_field_length();
  jyt_runtime_shutdown();
  if (failures) return 1;
  puts("string_slice_cached_length=ok cases=25 len_cases=26 input_length_walks=0 aliases=preserved");
  return 0;
}
