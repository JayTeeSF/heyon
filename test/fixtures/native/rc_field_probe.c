/* =====================================================================
 * I5 STAGE (a) -- THE REFCOUNT FIELD PROBE.
 *
 * WHY THIS FILE EXISTS
 *   Stage (a) adds `refs` to JytJsonObject and JytJsonArray, maintains
 *   it at all six chokepoints, and READS IT NOWHERE. That shape has one
 *   specific hazard: a WRONG count is completely invisible. No spec can
 *   fail, because no behaviour depends on the field -- and then stage
 *   (b) turns the count into a correctness predicate and inherits a
 *   latent bug with no red to point at.
 *
 *   JYT_RC_ASSERT is the answer (refs >= 1 on every touch, refs == 1
 *   exactly at the free), and this driver is what exercises it against
 *   the runtime ABI directly. The spec corpus reaches these chokepoints
 *   in enormous volume, which is the primary evidence; this driver adds
 *   what the corpus cannot give -- a SMALL, NAMED, deterministic set of
 *   shapes that the falsification harness can flip to red on demand and
 *   that names the chokepoint when it does.
 *
 * WHAT IT DOES NOT ASSERT
 *   Not `refs == n` at any point, and not a clone count. Stage (b)
 *   changes clone from a deep copy to a bump ON PURPOSE; an assertion
 *   about the mechanism would have to be deleted by the very slice it
 *   is meant to gate, which is how gates rot. The only contract here is
 *   the one JYT_RC_ASSERT itself enforces: the bookkeeping is
 *   self-consistent, so the runtime does not abort.
 *
 * HOW IT IS WATCHED FAILING
 *   test/regression_rc_field_assert.sh builds this driver against three
 *   deliberately-broken copies of the runtime (a clone that mints
 *   refs=2, an allocation that mints refs=0, and a store that presents
 *   the receiver as its own child) and REQUIRES the abort each time. A
 *   harness nobody has watched go red is a hope, not a gate.
 * ===================================================================== */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "jyt_runtime.h"

static int cases_run = 0;

/* THE RUNTIME ABI IS CALLEE-CONSUMES-ARGUMENTS. jyt_json_get_key,
 * jyt_json_put_key, jyt_json_push, jyt_json_keys/values/entries,
 * jyt_json_stringify* and hey_json_parse all RELEASE the JytValue they are
 * handed and return a fresh owned one. So a value is passed at most once, and
 * anything reused is jyt_value_clone'd first. (Getting this wrong is a double
 * free, not a refcount finding -- which is worth stating, because the first
 * draft of this probe got it wrong and malloc's own detector caught it before
 * JYT_RC_ASSERT could: a freed header cannot be read to check its count. ASAN
 * owns the double-free class; JYT_RC_ASSERT owns the wrong-count class.) */

static JytValue str_value(const char *s) {
  return jyt_string(s);
}

static JytValue int_value(long n) {
  return jyt_int(n);
}

/* --- chokepoints 1/2/3: object new, clone, release -------------------- */
static void case_object_new_clone_release(void) {
  JytValue o = jyt_json_empty_object();            /* new              */
  o = jyt_json_put_key(o, "a", int_value(1));      /* clone + set_take */
  o = jyt_json_put_key(o, "b", str_value("bee"));
  JytValue copy = jyt_value_clone(o);              /* clone            */
  JytValue copy2 = jyt_value_clone(copy);          /* clone            */
  jyt_value_release(copy2);                        /* release          */
  jyt_value_release(copy);
  jyt_value_release(o);
  cases_run++;
}

/* --- chokepoints 4/5/6: array new, clone, release --------------------- */
static void case_array_new_clone_release(void) {
  JytValue a = jyt_json_empty_array();             /* new                  */
  for (long i = 0; i < 40; i++)                    /* append_take + growth */
    a = jyt_json_push(a, int_value(i));
  JytValue copy = jyt_value_clone(a);              /* clone                */
  jyt_value_release(copy);                         /* release              */
  jyt_value_release(a);
  cases_run++;
}

/* --- nesting: release recurses through both kinds --------------------- */
static void case_nested_mixed(void) {
  JytValue inner = jyt_json_empty_object();
  inner = jyt_json_put_key(inner, "deep", str_value("deep"));
  JytValue arr = jyt_json_empty_array();
  arr = jyt_json_push(arr, jyt_value_clone(inner));
  arr = jyt_json_push(arr, jyt_value_clone(inner));
  JytValue outer = jyt_json_empty_object();
  outer = jyt_json_put_key(outer, "list", arr);    /* consumes arr   */
  outer = jyt_json_put_key(outer, "one", inner);   /* consumes inner */
  JytValue copy = jyt_value_clone(outer);
  jyt_value_release(copy);
  jyt_value_release(outer);
  cases_run++;
}

/* --- derived collections: each allocates a fresh array/object --------- */
static void case_derived_collections(void) {
  JytValue z = jyt_json_empty_array();
  z = jyt_json_push(z, int_value(1));
  z = jyt_json_push(z, int_value(2));
  z = jyt_json_push(z, int_value(3));
  JytValue o = jyt_json_empty_object();
  o = jyt_json_put_key(o, "x", int_value(1));
  o = jyt_json_put_key(o, "y", int_value(2));
  o = jyt_json_put_key(o, "z", z);
  jyt_value_release(jyt_json_keys(jyt_value_clone(o)));
  jyt_value_release(jyt_json_values(jyt_value_clone(o)));
  jyt_value_release(jyt_json_entries(jyt_value_clone(o)));
  jyt_value_release(jyt_json_stringify_canonical(jyt_value_clone(o)));
  jyt_value_release(o);
  cases_run++;
}

/* --- set_take's duplicate-key arm releases the displaced value in place */
static void case_overwrite_and_delete(void) {
  JytValue o = jyt_json_empty_object();
  for (long i = 0; i < 8; i++) o = jyt_json_put_key(o, "same", int_value(i));
  o = jyt_json_put_key(o, "other", jyt_json_empty_array());
  o = jyt_json_delete(o, str_value("same"));         /* reserve_exact path */
  jyt_value_release(o);
  cases_run++;
}

/* --- bulk nested containers + stringify round trip of both kinds ------ */
static void case_parse_round_trip(void) {
  JytValue bc = jyt_json_put_key(jyt_json_empty_object(), "b", str_value("c"));
  JytValue a = jyt_json_empty_array();
  a = jyt_json_push(a, int_value(1));
  a = jyt_json_push(a, int_value(2));
  a = jyt_json_push(a, int_value(3));
  a = jyt_json_push(a, bc);
  JytValue e = jyt_json_empty_array();
  e = jyt_json_push(e, jyt_json_empty_array());
  e = jyt_json_push(e, jyt_json_empty_object());
  e = jyt_json_push(e, jyt_json_push(jyt_json_empty_array(), int_value(7)));
  JytValue d = jyt_json_put_key(jyt_json_empty_object(), "e", e);
  JytValue doc = jyt_json_empty_object();
  doc = jyt_json_put_key(doc, "a", a);
  doc = jyt_json_put_key(doc, "d", d);
  doc = jyt_json_put_key(doc, "f", jyt_nil());
  JytValue text = jyt_json_stringify(jyt_value_clone(doc));
  jyt_value_release(text);
  JytValue again = jyt_value_clone(doc);
  jyt_value_release(jyt_value_clone(again));
  jyt_value_release(again);
  jyt_value_release(doc);
  cases_run++;
}

int main(void) {
  jyt_runtime_init();
  /* Repetition matters: a wrong count often only becomes observable once the
   * allocator recycles a freed header into the next allocation. */
  for (int i = 0; i < 200; i++) {
    case_object_new_clone_release();
    case_array_new_clone_release();
    case_nested_mixed();
    case_derived_collections();
    case_overwrite_and_delete();
    case_parse_round_trip();
  }
  printf("rc_field_probe: cases_run=%d rc_assert_clean=yes\n", cases_run);
  return 0;
}
