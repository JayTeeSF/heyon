/* =====================================================================
 * LAYER 2 OF THE VALUE-SEMANTICS GUARD -- the runtime ownership driver.
 *
 * WHY THIS FILE EXISTS
 *   At the language level value semantics HIDES aliasing: every Hey
 *   binding is a copy, so no two names can be made to name one backing
 *   block, and any surviving copy MASKS a write-through. That is how
 *   ledger f433948c happened -- an implementer made jyt_json_put_key
 *   write through into its receiver and every spec in the tree stayed
 *   green.
 *
 *   This driver is the layer the language cannot reach. It calls the
 *   runtime ABI directly, constructs a GENUINE alias (two JytValues
 *   naming ONE backing block, with pointer equality asserted as a
 *   PRECONDITION), and then asserts the observable.
 *
 * WHAT IT ASSERTS -- AND WHAT IT DELIBERATELY DOES NOT
 *   Assertion, every case, identical in shape:
 *       read the source value back THROUGH ITS ORIGINAL BINDING after
 *       the call returns; the bytes are identical to before.
 *   That is wreadborrow's shipped phrasing and it is the only phrasing
 *   that survives I5 (refcount + copy-on-write). This driver NEVER
 *   asserts mechanism: not "no write-through", not pointer identity,
 *   not refs == 1, not a clone count. I5 changes the mechanism ON
 *   PURPOSE -- a mechanism assertion would have to be deleted by the
 *   very slice it is supposed to gate, which is how gates rot.
 *
 * WHICH CALL SITES
 *   Each case calls the boxed `JytValue *` wrapper that the LLVM lane
 *   actually emits for that operation, because the wrapper's
 *   `jyt_value_clone(*slot)` IS the ownership boundary -- the single
 *   clone that I5's zero-copy consumer removes. Testing the
 *   value-level builtin instead would test the wrong side of the
 *   boundary: the wrapper's clone masks it, which is exactly why
 *   f433948c was invisible to 645 specs.
 *
 *   A "binding" here is a HEAP BOX (JytValue *), because that is what
 *   the emitter's binding is: `%x.obj` is an alloca holding a POINTER
 *   to a heap JytValue, and `f(x)` lowers to `load ptr, ptr %x.obj`
 *   followed by passing that pointer. The callee's parameter therefore
 *   IS the caller's box -- no clone in between.
 *
 * THE PLAIN BUILD IS THE PRIMARY DETECTOR
 *   A successful write-through touches no freed memory, so ASAN cannot
 *   see it. ASAN is corroboration for the ownership bookkeeping only.
 *   The read-back comparison below is the detector.
 *
 * MODES
 *   (default)          run every case; exit nonzero if any case that is
 *                      not on the expected-red list fails.
 *   --require-red      invert: EVERY case must fail. Used by the
 *                      falsification harness under
 *                      JYT_VIOLATE_VALUE_SEMANTICS=1.
 *   --self-test-must-fail
 *                      run one case with a deliberately wrong
 *                      expectation. MUST exit nonzero. This is the
 *                      positive control for the detector itself: this
 *                      project has shipped non-asserting runners twice
 *                      (ledger 0448fed1, fc44088c), so no green from
 *                      this driver is trustworthy until this mode has
 *                      been observed to fail.
 * ===================================================================== */

#include "jyt_runtime.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Runtime ABI symbols the LLVM emitter declares in the IR it generates (see
 * the `declare` block in stdlib/JytLlvm.jyt) but which runtime/jyt_runtime.h
 * does not re-declare for C consumers. Mirrored here rather than added to the
 * public header: jyt_stdlib_archive_abi_id hashes the referenced runtime
 * signature list, so widening the header would move the ABI id for a
 * test-only need. */

static int g_checks = 0;
static int g_failures = 0;
static int g_require_red = 0;
static int g_reds = 0;
static const char *g_case_family = "?";
static const char *g_case_route = "?";

static void fail(const char *what, const char *before, const char *after) {
  g_failures++;
  printf("FAIL family=%s route=%s %s\n", g_case_family, g_case_route, what);
  if (before) printf("     before = %s\n", before);
  if (after) printf("     after  = %s\n", after);
}

/* THE OBSERVABLE. hey_llvm_json_stringify_cstr is the same runtime call the
 * compiled lane makes for `to_json(x)`; it clones internally, so reading the
 * observable cannot perturb the value being observed. Caller frees. */
static char *observe_json(JytValue *slot) {
  JytValue str_val = jyt_json_stringify(slot ? jyt_value_clone(*slot) : jyt_nil());
  size_t len = 0;
  const char *bytes = jyt_host_string_view(&str_val, &len);
  char *out = (char *)malloc(len + 1);
  if (len) memcpy(out, bytes, len);
  out[len] = '\0';
  jyt_value_release(str_val);
  return out;
}

/* The backing block a JytValue names. Used ONLY for the alias PRECONDITION --
 * never for an assertion about the operation under test. */
static const void *backing_of(JytValue value) {
  switch (value.kind) {
  case JYT_JSON: return (const void *)value.as.json_value;
  case JYT_ARRAY: return (const void *)value.as.array_value;
  case JYT_STRING: {
    JytStrClass cls = jyt_str_class(&value.as.str);
    return (cls == JYT_STR_OWNED || cls == JYT_STR_STATIC)
               ? (const void *)jyt_sds_header(jyt_str_data(&value.as.str))
               : NULL;
  }
  default: return NULL;
  }
}

/* Releases a heap box (a binding, or a wrapper's returned value). */
static void box_release(JytValue *box) {
  jyt_llvm_release_value_ptr(box);
}

/* ---------------------------------------------------------------------
 * One case = one FAMILY x one ABI ROUTE.
 *
 * The shape is fixed so no case can quietly assert something weaker
 * than its neighbours:
 *
 *   1. build X into a heap box -- the ABI stand-in for a NON-FRESH
 *      binding that another name still holds. Never an inline literal
 *      handed straight to the operation.
 *   2. take a WITNESS: a BITWISE copy of the box's JytValue, not a
 *      clone. It names the SAME backing block. This is the aliasing
 *      the language cannot construct and that I5 makes ordinary.
 *      OWNERSHIP: the witness is a BORROW; it is never released. The
 *      box owns the backing and releases it once, at case end.
 *   3. PRECONDITION: witness and box name one backing. If this fails
 *      the case is not testing aliasing at all and says so loudly -- a
 *      case that silently degraded to "two separate copies" would be a
 *      false green of exactly the kind this guard exists to prevent.
 *   4. record the observable BEFORE.
 *   5. run the operation through the wrapper the emitter emits.
 *   6. assert the observable AFTER -- read back through the ORIGINAL
 *      binding, and again through the witness.
 * --------------------------------------------------------------------- */

typedef char *(*ObserveFn)(JytValue *);

typedef struct {
  JytValue *box;
  JytValue witness;
  char *before;
  ObserveFn observe;
} Alias;

static Alias alias_open(const char *family, const char *route, JytValue *box, ObserveFn observe) {
  Alias a;
  g_case_family = family;
  g_case_route = route;
  a.box = box;
  a.witness = *box;                       /* BITWISE copy: shares the backing */
  a.observe = observe;
  a.before = observe(box);
  g_checks++;
  if (backing_of(a.witness) == NULL || backing_of(a.witness) != backing_of(*box)) {
    fail("PRECONDITION: witness does not share the box's backing block "
         "(this case is not exercising aliasing)", a.before, NULL);
  }
  return a;
}

/* Closes the case: reads the observable back through the ORIGINAL binding and
 * through the witness, reports, and releases the binding. */
static void alias_close(Alias *a) {
  int held = 1;
  char *after_binding = a->observe(a->box);
  char *after_witness = a->observe(&a->witness);
  g_checks++;
  if (strcmp(a->before, after_binding) != 0) {
    fail("source value CHANGED when read back through its original binding",
         a->before, after_binding);
    held = 0;
  }
  g_checks++;
  if (strcmp(a->before, after_witness) != 0) {
    fail("source value CHANGED when read back through the alias witness",
         a->before, after_witness);
    held = 0;
  }
  if (held) printf("ok   family=%s route=%s observable=%s\n", g_case_family, g_case_route, a->before);
  free(after_binding);
  free(after_witness);
  free(a->before);
  box_release(a->box);   /* the box owns the backing; the witness only borrowed it */
}

/* NON-FRESH sources. Built through literal seed + i64_owned builders, which
 * are NOT falsification hook sites -- so constructing a case can never itself
 * be the thing the forced-violation run detects. */
static JytValue *object_source(void) {
  JytValue *obj = jyt_llvm_json_object_literal_seed_value(3);
  jyt_llvm_json_put_key_i64_owned(obj, "a", 1);
  jyt_llvm_json_put_key_i64_owned(obj, "b", 2);
  jyt_llvm_json_put_key_i64_owned(obj, "c", 3);
  return obj;
}

static JytValue *array_source(void) {
  JytValue *arr = jyt_llvm_json_array_literal_seed_value(3);
  jyt_llvm_json_push_i64_owned(arr, 10);
  jyt_llvm_json_push_i64_owned(arr, 20);
  jyt_llvm_json_push_i64_owned(arr, 30);
  return arr;
}

/* =====================================================================
 * The families.
 * ===================================================================== */

static JytValue *put_key_borrowed(JytValue *box, const char *key, JytValue *value) {
  JytValue *kbox = jyt_llvm_string_range_value(key, strlen(key));
  JytValue *out = jyt_llvm_json_put_value(box, kbox, value);
  box_release(kbox);
  return out;
}

static void case_put_key(void) {
  Alias a = alias_open("put_key", "abi:jyt_llvm_json_put_value", object_source(), observe_json);
  JytValue *inserted = jyt_llvm_int_value(99);
  box_release(put_key_borrowed(a.box, "z", inserted));
  box_release(inserted);
  alias_close(&a);
}

static void case_put_index(void) {
  Alias a = alias_open("put_index", "abi:jyt_llvm_json_put_value", array_source(), observe_json);
  JytValue *idx = jyt_llvm_int_value(1);
  JytValue *inserted = jyt_llvm_int_value(99);
  box_release(jyt_llvm_json_put_value(a.box, idx, inserted));
  box_release(inserted);
  box_release(idx);
  alias_close(&a);
}

static void case_push(void) {
  Alias a = alias_open("push", "abi:jyt_llvm_json_push_value", array_source(), observe_json);
  JytValue *appended = jyt_llvm_int_value(40);
  box_release(jyt_llvm_json_push_value(a.box, appended));
  box_release(appended);
  alias_close(&a);
}

static void case_merge(void) {
  Alias a = alias_open("merge", "abi:clone_ptr + spread_value_owned_take", object_source(), observe_json);
  JytValue *right = jyt_llvm_json_object_literal_seed_value(2);
  jyt_llvm_json_put_key_i64_owned(right, "a", 111);
  jyt_llvm_json_put_key_i64_owned(right, "d", 4);
  JytValue *acc = jyt_llvm_value_clone_ptr(a.box);
  box_release(jyt_llvm_json_spread_value_owned_take(acc, right));
  box_release(right);
  alias_close(&a);
}

static void case_delete_key(void) {
  Alias a = alias_open("delete", "abi:jyt_llvm_json_delete_value(key)", object_source(), observe_json);
  JytValue *key = jyt_llvm_string_range_value("b", 1);
  box_release(jyt_llvm_json_delete_value(a.box, key));
  box_release(key);
  alias_close(&a);
}

static void case_delete_index(void) {
  Alias a = alias_open("delete", "abi:jyt_llvm_json_delete_value(index)", array_source(), observe_json);
  JytValue *idx = jyt_llvm_int_value(1);
  box_release(jyt_llvm_json_delete_value(a.box, idx));
  box_release(idx);
  alias_close(&a);
}

static void case_spread_object(void) {
  Alias a = alias_open("spread-object", "abi:clone_ptr + put_key_owned chain", object_source(), observe_json);
  JytValue *accumulator = jyt_llvm_value_clone_ptr(a.box);
  jyt_llvm_json_put_key_i64_owned(accumulator, "z", 99);
  jyt_llvm_json_put_key_i64_owned(accumulator, "a", -1);
  box_release(accumulator);
  alias_close(&a);
}

static void case_spread_array(void) {
  Alias a = alias_open("spread-array", "abi:clone_ptr + push_owned chain", array_source(), observe_json);
  JytValue *accumulator = jyt_llvm_value_clone_ptr(a.box);
  jyt_llvm_json_push_i64_owned(accumulator, 40);
  jyt_llvm_json_push_i64_owned(accumulator, 50);
  box_release(accumulator);
  alias_close(&a);
}

static void case_set_reassign(void) {
  g_case_family = "set-reassign";
  g_case_route = "abi:derive + store back into the same slot";
  JytValue *box = object_source();
  JytValue held = *box;
  g_checks++;
  if (backing_of(held) == NULL || backing_of(held) != backing_of(*box)) {
    fail("PRECONDITION: the second binding does not share the slot's backing block", NULL, NULL);
  }
  char *before = observe_json(&held);
  JytValue *inserted = jyt_llvm_int_value(99);
  JytValue *derived = put_key_borrowed(box, "z", inserted);
  box_release(inserted);
  *box = jyt_value_clone(*derived);
  box_release(derived);
  char *after = observe_json(&held);
  g_checks++;
  if (strcmp(before, after) != 0) {
    fail("the value the OTHER binding still held changed when the slot was reassigned", before, after);
  } else {
    printf("ok   family=%s route=%s observable=%s\n", g_case_family, g_case_route, before);
  }
  free(before);
  free(after);
  jyt_value_release(held);
  box_release(box);
}

static long sink_actor(JytValue *message) {
  box_release(message);
  return 0;
}

static void case_actor_send(void) {
  Alias a = alias_open("actor-send", "abi:jyt_llvm_actor_send_value_ptr", object_source(), observe_json);
  JytValue *actor = jyt_llvm_actor_spawn_record_values("value_guard_sink", sink_actor, 0, 0, NULL);
  jyt_llvm_actor_send_value_ptr(actor, a.box);
  jyt_llvm_actor_stop_value_ptr(actor);
  jyt_llvm_actor_join_value_ptr(actor);
  box_release(actor);
  alias_close(&a);
}

static char *g_actor_state_before = NULL;
static char *g_actor_state_after = NULL;
static int g_actor_state_ran = 0;

static long state_actor(JytValue *message) {
  if (jyt_llvm_actor_value_is_stop(message)) {
    box_release(message);
    return 0;
  }
  box_release(message);
  JytValue *held = jyt_llvm_actor_slot_value(0);
  JytValue *inserted = jyt_llvm_int_value(99);
  JytValue *derived = put_key_borrowed(held, "z", inserted);
  g_actor_state_before = observe_json(derived);
  jyt_llvm_actor_slot_store(0, derived);
  g_actor_state_after = observe_json(derived);
  g_actor_state_ran = 1;
  box_release(inserted);
  box_release(derived);
  box_release(held);
  return 0;
}

static void case_actor_state(void) {
  Alias a = alias_open("actor-state", "abi:spawn arg + jyt_llvm_actor_slot_store", object_source(), observe_json);
  JytValue *spawn_args[1] = { a.box };
  JytValue *actor = jyt_llvm_actor_spawn_record_values("value_guard_state", state_actor, 1, 1, spawn_args);
  JytValue *ping = jyt_llvm_nil_value();
  jyt_llvm_actor_send_value_ptr(actor, ping);
  box_release(ping);
  jyt_llvm_actor_join_value_ptr(actor);
  box_release(actor);
  g_checks++;
  if (!g_actor_state_ran) {
    fail("the state actor never ran: this case would have passed vacuously", a.before, NULL);
  } else {
    if (strcmp(g_actor_state_before, a.before) == 0) {
      fail("the state actor did not derive a new value: the case is vacuous", a.before, g_actor_state_before);
    }
    g_checks++;
    if (strcmp(g_actor_state_before, g_actor_state_after) != 0) {
      fail("the value the actor handed to its state slot CHANGED when read back "
           "through the actor's own binding", g_actor_state_before, g_actor_state_after);
    }
  }
  free(g_actor_state_before);
  free(g_actor_state_after);
  g_actor_state_before = NULL;
  g_actor_state_after = NULL;
  g_actor_state_ran = 0;
  alias_close(&a);
}

static JytValue *value_guard_job_worker(JytValue *message) {
  JytValue *inserted = jyt_llvm_int_value(99);
  JytValue *derived = put_key_borrowed(message, "z", inserted);
  box_release(inserted);
  return derived;
}

static void case_jobs_payload(void) {
  Alias a = alias_open("jobs-payload", "abi:jyt_llvm_workers_enqueue_value", object_source(), observe_json);
  JytValue *journal = NULL;
  JytValue *job = jyt_llvm_jobs_define_worker_value(
      "value_guard_job", "value_guard_job_worker", value_guard_job_worker,
      /* count */ 1, /* min_workers */ 0, /* max_workers */ 0,
      /* latency_target_ns */ 0, /* capacity */ 8, /* retries */ 0,
      /* result_capacity */ 8, /* dead_letter_capacity */ 1,
      /* backoff_ms */ 0, /* max_backoff_ms */ 0, /* idempotency_capacity */ 0,
      journal, /* journal_compact_after */ 0,
      /* partition_name */ NULL, /* partition_fn */ NULL, /* partition_count */ 0,
      /* attempt_timeout_ns */ 0);
  JytValue *receipt = jyt_llvm_workers_enqueue_value(job, a.box);
  JytValue *timeout = jyt_llvm_int_value(5000);
  JytValue *result = jyt_llvm_jobs_pal_wait_result_value(job, receipt, timeout);
  g_checks++;
  {
    char *result_text = observe_json(result);
    if (strstr(result_text, "\"z\":99") == NULL) {
      fail("the job worker never produced the derived payload: the case is vacuous",
           a.before, result_text);
    }
    free(result_text);
  }
  box_release(result);
  box_release(timeout);
  box_release(receipt);
  jyt_value_release(jyt_jobs_named_stop_builtin(jyt_value_clone(*job)));
  box_release(job);
  alias_close(&a);
}

/* Reports a case that does its own assertions. An `ok` line printed by a case
 * that actually failed would be precisely the false signal this whole slice
 * exists to remove, so the verdict is derived from the failure counter rather
 * than asserted by the case author. */
static void report_case(int failures_at_entry, const char *observable) {
  if (g_failures == failures_at_entry) {
    printf("ok   family=%s route=%s observable=%s\n", g_case_family, g_case_route, observable);
  }
}

/* =====================================================================
 * ACYCLICITY -- can a value be made to contain ITSELF through the raw ABI?
 *
 * I5 is refcount + copy-on-write with NO cycle collector, which is sound only
 * while the reference graph is a DAG. Hey satisfies that today by accident of
 * how the mutators were written, not by any enforced rule (see the acyclicity
 * invariant above the falsification hook in runtime/hey_runtime.c). These
 * cases are the ABI-level attempt to break it: they pass the SAME box as both
 * the receiver and the inserted value, which is the strongest self-embedding
 * the ABI can express.
 *
 * The assertion is the observable, as everywhere else in this driver: the
 * stored child is a COPY, so the container does not contain itself. Proven
 * three ways, because "no cycle" is easy to assert vacuously:
 *   (a) the child's backing is not the container's backing;
 *   (b) serialization TERMINATES and is finite (an actual cycle would either
 *       recurse forever or need a visited-set the serializer does not have);
 *   (c) rebuilding the source afterwards does not change what the container
 *       holds -- i.e. the child is a snapshot, not a live reference.
 *
 * The `_owned` transient route is included and is the important one: it is the
 * literal-construction path that already mutates its accumulator in place, so
 * it is where a future in-place writer would create the first cycle.
 * ===================================================================== */
static void case_self_embed_put_key(void) {
  int entry_failures = g_failures;
  g_case_family = "acyclicity";
  g_case_route = "abi:put_key_value with receiver AS the inserted value";
  JytValue *box = object_source();
  char *source_before = observe_json(box);
  /* SAME BOX in both positions: receiver and child. */
  JytValue *result = put_key_borrowed(box, "self", box);
  g_checks++;
  if (backing_of(*result) == backing_of(*box)) {
    fail("the result shares the receiver's backing: put_key returned its receiver "
         "rather than a new container", source_before, NULL);
  }
  /* (a) the stored child must not be the container itself */
  JytValue *child = jyt_llvm_json_get_key_value(result, JYT_SDS("self"));
  g_checks++;
  if (backing_of(*child) == backing_of(*result)) {
    fail("SELF-REFERENCE: the stored child IS the container. The value graph is "
         "no longer acyclic and refcount-only reclamation is unsound without a "
         "cycle collector -- see the acyclicity invariant in hey_runtime.c",
         source_before, NULL);
  }
  /* (b) serialization terminates, and (c) the child is a snapshot */
  char *result_text = observe_json(result);
  char *child_text = observe_json(child);
  g_checks++;
  if (strcmp(child_text, source_before) != 0) {
    fail("the stored child is not a copy of the source at insert time", source_before, child_text);
  }
  /* (c) rebuild the source; the container's child must not move with it */
  box_release(put_key_borrowed(box, "later", child));
  char *child_after = observe_json(child);
  g_checks++;
  if (strcmp(child_after, source_before) != 0) {
    fail("the stored child FOLLOWED a later rebuild of the source: it is a live "
         "reference, not a snapshot", source_before, child_after);
  }
  report_case(entry_failures, result_text);
  free(source_before);
  free(result_text);
  free(child_text);
  free(child_after);
  box_release(child);
  box_release(result);
  box_release(box);
}

static void case_self_embed_transient_accumulator(void) {
  int entry_failures = g_failures;
  g_case_family = "acyclicity";
  g_case_route = "abi:put_key_value_owned with the accumulator AS the inserted value";
  JytValue *box = object_source();
  char *source_before = observe_json(box);
  /* The literal-construction path: a transient accumulator that IS mutated in
   * place, handed itself as the value to store. */
  JytValue *accumulator = jyt_llvm_value_clone_ptr(box);
  JytValue *same = jyt_llvm_json_put_key_value_owned(accumulator, "self", accumulator);
  g_checks++;
  if (same != accumulator) {
    fail("the transient shim no longer returns its own accumulator box: the "
         "ownership argument for the `_owned` chain has changed and this case "
         "no longer tests what it claims", source_before, NULL);
  }
  JytValue *child = jyt_llvm_json_get_key_value(accumulator, JYT_SDS("self"));
  g_checks++;
  if (backing_of(*child) == backing_of(*accumulator)) {
    fail("SELF-REFERENCE through the transient accumulator: the in-place shim "
         "stored the accumulator into itself. This is the exact cycle the "
         "acyclicity invariant forbids", source_before, NULL);
  }
  char *acc_text = observe_json(accumulator);   /* must terminate */
  char *child_text = observe_json(child);
  g_checks++;
  if (strcmp(child_text, source_before) != 0) {
    fail("the child stored into the transient accumulator is not a snapshot of "
         "the accumulator's pre-insert content", source_before, child_text);
  }
  g_checks++;
  if (strcmp(acc_text, source_before) == 0) {
    fail("the accumulator did not actually gain the child: this case is vacuous",
         source_before, acc_text);
  }
  report_case(entry_failures, acc_text);
  free(source_before);
  free(acc_text);
  free(child_text);
  box_release(child);
  box_release(accumulator);
  box_release(box);
}

static void case_self_embed_push(void) {
  int entry_failures = g_failures;
  g_case_family = "acyclicity";
  g_case_route = "abi:push_value with the array AS the pushed value";
  JytValue *box = array_source();
  char *source_before = observe_json(box);
  JytValue *result = jyt_llvm_json_push_value(box, box);
  g_checks++;
  if (backing_of(*result) == backing_of(*box)) {
    fail("push returned an array sharing its receiver's backing", source_before, NULL);
  }
  char *result_text = observe_json(result);   /* must terminate */
  g_checks++;
  if (strlen(result_text) < strlen(source_before)) {
    fail("the pushed element did not land: this case is vacuous", source_before, result_text);
  }
  char *source_after = observe_json(box);
  g_checks++;
  if (strcmp(source_after, source_before) != 0) {
    fail("the source array changed", source_before, source_after);
  }
  free(source_after);
  report_case(entry_failures, result_text);
  free(source_before);
  free(result_text);
  box_release(result);
  box_release(box);
}

/* =====================================================================
 * Registry + main.
 * ===================================================================== */

typedef struct {
  const char *name;
  void (*run)(void);
  int expected_red;   /* 1 = live violation today (byte buffer family) */
} Case;

static const Case g_cases[] = {
  { "put_key",             case_put_key,            0 },
  { "put_index",           case_put_index,          0 },
  { "push",                case_push,               0 },
  { "merge",               case_merge,              0 },
  { "delete-key",          case_delete_key,         0 },
  { "delete-index",        case_delete_index,       0 },
  { "spread-object",       case_spread_object,      0 },
  { "spread-array",        case_spread_array,       0 },
  { "set-reassign",        case_set_reassign,       0 },
  { "actor-send",          case_actor_send,         0 },
  { "actor-state",         case_actor_state,        0 },
  { "jobs-payload",        case_jobs_payload,       0 },
  /* Acyclicity: refcount-only I5 is sound only while the value graph is a DAG.
   * These attempt the strongest self-embedding the ABI can express. */
  { "acyclicity-put-key",  case_self_embed_put_key, 0 },
  { "acyclicity-transient", case_self_embed_transient_accumulator, 0 },
  { "acyclicity-push",     case_self_embed_push,    0 },
};

static const size_t g_case_count = sizeof(g_cases) / sizeof(g_cases[0]);

/* The detector's own positive control: an expectation that is wrong on
 * purpose. If this does NOT report a failure, every other green in this file
 * is worthless. */
static void self_test_must_fail(void) {
  g_case_family = "self-test";
  g_case_route = "deliberately-wrong expectation";
  JytValue *box = object_source();
  char *actual = observe_json(box);
  char wrong[256];
  snprintf(wrong, sizeof(wrong), "%s-DELIBERATELY-WRONG", actual);
  g_checks++;
  if (strcmp(wrong, actual) != 0) {
    fail("self-test: a deliberately wrong expectation was correctly rejected", wrong, actual);
  }
  free(actual);
  box_release(box);
}

int main(int argc, char **argv) {
  int self_test = 0;
  for (int i = 1; i < argc; i++) {
    if (strcmp(argv[i], "--require-red") == 0) g_require_red = 1;
    else if (strcmp(argv[i], "--self-test-must-fail") == 0) self_test = 1;
    else {
      fprintf(stderr, "value_semantics_ownership_driver: unknown argument %s\n", argv[i]);
      return 2;
    }
  }

  jyt_runtime_init();

  if (self_test) {
    self_test_must_fail();
    printf("checks=%d failures=%d\n", g_checks, g_failures);
    if (g_failures == 0) {
      printf("SELF-TEST BROKEN: a deliberately wrong expectation did not fail. "
             "Every green from this driver is untrustworthy.\n");
      jyt_runtime_shutdown();
      return 1;
    }
    printf("self-test ok: the detector rejects a wrong expectation (exiting nonzero on purpose)\n");
    jyt_runtime_shutdown();
    return 3;   /* distinct from 1 so the harness can tell "detector works" from "a real failure" */
  }

  /* Per-case attribution. An expected-red case's failures are accounted
   * SEPARATELY from the driver's, so the battery stays green while the live
   * violation stays visible and named -- and so that an expected-red case
   * going GREEN is itself reported and fatal, because it means either the fix
   * landed (promote it) or the assertion stopped testing the observable.
   * Nothing is re-run: each case's failures are the delta across its own
   * invocation. */
  int unexpected_failures = 0;
  int expected_red_failures = 0;
  int green_cases = 0;
  int red_cases = 0;

  for (size_t i = 0; i < g_case_count; i++) {
    int before = g_failures;
    g_cases[i].run();
    int case_failures = g_failures - before;
    if (case_failures > 0) red_cases++; else green_cases++;
    if (g_cases[i].expected_red) {
      expected_red_failures += case_failures;
      if (case_failures > 0) {
        g_reds++;
        printf("EXPECTED-RED family=%s (live violation; I5 stage (a) ticket)\n", g_cases[i].name);
      } else {
        printf("EXPECTED-RED-BUT-GREEN family=%s -- either the isolation fix landed "
               "(promote this family out of the expected-red list) or the assertion "
               "stopped testing the observable\n", g_cases[i].name);
        unexpected_failures++;
      }
    } else {
      unexpected_failures += case_failures;
    }
  }

  printf("checks=%d failures=%d cases=%zu green_cases=%d red_cases=%d\n",
         g_checks, g_failures, g_case_count, green_cases, red_cases);
  printf("expected_red_failures=%d unexpected_failures=%d expected_red_families_red=%d\n",
         expected_red_failures, unexpected_failures, g_reds);

  if (g_require_red) {
    /* FALSIFICATION MODE. With JYT_VIOLATE_VALUE_SEMANTICS set, EVERY case
     * must fail. A case that stays green under a forced violation is a BLIND
     * SPOT in the guard -- fix the guard, never the count. */
    printf("mode=require-red: every one of the %zu cases must fail\n", g_case_count);
    if (green_cases > 0) {
      printf("FALSIFICATION FAILED: %d case(s) stayed green under a forced "
             "violation. The guard is blind at those sites.\n", green_cases);
      jyt_runtime_shutdown();
      return 1;
    }
    printf("falsification ok: all %zu cases went red under the forced violation "
           "(%d failing assertions)\n", g_case_count, g_failures);
    jyt_runtime_shutdown();
    return 0;
  }

  jyt_runtime_shutdown();
  if (unexpected_failures > 0) {
    printf("value semantics ownership driver FAILED (%d unexpected failing assertions)\n", unexpected_failures);
    return 1;
  }
  printf("value semantics ownership driver ok (%zu cases, %d expected-red families)\n",
         g_case_count, g_reds);
  return 0;
}
