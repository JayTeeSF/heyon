/* =====================================================================
 * I5 STAGE (b) -- THE COPY-ON-WRITE PROBE.
 *
 * WHY A C DRIVER. The language cannot express an alias: every binding is
 * a copy, so no two Hey names can be made to denote one backing block,
 * and a surviving copy MASKS the very bug this stage risks introducing
 * (the reasoning is written out at the top of
 * test/regression_value_semantics_guard.sh, whose layer 2 exists for
 * the same reason). Calling the runtime ABI directly is the only way to
 * construct the shape stage (b) makes possible -- TWO JytValues naming
 * ONE JytJsonObject -- and then assert that a write through one of them
 * is invisible through the other.
 * ===================================================================== */

#if !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "jyt_runtime.h"

static int failures = 0;

static void check_json(const char *name, JytValue borrowed, const char *expected) {
  JytValue text = jyt_json_stringify(jyt_value_clone(borrowed));
  char scratch[512];
  char *heap_out = NULL;
  const char *actual = text.kind == JYT_STRING
    ? jyt_str_cstr(&text.as.str, scratch, sizeof(scratch), &heap_out)
    : "<not a string>";
  if (strcmp(actual, expected) != 0) {
    printf("  FAIL %-38s expected=%s actual=%s\n", name, expected, actual);
    failures++;
  } else {
    printf("  ok   %-38s %s\n", name, actual);
  }
  free(heap_out);
  jyt_value_release(text);
}

static JytValue make_obj2(const char *k1, JytValue v1, const char *k2, JytValue v2) {
  JytValue o = jyt_json_empty_object();
  o = jyt_json_put_key(o, k1, v1);
  if (k2) o = jyt_json_put_key(o, k2, v2);
  else jyt_value_release(v2);
  return o;
}

static JytValue make_arr3(long x, long y, long z) {
  JytValue a = jyt_json_empty_array();
  a = jyt_json_push(a, jyt_int(x));
  a = jyt_json_push(a, jyt_int(y));
  a = jyt_json_push(a, jyt_int(z));
  return a;
}

static JytValue *make_subtree_box(void) {
  JytValue c_arr = jyt_json_empty_array();
  for (long i = 1; i <= 8; i++) c_arr = jyt_json_push(c_arr, jyt_int(i));
  JytValue b_obj = make_obj2("c", c_arr, NULL, jyt_nil());

  JytValue *ab = jyt_llvm_json_object_literal_seed_value(1);
  JytStr b_key = jyt_str_from_bytes("b", 1);
  ab = jyt_llvm_json_put_str_value_take_receiver(ab, &b_key, &b_obj);
  jyt_value_release(b_obj);

  JytValue *db = jyt_llvm_json_array_literal_seed_value(3);
  for (long i = 1; i <= 3; i++) {
    JytValue item = make_obj2("e", jyt_int(i), NULL, jyt_nil());
    db = jyt_llvm_json_push_value_take_receiver(db, &item);
    jyt_value_release(item);
  }

  JytValue *root = jyt_llvm_json_object_literal_seed_value(2);
  root = jyt_llvm_json_put_key_value_owned_take(root, "a", ab);
  root = jyt_llvm_json_put_key_value_owned_take(root, "d", db);
  return root;
}

static void run_checks(void) {
  printf("== shared-then-mutate: a write through one alias is invisible through the other ==\n");

  /* put_key on an object */
  {
    JytValue a = make_obj2("k", jyt_int(1), "z", jyt_int(26));
    JytValue b = jyt_value_clone(a);                     /* alias under COW */
    JytValue *box = &b;                                  /* the caller's box */
    JytStr k_str = jyt_str_from_bytes("k", 1);
    JytValue *out = jyt_llvm_json_put_str_i64(box, &k_str, 2);
    check_json("put_key: source unchanged", a, "{\"k\":1,\"z\":26}");
    check_json("put_key: alias unchanged", *box, "{\"k\":1,\"z\":26}");
    check_json("put_key: result written", *out, "{\"k\":2,\"z\":26}");
    jyt_value_release(b);
    jyt_llvm_release_value_ptr(out);
    jyt_value_release(a);
  }

  /* put on an object, the general (JytValue key) entry point */
  {
    JytValue a = make_obj2("k", jyt_int(1), NULL, jyt_nil());
    JytValue b = jyt_value_clone(a);
    JytValue r = jyt_json_put(b, jyt_string("j"), jyt_int(3));
    check_json("put: source unchanged", a, "{\"k\":1}");
    check_json("put: result written", r, "{\"k\":1,\"j\":3}");
    jyt_value_release(r);
    jyt_value_release(a);
  }

  /* push -- the family that already mutated in place before stage (b) */
  {
    JytValue a = make_arr3(1, 2, 3);
    JytValue b = jyt_value_clone(a);
    JytValue r = jyt_json_push(b, jyt_int(4));
    check_json("push: source unchanged", a, "[1,2,3]");
    check_json("push: result written", r, "[1,2,3,4]");
    jyt_value_release(r);
    jyt_value_release(a);
  }

  /* indexed array store, through the compiled ABI shim */
  {
    JytValue a = make_arr3(10, 20, 30);
    JytValue b = jyt_value_clone(a);
    JytValue *box = &b;
    JytValue *out = jyt_llvm_array_set_i64(box, 0, 99);
    check_json("put_index: source unchanged", a, "[10,20,30]");
    check_json("put_index: alias unchanged", *box, "[10,20,30]");
    check_json("put_index: result written", *out, "[99,20,30]");
    jyt_value_release(b);
    jyt_llvm_release_value_ptr(out);
    jyt_value_release(a);
  }

  /* THE TRANSITIVE CASE. A copy-on-write copy is SHALLOW -- it shares its
   * children with the value it was copied from -- so a write to a CHILD
   * of the copy must copy that child too. */
  {
    JytValue a = make_obj2("inner", make_obj2("v", jyt_int(1), NULL, jyt_nil()), "tag", jyt_string("o"));
    JytValue b = jyt_value_clone(a);
    JytValue *outer = &b;
    JytStr tag_key = jyt_str_from_bytes("tag", 3);
    JytStr inner_key = jyt_str_from_bytes("inner", 5);
    JytStr v_key = jyt_str_from_bytes("v", 1);
    JytValue p_val = jyt_string("p");
    JytValue *copy = jyt_llvm_json_put_str_value(outer, &tag_key, &p_val);   /* spine copy; children shared */
    jyt_value_release(p_val);
    JytValue child = jyt_json_get_key(jyt_value_clone(*copy), "inner");
    JytValue *child_box = &child;
    JytValue *child2 = jyt_llvm_json_put_str_i64(child_box, &v_key, 2);
    JytValue *copy2 = jyt_llvm_json_put_str_value(copy, &inner_key, child2);
    check_json("transitive: original unchanged", a, "{\"inner\":{\"v\":1},\"tag\":\"o\"}");
    check_json("transitive: spine copy unchanged", *copy, "{\"inner\":{\"v\":1},\"tag\":\"p\"}");
    check_json("transitive: rewritten child", *copy2, "{\"inner\":{\"v\":2},\"tag\":\"p\"}");
    jyt_value_release(b);
    jyt_llvm_release_value_ptr(copy);
    jyt_value_release(child);
    jyt_llvm_release_value_ptr(child2);
    jyt_llvm_release_value_ptr(copy2);
    jyt_value_release(a);
  }

  /* SELF-EMBEDDING, the acyclicity trip-wire's ABI form: storing a value
   * into itself must store a COPY, in either mode, and serialization must
   * terminate. */
  {
    JytValue a = make_obj2("v", jyt_int(1), NULL, jyt_nil());
    JytValue boxed = jyt_value_clone(a);
    JytValue selfv = jyt_value_clone(a);
    JytStr self_key = jyt_str_from_bytes("self", 4);
    JytValue *out = jyt_llvm_json_put_str_value(&boxed, &self_key, &selfv);
    check_json("self-embed: stored a copy, not a cycle", *out, "{\"v\":1,\"self\":{\"v\":1}}");
    check_json("self-embed: source unchanged", a, "{\"v\":1}");
    jyt_value_release(boxed);
    jyt_value_release(selfv);
    jyt_llvm_release_value_ptr(out);
    jyt_value_release(a);
  }

  /* MANY ALIASES, then a write through each in turn. */
  {
    JytValue a = make_obj2("n", jyt_int(0), NULL, jyt_nil());
    JytValue aliases[8];
    for (int i = 0; i < 8; i++) aliases[i] = jyt_value_clone(a);
    for (int i = 0; i < 8; i++) {
      JytValue r = jyt_json_put_key(aliases[i], "n", jyt_int(i + 1));
      jyt_value_release(r);
    }
    check_json("eight aliases written: source unchanged", a, "{\"n\":0}");
    jyt_value_release(a);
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
  JytStr *key_strs = (JytStr *)malloc((size_t)keys * sizeof(JytStr));
  for (long i = 0; i < keys; i++) {
    char text[32];
    int length = snprintf(text, sizeof(text), "k%ld", i);
    key_sds[i] = jyt_sds_new(text, (size_t)length);
    key_strs[i] = jyt_str_from_sds(key_sds[i]);
  }

  /* OWNED: the transient-literal accumulator. Sole-owned by construction,
   * so under COW every put is an in-place store and the whole chain is
   * O(N) instead of O(N^2). */
  double t0 = now_ns();
  for (long r = 0; r < reps; r++) {
    JytValue *acc = jyt_llvm_json_object_literal_seed_value(0);
    for (long i = 0; i < keys; i++) {
      acc = jyt_llvm_json_put_key_i64_owned(acc, key_sds[i], i);
    }
    jyt_llvm_release_value_ptr(acc);
  }
  double owned_ns = (now_ns() - t0) / (double)(reps * keys);

  /* SHARED: the ordinary ABI shape. The caller's box outlives the call, so
   * the uniqueness test must NOT fire and COW must copy the spine. */
  double t1 = now_ns();
  for (long r = 0; r < reps; r++) {
    JytValue *acc = jyt_llvm_json_object_literal_seed_value(0);
    for (long i = 0; i < keys; i++) {
      JytValue *next = jyt_llvm_json_put_str_i64(acc, &key_strs[i], i);
      jyt_llvm_release_value_ptr(acc);
      acc = next;
    }
    jyt_llvm_release_value_ptr(acc);
  }
  double shared_ns = (now_ns() - t1) / (double)(reps * keys);

  /* PUSH: the array accumulator, ordinary shape. */
  double t2 = now_ns();
  for (long r = 0; r < reps; r++) {
    JytValue *acc = jyt_llvm_json_array_literal_seed_value(0);
    for (long i = 0; i < keys; i++) {
      JytValue *next = jyt_llvm_json_push_i64(acc, i);
      jyt_llvm_release_value_ptr(acc);
      acc = next;
    }
    jyt_llvm_release_value_ptr(acc);
  }
  double push_ns = (now_ns() - t2) / (double)(reps * keys);

  /* NESTED: the same shared-shape chain, but every value is a SUBTREE
   * instead of an int. */
  JytValue *subtree_src = make_subtree_box();
  double t3 = now_ns();
  for (long r = 0; r < reps; r++) {
    JytValue *acc = jyt_llvm_json_object_literal_seed_value(0);
    for (long i = 0; i < keys; i++) {
      JytValue *next = jyt_llvm_json_put_str_value(acc, &key_strs[i], subtree_src);
      jyt_llvm_release_value_ptr(acc);
      acc = next;
    }
    jyt_llvm_release_value_ptr(acc);
  }
  double nested_ns = (now_ns() - t3) / (double)(reps * keys);
  jyt_llvm_release_value_ptr(subtree_src);

  for (long i = 0; i < keys; i++) {
    jyt_str_release(&key_strs[i]);
    jyt_sds_release(key_sds[i]);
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
  jyt_runtime_init();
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
