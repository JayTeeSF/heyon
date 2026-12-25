/* What one runtime shim costs compiled code, in instructions retired (macOS: proc_pid_rusage). Each case runs a
 * shim sequence exactly as the LLVM emitter calls it, many times, and compares the cost per operation with a
 * budget. Costs here are paid by every program that does the same thing, so a regression shows up in all of them.
 *   put_owned   storing a value into a uniquely owned record that already holds the key (a record literal's
 *               fields) overwrites the slot in place, without the general put path's lookup and accounting
 *   concat_int  a String joined with an Int renders the digits into the result, with no heap copy of the digits
 *   mod_int     two Ints take the remainder directly, without copying both operands into the general operator
 *   record_box  copying a record into a box and dropping the box: the dropped box goes straight to the record's
 *               release, and allocation accounting costs a load and a branch when it is off
 *   env_get     Env.get beyond the C library's getenv: the name is read in place and the answer copied once
 *   unix_ms     Time.unix_ms beyond the C library's clock read: no value is built only to be released
 *   map_put     a boxed String-key put on a map that already holds the key: the key is read in place, not copied
 *   int_text    an Int rendered as a String for interpolation: digits written once into the SDS String
 *   str_text    a String interpolated: its own SDS block is shared, never copied twice */
#include "../../runtime/hey_runtime_bundle.c"

#include <stdio.h>
#if defined(__APPLE__)
#include <libproc.h>
#endif

static int failures = 0;
static int cases = 0;

#if defined(__APPLE__)
static uint64_t instructions_now(void) {
  struct rusage_info_v4 info;
  if (proc_pid_rusage(getpid(), RUSAGE_INFO_V4, (rusage_info_t *)&info) != 0) return 0;
  return info.ri_instructions;
}
#define ROUNDS 200000L
/* The lowest of three runs, per operation. */
#define COST(out, body) do { \
    double best_ = 1e18; \
    for (int run_ = 0; run_ < 3; run_++) { \
      uint64_t start_ = instructions_now(); \
      for (long i_ = 0; i_ < ROUNDS; i_++) { body; } \
      double per_ = (double)(instructions_now() - start_) / (double)ROUNDS; \
      if (per_ < best_) best_ = per_; \
    } \
    (out) = best_; \
  } while (0)

static void budget(const char *name, double cost, double limit) {
  cases++;
  if (cost > limit) {
    printf("shim_cost=RED case=%s instructions=%.0f budget=%.0f\n", name, cost, limit);
    failures++;
  } else {
    printf("shim_cost case=%s instructions=%.0f budget=%.0f\n", name, cost, limit);
  }
}

static const char *const tree_keys[] = {"left", "right"};

static void put_owned(void) {
  HeyValue *child = hey_llvm_json_record_seed_value(tree_keys, 2);
  double seeded, filled;
  /* The baseline pays for everything but the store itself: the record, and one copy of the child made and
   * dropped per field, as the filled record holds and then drops one per field. */
  COST(seeded, {
    HeyValue *record = hey_llvm_json_record_seed_value(tree_keys, 2);
    hey_value_release(hey_value_clone(*child));
    hey_value_release(hey_value_clone(*child));
    hey_llvm_release_value_ptr(record);
  });
  COST(filled, {
    HeyValue *record = hey_llvm_json_record_seed_value(tree_keys, 2);
    record = hey_llvm_json_put_key_value_owned(record, tree_keys[0], child);
    record = hey_llvm_json_put_key_value_owned(record, tree_keys[1], child);
    hey_llvm_release_value_ptr(record);
  });
  budget("put_owned", (filled - seeded) / 2.0, 150.0);
  hey_llvm_release_value_ptr(child);
}

/* The cost of an operator on two boxes, less the cost of making and dropping the boxes it reads and returns. */
static void concat_int(void) {
  HeyValue *text = hey_llvm_string_range_value("item ", 5);
  double boxes, joined;
  COST(boxes, {
    HeyValue *number = hey_llvm_int_value(i_ % 1000);
    HeyValue *result = hey_llvm_int_value(i_);
    hey_llvm_release_value_ptr(number);
    hey_llvm_release_value_ptr(result);
  });
  COST(joined, {
    HeyValue *number = hey_llvm_int_value(i_ % 1000);
    HeyValue *result = hey_llvm_add_value(text, number);
    hey_llvm_release_value_ptr(number);
    hey_llvm_release_value_ptr(result);
  });
  budget("concat_int", joined - boxes, 650.0);
  hey_llvm_release_value_ptr(text);
}

static void mod_int(void) {
  HeyValue *divisor = hey_llvm_int_value(1000);
  double boxes, remainder;
  COST(boxes, {
    HeyValue *number = hey_llvm_int_value(i_);
    HeyValue *result = hey_llvm_int_value(i_);
    hey_llvm_release_value_ptr(number);
    hey_llvm_release_value_ptr(result);
  });
  COST(remainder, {
    HeyValue *number = hey_llvm_int_value(i_);
    HeyValue *result = hey_llvm_mod_value(number, divisor);
    hey_llvm_release_value_ptr(number);
    hey_llvm_release_value_ptr(result);
  });
  budget("mod_int", remainder - boxes, 60.0);
  hey_llvm_release_value_ptr(divisor);
}

static void record_box(void) {
  HeyValue *record = hey_llvm_json_record_seed_value(tree_keys, 2);
  double cost;
  COST(cost, {
    HeyValue *copy = hey_llvm_value_clone_ptr(record);
    hey_llvm_release_value_ptr(copy);
  });
  budget("record_box", cost, 180.0);
  hey_llvm_release_value_ptr(record);
}

static void env_get(void) {
  setenv("SHIM_COST_PROBE", "a value of ordinary length", 1);
  char *name = hey_sds_new("SHIM_COST_PROBE", 15);
  volatile size_t sink = 0;
  double library, shim;
  COST(library, { const char *value = getenv("SHIM_COST_PROBE"); sink += strlen(value); });
  COST(shim, { char *value = hey_llvm_env_get_string(name); sink += hey_sds_input_length(value); hey_llvm_release_string_ptr(value); });
  budget("env_get", shim - library, 500.0);
  hey_llvm_release_string_ptr(name);
}

static void unix_ms(void) {
  volatile long sink = 0;
  double library, shim;
  COST(library, { struct timespec ts; timespec_get(&ts, TIME_UTC); sink += ts.tv_nsec; });
  COST(shim, { sink += hey_llvm_unix_ms_i64(); });
  budget("unix_ms", shim - library, 20.0);
}

static void map_put(void) {
  enum { KEYS = 64 };
  HeyValue *map = hey_llvm_box_value(hey_json_empty_object());
  HeyValue *keys[KEYS];
  for (int k = 0; k < KEYS; k++) {
    char text[16];
    int length = snprintf(text, sizeof text, "key%d", k);
    keys[k] = hey_llvm_string_range_value(text, (size_t)length);
    HeyValue *one = hey_llvm_int_value(1);
    map = hey_llvm_json_put_value_take_receiver(map, keys[k], one);
    hey_llvm_release_value_ptr(one);
  }
  double boxes, put;
  COST(boxes, {
    HeyValue *value = hey_llvm_int_value(i_);
    hey_llvm_release_value_ptr(value);
  });
  COST(put, {
    HeyValue *value = hey_llvm_int_value(i_);
    map = hey_llvm_json_put_value_take_receiver(map, keys[i_ % KEYS], value);
    hey_llvm_release_value_ptr(value);
  });
  budget("map_put", put - boxes, 620.0);
  for (int k = 0; k < KEYS; k++) hey_llvm_release_value_ptr(keys[k]);
  hey_llvm_release_value_ptr(map);
}

static void int_text(void) {
  volatile size_t sink = 0;
  double boxes, text;
  COST(boxes, {
    HeyValue *number = hey_llvm_int_value(i_ * 7919);
    hey_llvm_release_value_ptr(number);
  });
  COST(text, {
    HeyValue *number = hey_llvm_int_value(i_ * 7919);
    char *rendered = hey_llvm_value_to_string_cstr(number);
    sink += hey_sds_input_length(rendered);
    hey_llvm_release_string_ptr(rendered);
    hey_llvm_release_value_ptr(number);
  });
  budget("int_text", text - boxes, 450.0);
}

static void str_text(void) {
  volatile size_t sink = 0;
  HeyValue *text = hey_llvm_string_range_value("a String of ordinary length", 27);
  double cost;
  COST(cost, {
    char *rendered = hey_llvm_value_to_string_cstr(text);
    sink += hey_sds_input_length(rendered);
    hey_llvm_release_string_ptr(rendered);
  });
  budget("str_text", cost, 200.0);
  hey_llvm_release_value_ptr(text);
}
#endif

int main(void) {
  hey_runtime_init();
#if defined(__APPLE__)
  put_owned();
  concat_int();
  mod_int();
  record_box();
  env_get();
  unix_ms();
  map_put();
  int_text();
  str_text();
  if (failures) { printf("shim_cost=RED failures=%d\n", failures); return 1; }
  printf("shim_cost=PASS cases=%d\n", cases);
#else
  printf("shim_cost=SKIP no instruction counter\n");
#endif
  return 0;
}
