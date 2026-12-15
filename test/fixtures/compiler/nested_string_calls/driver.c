#include "hey_runtime.h"
#include <stdio.h>
#include <string.h>
extern HeyValue *nested_consumer(HeyValue *);
extern HeyValue *nested_return(HeyValue *);
extern HeyValue *nested_runtime(HeyValue *);
extern HeyValue *hey_f0_3(HeyValue *);
extern HeyValue *spread_boolean(HeyValue *, HeyValue *);
extern HeyValue *protocol_length(HeyValue *);
extern HeyValue *heap_last(HeyValue *);
extern HeyValue *comparison_argument(HeyValue *, HeyValue *);
extern HeyValue *detail_argument(HeyValue *, HeyValue *);
static int check(HeyValue *value, const char *expected) {
  char *actual = hey_llvm_value_to_raw_string_cstr(value);
  int ok = strcmp(actual, expected) == 0;
  if (!ok) fprintf(stderr, "expected=[%s] got=[%s]\n", expected, actual);
  hey_llvm_release_string_ptr(actual);
  return ok;
}
int main(int argc, char **argv) {
  hey_runtime_init();
  if (argc > 1 && strcmp(argv[1], "collision") == 0) {
    /* result.length on a map is its Int length property, and len of an Int fails fast (b39d9e958). */
    HeyValue *collision = hey_llvm_json_parse_cstr(HEY_SDS_ARG("{\"length\":[1,2]}"));
    HeyValue *length_result = protocol_length(collision);
    fprintf(stderr, "collision answered [%s] instead of failing\n", hey_llvm_value_to_raw_string_cstr(length_result));
    return 17;
  }
  HeyValue *input = hey_llvm_string_value(HEY_SDS_ARG(" AbC "));
  HeyValue *different = hey_llvm_string_value(HEY_SDS_ARG("different"));
  for (int n = 0; n < 1000; ++n) {
    HeyValue *equal = comparison_argument(input, input);
    HeyValue *unequal = comparison_argument(input, different);
    HeyValue *detail = detail_argument(input, different);
    if (!check(equal, "true") || !check(unequal, "false")) return 19;
    if (!check(detail, " AbC : different")) return 20;
    hey_llvm_release_value_ptr(detail);
    hey_llvm_release_value_ptr(equal);
    hey_llvm_release_value_ptr(unequal);
  }
  hey_llvm_release_value_ptr(different);
  HeyValue *heap = hey_llvm_json_parse_cstr(HEY_SDS_ARG("{\"items\":[10,20,30]}"));
  for (int n = 0; n < 1000; ++n) {
    HeyValue *last = heap_last(heap);
    if (!check(last, "30")) return 18;
    hey_llvm_release_value_ptr(last);
  }
  hey_llvm_release_value_ptr(heap);
  HeySds vertices_json[] = {HEY_SDS_ARG("[]"), HEY_SDS_ARG("[1,2]"), HEY_SDS_ARG("[1,2,3]")};
  const char *expected_connected[] = {"true", "true", "false"};
  HeyValue *graph = hey_llvm_json_parse_cstr(HEY_SDS_ARG("{\"edges\":[1]}"));
  for (int i = 0; i < 3; ++i) {
    HeyValue *vertices = hey_llvm_json_parse_cstr(vertices_json[i]);
    for (int n = 0; n < 1000; ++n) {
      HeyValue *result = spread_boolean(graph, vertices);
      HeyValue *connected = hey_llvm_json_get_key_value(result, HEY_SDS("connected"));
      if (!check(connected, expected_connected[i])) return 16;
      hey_llvm_release_value_ptr(connected);
      hey_llvm_release_value_ptr(result);
    }
    hey_llvm_release_value_ptr(vertices);
  }
  hey_llvm_release_value_ptr(graph);
  for (int n = 0; n < 1000; ++n) {
    HeyValue *result = nested_consumer(input);
    if (!check(result, "prefix: :Ab")) return 11;
    hey_llvm_release_value_ptr(result);
    result = nested_return(input);
    if (!check(result, "AbC")) return 12;
    hey_llvm_release_value_ptr(result);
    result = nested_runtime(input);
    if (!check(result, "AbC")) return 13;
    hey_llvm_release_value_ptr(result);
    result = hey_f0_3(input);
    if (!check(result, " abc ")) return 14;
    hey_llvm_release_value_ptr(result);
    if (!check(input, " AbC ")) return 15;
  }
  hey_llvm_release_value_ptr(input);
  hey_runtime_shutdown();
  puts("nested-string-runtime=PASS iterations=1000 caller-survives");
  return 0;
}
