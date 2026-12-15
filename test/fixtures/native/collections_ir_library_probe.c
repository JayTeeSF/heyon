#include "hey_runtime.h"
#include <stdio.h>
#include <stdlib.h>

extern HeyValue *hey_fn_Collections__take(HeyValue *, HeyValue *);
extern HeyValue *hey_fn_Collections__sort_by(HeyValue *, HeyValue *);
extern HeyValue *hey_fn_Collections__sort_by_desc(HeyValue *, HeyValue *);
static long key_calls;
static int failures;
static HeyValue *key_entry(HeyValue **args, long argc) {
  if (argc != 1) abort();
  key_calls++;
  return hey_llvm_json_get_key_value(args[0], HEY_SDS("key"));
}
static void check_json(const char *label, HeyValue *actual, HeySds json) {
  HeyValue *expected = hey_llvm_json_parse_cstr(json);
  if (!hey_llvm_value_eq_i64(actual, expected)) {
    fprintf(stderr, "FAIL: %s\n", label);
    failures++;
  }
  hey_llvm_release_value_ptr(expected);
}
int main(void) {
  hey_runtime_init();
  HeySds original = HEY_SDS_ARG("[{\"key\":2,\"label\":\"a\"},{\"key\":1,\"label\":\"b\"},{\"key\":2,\"label\":\"c\"},{\"key\":1,\"label\":\"d\"}]");
  HeyValue *source = hey_llvm_json_parse_cstr(original);
  HeyValue *alias = hey_llvm_value_clone_ptr(source);
  HeyValue *key = hey_llvm_callable_direct_value("key", 1, key_entry);
  HeyValue *sorted = hey_fn_Collections__sort_by(source, key);
  check_json("stable ascending", sorted, HEY_SDS_ARG("[{\"key\":1,\"label\":\"b\"},{\"key\":1,\"label\":\"d\"},{\"key\":2,\"label\":\"a\"},{\"key\":2,\"label\":\"c\"}]"));
  if (key_calls != 4) { fprintf(stderr, "FAIL: key evaluated %ld times, expected 4\n", key_calls); failures++; }
  key_calls = 0;
  HeyValue *desc = hey_fn_Collections__sort_by_desc(source, key);
  check_json("stable descending", desc, HEY_SDS_ARG("[{\"key\":2,\"label\":\"a\"},{\"key\":2,\"label\":\"c\"},{\"key\":1,\"label\":\"b\"},{\"key\":1,\"label\":\"d\"}]"));
  if (key_calls != 4) { fprintf(stderr, "FAIL: descending key count\n"); failures++; }
  HeyValue *count = hey_llvm_json_parse_cstr(HEY_SDS_ARG("1.5"));
  HeyValue *taken = hey_fn_Collections__take(source, count);
  check_json("fractional prefix", taken, HEY_SDS_ARG("[{\"key\":2,\"label\":\"a\"},{\"key\":1,\"label\":\"b\"}]"));
  check_json("source unchanged", source, original);
  check_json("alias unchanged", alias, original);
  hey_llvm_release_value_ptr(sorted);
  hey_llvm_release_value_ptr(desc);
  hey_llvm_release_value_ptr(taken);
  hey_llvm_release_value_ptr(count);
  hey_llvm_release_value_ptr(key);
  hey_llvm_release_value_ptr(source);
  check_json("alias survives all result releases", alias, original);
  hey_llvm_release_value_ptr(alias);
  hey_runtime_shutdown();
  if (failures) return 1;
  puts("collections_real_ir=PASS stable_sort=2 key_once=true fractional_take=true aliases=preserved");
  return 0;
}
