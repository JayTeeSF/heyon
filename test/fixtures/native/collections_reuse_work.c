#include "jyt_runtime.h"
#include <stdio.h>
#include <stdlib.h>
extern JytValue *hey_fn_Collections__take(JytValue *, JytValue *);
extern JytValue *hey_fn_Collections__sort_by(JytValue *, JytValue *);
static long key_calls;
static JytValue *identity_key(JytValue **args, long argc) {
  if (argc != 1) abort();
  ++key_calls;
  return jyt_llvm_value_clone_ptr(args[0]);
}
static long clone_count(void) {
  JytValue *stats = jyt_llvm_allocations_value();
  JytValue *value = jyt_llvm_json_get_key_value(stats, JYT_SDS("clones"));
  long count = jyt_llvm_value_to_i64(value);
  jyt_llvm_release_value_ptr(value);
  jyt_llvm_release_value_ptr(stats);
  return count;
}
static int check_order(JytValue *v, long n, int ascending) {
  if (jyt_llvm_json_len_i64(v) != n) return 0;
  for (long i = 0; i < n; ++i) {
    JytValue *x = jyt_llvm_json_get_index_value(v, i);
    long actual = jyt_llvm_value_to_i64(x);
    jyt_llvm_release_value_ptr(x);
    if (actual != (ascending ? i + 1 : n - i)) return 0;
  }
  return 1;
}
int main(void) {
  jyt_runtime_init();
  int failures = 0;
  JytValue *key = hey_llvm_callable_direct_value("identity_key", 1, identity_key);
  const long sizes[] = {64, 256, 1024};
  for (unsigned k = 0; k < sizeof(sizes) / sizeof(sizes[0]); ++k) {
    long n = sizes[k], levels = 0;
    for (long q = n; q > 1; q /= 2) ++levels;
    JytValue *source = hey_llvm_json_parse_cstr(HEY_SDS_ARG("[]"));
    for (long i = n; i > 0; --i) source = jyt_llvm_json_push_i64_owned(source, i);
    JytValue *saved = jyt_llvm_value_clone_ptr(source);
    JytValue *count = jyt_llvm_int_value(n);
    hey_llvm_allocations_reset();
    JytValue *taken = hey_fn_Collections__take(source, count);
    long take_copies = clone_count();
    hey_llvm_allocations_reset();
    key_calls = 0;
    JytValue *sorted = hey_fn_Collections__sort_by(source, key);
    long sort_copies = clone_count();
    if (!check_order(taken, n, 0) || !check_order(sorted, n, 1) ||
        !check_order(source, n, 0) || !check_order(saved, n, 0) || key_calls != n) {
      fputs("FAIL: value/order/alias/key multiplicity\n", stderr); ++failures;
    }
    long take_bound = 12 * n + 32, sort_bound = 32 * n * (levels + 1);
    printf("collections_work n=%ld take_clones=%ld take_bound=%ld sort_clones=%ld sort_bound=%ld\n",
           n, take_copies, take_bound, sort_copies, sort_bound);
    if (take_copies <= 0 || sort_copies <= 0) { fputs("FAIL: counters inactive\n", stderr); ++failures; }
    if (take_copies > take_bound || sort_copies > sort_bound) {
      fputs("FAIL: repeated aggregate copying exceeds work bound\n", stderr); ++failures;
    }
    jyt_llvm_release_value_ptr(count);
    jyt_llvm_release_value_ptr(taken);
    jyt_llvm_release_value_ptr(sorted);
    jyt_llvm_release_value_ptr(source);
    if (!check_order(saved, n, 0)) { fputs("FAIL: retained alias died\n", stderr); ++failures; }
    jyt_llvm_release_value_ptr(saved);
  }
  jyt_llvm_release_value_ptr(key);
  jyt_runtime_shutdown();
  if (failures) return 1;
  puts("collections_reuse_work=PASS values aliases key-once copy-bounds");
  return 0;
}
