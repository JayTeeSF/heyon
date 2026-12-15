/* =====================================================================
 * I5 STAGE (b) -- THE COPY-ON-WRITE PROBE.
 *
 * WHY A C DRIVER. The language cannot express an alias: every binding is
 * a copy, so no two Hey names can be made to denote one backing block,
 * and a surviving copy MASKS the very bug this stage risks introducing
 * (the reasoning is written out at the top of
 * test/regression_value_semantics_guard.sh, whose layer 2 exists for
 * the same reason). Calling the runtime ABI directly is the only way to
 * construct the shape stage (b) makes possible -- TWO HeyValues naming
 * ONE HeyJsonObject -- and then assert that a write through one of them
 * is invisible through the other.
 * ===================================================================== */

#if !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "hey_runtime.h"

static int failures = 0;

static void check_json(const char *name, HeyValue borrowed, const char *expected) {
  HeyValue text = hey_json_stringify(hey_value_clone(borrowed));
  char scratch[512];
  char *heap_out = NULL;
  const char *actual = text.kind == HEY_STRING
    ? hey_str_cstr(&text.as.str, scratch, sizeof(scratch), &heap_out)
    : "<not a string>";
  if (strcmp(actual, expected) != 0) {
    printf("  FAIL %-38s expected=%s actual=%s\n", name, expected, actual);
    failures++;
  } else {
    printf("  ok   %-38s %s\n", name, actual);
  }
  free(heap_out);
  hey_value_release(text);
}

static HeyValue make_obj2(const char *k1, HeyValue v1, const char *k2, HeyValue v2) {
  HeyValue o = hey_json_empty_object();
  o = hey_json_put_key(o, k1, v1);
  if (k2) o = hey_json_put_key(o, k2, v2);
  else hey_value_release(v2);
  return o;
}

static HeyValue make_arr3(long x, long y, long z) {
  HeyValue a = hey_json_empty_array();
  a = hey_json_push(a, hey_int(x));
  a = hey_json_push(a, hey_int(y));
  a = hey_json_push(a, hey_int(z));
  return a;
}

static HeyValue *make_subtree_box(void) {
  HeyValue c_arr = hey_json_empty_array();
  for (long i = 1; i <= 8; i++) c_arr = hey_json_push(c_arr, hey_int(i));
  HeyValue b_obj = make_obj2("c", c_arr, NULL, hey_nil());

  HeyValue *ab = hey_llvm_json_object_literal_seed_value(1);
  HeyStr b_key = hey_str_from_bytes("b", 1);
  ab = hey_llvm_json_put_str_value_take_receiver(ab, &b_key, &b_obj);
  hey_value_release(b_obj);

  HeyValue *db = hey_llvm_json_array_literal_seed_value(3);
  for (long i = 1; i <= 3; i++) {
    HeyValue item = make_obj2("e", hey_int(i), NULL, hey_nil());
    db = hey_llvm_json_push_value_take_receiver(db, &item);
    hey_value_release(item);
  }

  HeyValue *root = hey_llvm_json_object_literal_seed_value(2);
  root = hey_llvm_json_put_key_value_owned_take(root, "a", ab);
  root = hey_llvm_json_put_key_value_owned_take(root, "d", db);
  return root;
}

static void run_checks(void) {
  printf("== shared-then-mutate: a write through one alias is invisible through the other ==\n");

  /* put_key on an object */
  {
    HeyValue a = make_obj2("k", hey_int(1), "z", hey_int(26));
    HeyValue b = hey_value_clone(a);                     /* alias under COW */
    HeyValue *box = &b;                                  /* the caller's box */
    HeyStr k_str = hey_str_from_bytes("k", 1);
    HeyValue *out = hey_llvm_json_put_str_i64(box, &k_str, 2);
    check_json("put_key: source unchanged", a, "{\"k\":1,\"z\":26}");
    check_json("put_key: alias unchanged", *box, "{\"k\":1,\"z\":26}");
    check_json("put_key: result written", *out, "{\"k\":2,\"z\":26}");
    hey_value_release(b);
    hey_llvm_release_value_ptr(out);
    hey_value_release(a);
  }

  /* put on an object, the general (HeyValue key) entry point */
  {
    HeyValue a = make_obj2("k", hey_int(1), NULL, hey_nil());
    HeyValue b = hey_value_clone(a);
    HeyValue r = hey_json_put(b, hey_string("j"), hey_int(3));
    check_json("put: source unchanged", a, "{\"k\":1}");
    check_json("put: result written", r, "{\"k\":1,\"j\":3}");
    hey_value_release(r);
    hey_value_release(a);
  }

  /* push -- the family that already mutated in place before stage (b) */
  {
    HeyValue a = make_arr3(1, 2, 3);
    HeyValue b = hey_value_clone(a);
    HeyValue r = hey_json_push(b, hey_int(4));
    check_json("push: source unchanged", a, "[1,2,3]");
    check_json("push: result written", r, "[1,2,3,4]");
    hey_value_release(r);
    hey_value_release(a);
  }

  /* indexed array store, through the compiled ABI shim */
  {
    HeyValue a = make_arr3(10, 20, 30);
    HeyValue b = hey_value_clone(a);
    HeyValue *box = &b;
    HeyValue *out = hey_llvm_array_set_i64(box, 0, 99);
    check_json("put_index: source unchanged", a, "[10,20,30]");
    check_json("put_index: alias unchanged", *box, "[10,20,30]");
    check_json("put_index: result written", *out, "[99,20,30]");
    hey_value_release(b);
    hey_llvm_release_value_ptr(out);
    hey_value_release(a);
  }

  /* THE TRANSITIVE CASE. A copy-on-write copy is SHALLOW -- it shares its
   * children with the value it was copied from -- so a write to a CHILD
   * of the copy must copy that child too. */
  {
    HeyValue a = make_obj2("inner", make_obj2("v", hey_int(1), NULL, hey_nil()), "tag", hey_string("o"));
    HeyValue b = hey_value_clone(a);
    HeyValue *outer = &b;
    HeyStr tag_key = hey_str_from_bytes("tag", 3);
    HeyStr inner_key = hey_str_from_bytes("inner", 5);
    HeyStr v_key = hey_str_from_bytes("v", 1);
    HeyValue p_val = hey_string("p");
    HeyValue *copy = hey_llvm_json_put_str_value(outer, &tag_key, &p_val);   /* spine copy; children shared */
    hey_value_release(p_val);
    HeyValue child = hey_json_get_key(hey_value_clone(*copy), "inner");
    HeyValue *child_box = &child;
    HeyValue *child2 = hey_llvm_json_put_str_i64(child_box, &v_key, 2);
    HeyValue *copy2 = hey_llvm_json_put_str_value(copy, &inner_key, child2);
    check_json("transitive: original unchanged", a, "{\"inner\":{\"v\":1},\"tag\":\"o\"}");
    check_json("transitive: spine copy unchanged", *copy, "{\"inner\":{\"v\":1},\"tag\":\"p\"}");
    check_json("transitive: rewritten child", *copy2, "{\"inner\":{\"v\":2},\"tag\":\"p\"}");
    hey_value_release(b);
    hey_llvm_release_value_ptr(copy);
    hey_value_release(child);
    hey_llvm_release_value_ptr(child2);
    hey_llvm_release_value_ptr(copy2);
    hey_value_release(a);
  }

  /* SELF-EMBEDDING, the acyclicity trip-wire's ABI form: storing a value
   * into itself must store a COPY, in either mode, and serialization must
   * terminate. */
  {
    HeyValue a = make_obj2("v", hey_int(1), NULL, hey_nil());
    HeyValue boxed = hey_value_clone(a);
    HeyValue selfv = hey_value_clone(a);
    HeyStr self_key = hey_str_from_bytes("self", 4);
    HeyValue *out = hey_llvm_json_put_str_value(&boxed, &self_key, &selfv);
    check_json("self-embed: stored a copy, not a cycle", *out, "{\"v\":1,\"self\":{\"v\":1}}");
    check_json("self-embed: source unchanged", a, "{\"v\":1}");
    hey_value_release(boxed);
    hey_value_release(selfv);
    hey_llvm_release_value_ptr(out);
    hey_value_release(a);
  }

  /* MANY ALIASES, then a write through each in turn. */
  {
    HeyValue a = make_obj2("n", hey_int(0), NULL, hey_nil());
    HeyValue aliases[8];
    for (int i = 0; i < 8; i++) aliases[i] = hey_value_clone(a);
    for (int i = 0; i < 8; i++) {
      HeyValue r = hey_json_put_key(aliases[i], "n", hey_int(i + 1));
      hey_value_release(r);
    }
    check_json("eight aliases written: source unchanged", a, "{\"n\":0}");
    hey_value_release(a);
  }
}

/* --------------------------------------------------------------------- */

static double now_ns(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (double)ts.tv_sec * 1e9 + (double)ts.tv_nsec;
}

static void run_bench(long keys, long reps) {
  char **key_sds = (char **)malloc((size_t)keys * sizeof(char *));
  HeyStr *key_strs = (HeyStr *)malloc((size_t)keys * sizeof(HeyStr));
  for (long i = 0; i < keys; i++) {
    char text[32];
    int length = snprintf(text, sizeof(text), "k%ld", i);
    key_sds[i] = hey_sds_new(text, (size_t)length);
    key_strs[i] = hey_str_from_sds(key_sds[i]);
  }

  /* OWNED: the transient-literal accumulator. Sole-owned by construction,
   * so under COW every put is an in-place store and the whole chain is
   * O(N) instead of O(N^2). */
  double t0 = now_ns();
  for (long r = 0; r < reps; r++) {
    HeyValue *acc = hey_llvm_json_object_literal_seed_value(0);
    for (long i = 0; i < keys; i++) {
      acc = hey_llvm_json_put_key_i64_owned(acc, key_sds[i], i);
    }
    hey_llvm_release_value_ptr(acc);
  }
  double owned_ns = (now_ns() - t0) / (double)(reps * keys);

  /* SHARED: the ordinary ABI shape. The caller's box outlives the call, so
   * the uniqueness test must NOT fire and COW must copy the spine. */
  double t1 = now_ns();
  for (long r = 0; r < reps; r++) {
    HeyValue *acc = hey_llvm_json_object_literal_seed_value(0);
    for (long i = 0; i < keys; i++) {
      HeyValue *next = hey_llvm_json_put_str_i64(acc, &key_strs[i], i);
      hey_llvm_release_value_ptr(acc);
      acc = next;
    }
    hey_llvm_release_value_ptr(acc);
  }
  double shared_ns = (now_ns() - t1) / (double)(reps * keys);

  /* PUSH: the array accumulator, ordinary shape. */
  double t2 = now_ns();
  for (long r = 0; r < reps; r++) {
    HeyValue *acc = hey_llvm_json_array_literal_seed_value(0);
    for (long i = 0; i < keys; i++) {
      HeyValue *next = hey_llvm_json_push_i64(acc, i);
      hey_llvm_release_value_ptr(acc);
      acc = next;
    }
    hey_llvm_release_value_ptr(acc);
  }
  double push_ns = (now_ns() - t2) / (double)(reps * keys);

  /* NESTED: the same shared-shape chain, but every value is a SUBTREE
   * instead of an int. */
  HeyValue *subtree_src = make_subtree_box();
  double t3 = now_ns();
  for (long r = 0; r < reps; r++) {
    HeyValue *acc = hey_llvm_json_object_literal_seed_value(0);
    for (long i = 0; i < keys; i++) {
      HeyValue *next = hey_llvm_json_put_str_value(acc, &key_strs[i], subtree_src);
      hey_llvm_release_value_ptr(acc);
      acc = next;
    }
    hey_llvm_release_value_ptr(acc);
  }
  double nested_ns = (now_ns() - t3) / (double)(reps * keys);
  hey_llvm_release_value_ptr(subtree_src);

  for (long i = 0; i < keys; i++) {
    hey_str_release(&key_strs[i]);
    hey_sds_release(key_sds[i]);
  }
  free(key_strs);
  free(key_sds);
  printf("keys=%ld reps=%ld\n", keys, reps);
  printf("owned_put_ns_per_op=%.1f\n", owned_ns);
  printf("shared_put_ns_per_op=%.1f\n", shared_ns);
  printf("push_ns_per_op=%.1f\n", push_ns);
  printf("nested_put_ns_per_op=%.1f\n", nested_ns);
}

int main(int argc, char **argv) {
  const char *mode = argc > 1 ? argv[1] : "check";
  setvbuf(stdout, NULL, _IOLBF, 0);
  hey_runtime_init();
  if (strcmp(mode, "bench") == 0) {
    long keys = argc > 2 ? strtol(argv[2], NULL, 10) : 200;
    long reps = argc > 3 ? strtol(argv[3], NULL, 10) : 200;
    run_bench(keys, reps);
    return 0;
  }
  run_checks();
  if (failures) {
    printf("rc_cow_probe: %d FAILED\n", failures);
    return 1;
  }
  printf("rc_cow_probe: all cases ok\n");
  return 0;
}
