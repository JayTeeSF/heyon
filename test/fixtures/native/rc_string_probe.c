/* =====================================================================
 * THE REFCOUNTED-STRING PROBE (shared string backings are always on).
 *
 * WHY A C DRIVER. The language cannot express an alias: every binding is
 * a copy, so no two Hey names can be made to denote one string backing,
 * and a surviving copy MASKS the very defect this stage risks
 * introducing. Calling the runtime ABI directly is the only way to build
 * the shape shared backings make possible -- TWO HeyValues naming ONE
 * HeyStringBacking -- and then assert the text is still readable through
 * one of them after the other has been released.
 *
 * WHAT CAN GO WRONG, in opposite directions:
 *
 *   TOO MUCH SHARING / TOO EARLY A FREE -- a release frees a backing
 *     another holder still names. This is a USE-AFTER-FREE, and the
 *     language cannot see it: freed heap usually still contains the old
 *     bytes, so the string reads back CORRECTLY on most runs and wrongly
 *     on some. Guard Malloc / ASan is the only reliable detector, which
 *     is why the gate runs this binary under the sanitiser too and why
 *     HEY_VIOLATE_STRING_BACKING exists.
 *
 *   NO SHARING AT ALL -- clone silently never bumps, the stage is INERT,
 *     and every behaviour assertion below still passes because a deep
 *     copy satisfies them all. Nothing about program output can detect
 *     that, which is why `bench` reports allocation-free ns/op and why
 *     the gate asserts the mechanism MOVES via the byte counters.
 *
 * TWO JOBS, in one binary so they cannot drift apart:
 *
 *   `check`  the alias battery. Assertions are ALWAYS the observable
 *            one -- the CONTENTS read back through the surviving holder.
 *            Never a refcount, never a pointer identity, never a clone
 *            count: this stage changes all three on purpose, so
 *            asserting on them would mean deleting the assertion in the
 *            slice it exists to gate.
 *
 *   `bench`  clone-of-a-large-string, reported as ns/op, so the A/B is a
 *            ratio rather than a wall-clock number nobody can reproduce.
 *
 * Both modes are run by the gate in the default runtime and alongside
 * each falsification hook (test build only).
 * ===================================================================== */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "hey_runtime.h"

static int failures = 0;

/* The observable contract: what does the text READ BACK as, through this
 * particular holder, right now. */
static void check_text(const char *name, HeyValue borrowed, const char *expected) {
  const char *actual = borrowed.kind == HEY_STRING && borrowed.as.string_value
                         ? borrowed.as.string_value
                         : "<not a string>";
  if (strcmp(actual, expected) != 0) {
    printf("  FAIL %-44s expected=%s actual=%s\n", name, expected, actual);
    failures++;
  } else {
    printf("  ok   %-44s %s\n", name, actual);
  }
}

static void check_len(const char *name, HeyValue borrowed, size_t expected) {
  size_t actual = borrowed.kind == HEY_STRING && borrowed.as.string_value
                    ? strlen(borrowed.as.string_value)
                    : (size_t)-1;
  if (actual != expected) {
    printf("  FAIL %-44s expected=%zu actual=%zu\n", name, expected, actual);
    failures++;
  } else {
    printf("  ok   %-44s len=%zu\n", name, actual);
  }
}

/* ---------------------------------------------------------------------
 * THE ALIAS. hey_value_clone is a deep copy with the flag off and a
 * refcount bump with it on, so this ONE call produces "an independent
 * copy" in one mode and "a second name for one backing" in the other.
 * Every case must hold in BOTH modes; the mode where it is hard is the
 * mode where it is a real alias.
 * ------------------------------------------------------------------- */
static void run_checks(void) {
  printf("== a surviving holder still reads its text after the others are released ==\n");

  /* 1. The two-holder base case. */
  {
    HeyValue a = hey_string("the quick brown fox");
    HeyValue b = hey_value_clone(a);
    hey_value_release(a);                       /* the FIRST holder goes away */
    check_text("survivor after first release", b, "the quick brown fox");
    check_len("survivor length intact", b, 19);
    hey_value_release(b);
  }

  /* 2. The eight-alias release battery. A missed decrement surfaces here
   *    as a use-after-free under the sanitiser, not as a wrong string,
   *    which is exactly why this case exists AND why the gate also runs
   *    this binary guarded. */
  {
    HeyValue base = hey_string("eight-way shared payload");
    HeyValue copies[8];
    for (int i = 0; i < 8; i++) copies[i] = hey_value_clone(base);
    hey_value_release(base);
    for (int i = 0; i < 7; i++) hey_value_release(copies[i]);
    check_text("last of eight aliases", copies[7], "eight-way shared payload");
    hey_value_release(copies[7]);
  }

  /* 3. Release order must not matter. Same shape, freed back to front. */
  {
    HeyValue base = hey_string("order independence");
    HeyValue copies[4];
    for (int i = 0; i < 4; i++) copies[i] = hey_value_clone(base);
    for (int i = 3; i >= 1; i--) hey_value_release(copies[i]);
    hey_value_release(base);
    check_text("survivor under reverse release", copies[0], "order independence");
    hey_value_release(copies[0]);
  }

  /* 4. The alias OUTLIVES its container. A string put into an object and
   *    then read back must survive the object's own release -- this is
   *    the shape where a container teardown that frees a shared backing
   *    would be caught. */
  {
    HeyValue held = hey_string("outlives its container");
    HeyValue obj = hey_json_parse(hey_string("{}"));
    HeyValue *box = &obj;
    HeyValue *out = hey_llvm_json_put_key_cstr(box, HEY_SDS("k"), HEY_SDS("outlives its container"));
    HeyValue fetched = hey_json_get_key(hey_value_clone(*out), "k");
    HeyValue survivor = hey_value_clone(fetched);
    hey_value_release(fetched);
    hey_value_release(*out); free(out);
    hey_value_release(obj);
    check_text("string outlives the object", survivor, "outlives its container");
    hey_value_release(survivor);
    hey_value_release(held);
  }

  /* 5. The empty string. Its backing is one byte holding '\0'; a NULL
   *    payload would crash ~100 unguarded borrow sites, so the empty
   *    case must still be a real, releasable, readable value. */
  {
    HeyValue e = hey_string("");
    HeyValue f = hey_value_clone(e);
    hey_value_release(e);
    check_text("empty string survives", f, "");
    check_len("empty string length", f, 0);
    hey_value_release(f);
  }

  /* 6. A long payload, so the backing is not in a small-malloc class and
   *    a torn free is more likely to be visible. */
  {
    char big[4097];
    memset(big, 'x', sizeof(big) - 1);
    big[sizeof(big) - 1] = '\0';
    HeyValue a = hey_string(big);
    HeyValue b = hey_value_clone(a);
    HeyValue c = hey_value_clone(b);
    hey_value_release(a);
    hey_value_release(b);
    check_len("4096-byte payload intact", c, 4096);
    hey_value_release(c);
  }

  /* 7. Clone of a clone of a clone -- the chain must be one hop to the
   *    backing, never a chain of headers. */
  {
    HeyValue a = hey_string("chained");
    HeyValue b = hey_value_clone(a);
    HeyValue c = hey_value_clone(b);
    HeyValue d = hey_value_clone(c);
    hey_value_release(a); hey_value_release(b); hey_value_release(c);
    check_text("three-deep clone chain", d, "chained");
    hey_value_release(d);
  }

  /* 8. Round trip through the owned-cstr reader, which BORROWS its
   *    argument on every branch. It must not disturb the backing. */
  {
    HeyValue a = hey_string("borrowed by the reader");
    HeyValue b = hey_value_clone(a);
    char *owned = hey_value_to_owned_cstr(a);
    free(owned);
    hey_value_release(a);
    check_text("reader did not consume the backing", b, "borrowed by the reader");
    hey_value_release(b);
  }
}

/* ---------------------------------------------------------------------
 * THE O(1)-LENGTH INVARIANT.
 *
 * `.length()` now reads `str.length` instead of walking the string, so
 * the whole language depends on ONE fact: for every HeyValue of kind
 * HEY_STRING reachable from Hey source, str.length == strlen(data).
 *
 * It holds because strings cannot contain an embedded NUL (hey_strdup
 * stops at the first one), suffix views inherit the backing's own
 * terminator, and every construction path goes through a constructor
 * that sets both. That is an ARGUMENT; this is the check. A single
 * construction path that sets one and not the other turns every
 * `.length()` in the language into a silent wrong answer, and no other
 * assertion in this file would see it.
 * ------------------------------------------------------------------- */
static void check_invariant(const char *name, HeyValue v) {
  if (v.kind != HEY_STRING) { printf("  FAIL %-44s not a string\n", name); failures++; return; }
  size_t walked = strlen(v.as.string_value);
  if (v.as.str.length != walked) {
    printf("  FAIL %-44s str.length=%zu strlen=%zu\n", name, v.as.str.length, walked);
    failures++;
  } else {
    printf("  ok   %-44s length==strlen==%zu\n", name, walked);
  }
}

static void run_length_invariant(void) {
  printf("== str.length == strlen(data) on every construction path ==\n");

  { HeyValue v = hey_string("plain");            check_invariant("hey_string", v);            hey_value_release(v); }
  { HeyValue v = hey_string("");                 check_invariant("hey_string empty", v);      hey_value_release(v); }
  { HeyValue a = hey_string("cloned payload");
    HeyValue v = hey_value_clone(a);             check_invariant("clone", v);
    hey_value_release(a); hey_value_release(v); }

  /* concat -- the adopt-in-place path, where length is passed in by the
   * caller rather than measured, so a wrong arithmetic would show here */
  { HeyValue l = hey_string("left-hand-side");
    HeyValue r = hey_string("+right");
    HeyValue v = hey_add(l, r);                  check_invariant("concat (adopted)", v);
    hey_value_release(v); }

  /* a value that came back out of a container */
  { HeyValue obj = hey_json_parse(hey_string("{\"k\":\"from a container\"}"));
    HeyValue v = hey_json_get_key(hey_value_clone(obj), "k");
    check_invariant("out of an object", v);
    hey_value_release(v); hey_value_release(obj); }

  /* long, and a length that crosses a small-allocation class */
  { char big[5000]; memset(big, 'q', sizeof(big) - 1); big[sizeof(big) - 1] = '\0';
    HeyValue v = hey_string(big);                check_invariant("5000-byte payload", v);     hey_value_release(v); }

  /* every length modulo the alignment quantum -- this is the shape that
   * faulted the sanitiser, because the backing's own alignment depended
   * on the payload length */
  { int bad = 0;
    for (size_t n = 0; n <= 64; n++) {
      char buf[80]; memset(buf, 'z', n); buf[n] = '\0';
      HeyValue v = hey_string(buf);
      if (v.as.str.length != n || strlen(v.as.string_value) != n) bad++;
      hey_value_release(v);
    }
    if (bad) { printf("  FAIL %-44s %d of 65 lengths wrong\n", "lengths 0..64", bad); failures++; }
    else printf("  ok   %-44s 65 lengths\n", "lengths 0..64");
  }
}

/* ------------------------------------------------------------------- */
static double ns_per_op(struct timespec a, struct timespec b, long ops) {
  double ns = (double)(b.tv_sec - a.tv_sec) * 1e9 + (double)(b.tv_nsec - a.tv_nsec);
  return ops ? ns / (double)ops : 0.0;
}

static void run_bench(long n, long width) {
  char *payload = (char *)malloc((size_t)width + 1);
  memset(payload, 'a', (size_t)width);
  payload[width] = '\0';

  HeyValue source = hey_string(payload);
  struct timespec t0, t1;

  /* CLONE: the whole point. Deep copy with the flag off, bump with it on. */
  clock_gettime(CLOCK_MONOTONIC, &t0);
  for (long i = 0; i < n; i++) {
    HeyValue c = hey_value_clone(source);
    hey_value_release(c);
  }
  clock_gettime(CLOCK_MONOTONIC, &t1);
  double clone_ns = ns_per_op(t0, t1, n);

  /* MINT: constructing a fresh string from a C buffer. This must NOT
   * improve -- it is the negative control for the clone number, because
   * a backing cannot make a first copy free. If both move, the
   * measurement moved rather than the mechanism. */
  clock_gettime(CLOCK_MONOTONIC, &t0);
  for (long i = 0; i < n; i++) {
    HeyValue s = hey_string(payload);
    hey_value_release(s);
  }
  clock_gettime(CLOCK_MONOTONIC, &t1);
  double mint_ns = ns_per_op(t0, t1, n);

  printf("clone_ns=%.1f mint_ns=%.1f n=%ld width=%ld\n", clone_ns, mint_ns, n, width);

  hey_value_release(source);
  free(payload);
}

int main(int argc, char **argv) {
  /* Line-buffered on purpose: HEY_VIOLATE_STRING_BACKING can crash the
   * process, and a red with no evidence printed is not a red. */
  setvbuf(stdout, NULL, _IOLBF, 0);
  hey_runtime_init();

  const char *mode = argc > 1 ? argv[1] : "check";
  int rc = 0;
  if (strcmp(mode, "bench") == 0) {
    long n = argc > 2 ? strtol(argv[2], NULL, 10) : 20000;
    long width = argc > 3 ? strtol(argv[3], NULL, 10) : 4096;
    run_bench(n, width);
  } else {
    run_checks();
    run_length_invariant();
    printf("%s: %d failure(s)\n", failures ? "FAILED" : "ok", failures);
    rc = failures ? 1 : 0;
  }
  hey_runtime_shutdown();
  return rc;
}
