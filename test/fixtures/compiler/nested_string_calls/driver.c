#include "jyt_runtime.h"
#include <stdio.h>
#include <string.h>
extern JytValue *nested_consumer(JytValue *);
extern JytValue *nested_return(JytValue *);
extern JytValue *nested_runtime(JytValue *);
extern JytValue *hey_f0_3(JytValue *);
extern JytValue *spread_boolean(JytValue *, JytValue *);
extern JytValue *protocol_length(JytValue *);
extern JytValue *heap_last(JytValue *);
extern JytValue *comparison_argument(JytValue *, JytValue *);
extern JytValue *detail_argument(JytValue *, JytValue *);
static int check(JytValue *value, const char *expected) {
  char *actual = hey_llvm_value_to_raw_string_cstr(value);
  int ok = strcmp(actual, expected) == 0;
  if (!ok) fprintf(stderr, "expected=[%s] got=[%s]\n", expected, actual);
  jyt_llvm_release_string_ptr(actual);
  return ok;
}
int main(int argc, char **argv) {
  jyt_runtime_init();
  if (argc > 1 && strcmp(argv[1], "collision") == 0) {
    /* result.length on a map is its Int length property, and len of an Int fails fast (b39d9e958). */
    JytValue *collision = hey_llvm_json_parse_cstr(HEY_SDS_ARG("{\"length\":[1,2]}"));
    JytValue *length_result = protocol_length(collision);
    fprintf(stderr, "collision answered [%s] instead of failing\n", hey_llvm_value_to_raw_string_cstr(length_result));
    return 17;
  }
  JytValue *input = hey_llvm_string_value(HEY_SDS_ARG(" AbC "));
  JytValue *different = hey_llvm_string_value(HEY_SDS_ARG("different"));
  for (int n = 0; n < 1000; ++n) {
    JytValue *equal = comparison_argument(input, input);
    JytValue *unequal = comparison_argument(input, different);
    JytValue *detail = detail_argument(input, different);
    if (!check(equal, "true") || !check(unequal, "false")) return 19;
    if (!check(detail, " AbC : different")) return 20;
    jyt_llvm_release_value_ptr(detail);
    jyt_llvm_release_value_ptr(equal);
    jyt_llvm_release_value_ptr(unequal);
  }
  jyt_llvm_release_value_ptr(different);
  JytValue *heap = hey_llvm_json_parse_cstr(HEY_SDS_ARG("{\"items\":[10,20,30]}"));
  for (int n = 0; n < 1000; ++n) {
    JytValue *last = heap_last(heap);
    if (!check(last, "30")) return 18;
    jyt_llvm_release_value_ptr(last);
  }
  jyt_llvm_release_value_ptr(heap);
  JytSds vertices_json[] = {HEY_SDS_ARG("[]"), HEY_SDS_ARG("[1,2]"), HEY_SDS_ARG("[1,2,3]")};
  const char *expected_connected[] = {"true", "true", "false"};
  JytValue *graph = hey_llvm_json_parse_cstr(HEY_SDS_ARG("{\"edges\":[1]}"));
  for (int i = 0; i < 3; ++i) {
    JytValue *vertices = hey_llvm_json_parse_cstr(vertices_json[i]);
    for (int n = 0; n < 1000; ++n) {
      JytValue *result = spread_boolean(graph, vertices);
      JytValue *connected = jyt_llvm_json_get_key_value(result, JYT_SDS("connected"));
      if (!check(connected, expected_connected[i])) return 16;
      jyt_llvm_release_value_ptr(connected);
      jyt_llvm_release_value_ptr(result);
    }
    jyt_llvm_release_value_ptr(vertices);
  }
  jyt_llvm_release_value_ptr(graph);
  for (int n = 0; n < 1000; ++n) {
    JytValue *result = nested_consumer(input);
    if (!check(result, "prefix: :Ab")) return 11;
    jyt_llvm_release_value_ptr(result);
    result = nested_return(input);
    if (!check(result, "AbC")) return 12;
    jyt_llvm_release_value_ptr(result);
    result = nested_runtime(input);
    if (!check(result, "AbC")) return 13;
    jyt_llvm_release_value_ptr(result);
    result = hey_f0_3(input);
    if (!check(result, " abc ")) return 14;
    jyt_llvm_release_value_ptr(result);
    if (!check(input, " AbC ")) return 15;
  }
  jyt_llvm_release_value_ptr(input);
  jyt_runtime_shutdown();
  puts("nested-string-runtime=PASS iterations=1000 caller-survives");
  return 0;
}
