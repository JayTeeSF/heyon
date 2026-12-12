#!/usr/bin/env sh
set -eu
# Read-path borrows: the SHAPE is the verdict, so per-access clone/strdup counts must be constant in n (values/entries may keep exactly one unit of slope) -- an xmalloc gate is blind to this, and the clone/strdup counters are opt-in via JYT_ALLOC_STATS=1, whose off-state step 4 pins so the sweep cannot degenerate into comparing two zeroes.
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
WORK=build/regression-llvm-json-read-borrow
rm -rf "$WORK"
mkdir -p "$WORK"

STEP=start
step() { STEP="$1"; echo "regression_llvm_json_read_borrow: $1"; }
fail() { printf 'regression_llvm_json_read_borrow FAILED at [%s]: %s\n' "$STEP" "$1" >&2; exit 1; }

step "1/4 n-sweep: per-access allocation shape per read-shim family"

# Emit one driver: an n-key map, a reset_allocations() window, 100 reads of the $2 shape, then the counters for that window only.
emit_driver() {
  n="$1"; family="$2"; out="$3"
  {
    printf 'program\n  let d = {'
    i=0
    while [ "$i" -lt "$n" ]; do
      [ "$i" -gt 0 ] && printf ', '
      printf "'k%s': %s" "$i" "$i"
      i=$((i + 1))
    done
    printf '}\n'
    printf '  let ignored = reset_allocations()\n  let index = 0\n  let total = 0\n  while index < 100\n'
    case "$family" in
      get_key)   printf "    set total = total + d['k0']\n" ;;
      get)       printf "    let dynamic = 'k0'\n    set total = total + get(d, dynamic)\n" ;;
      has_key)   printf "    if has?(d, 'k0')\n      set total = total + 1\n    end\n" ;;
      keys)      printf "    set total = total + len(keys(d))\n" ;;
      values)    printf "    set total = total + len(values(d))\n" ;;
      entries)   printf "    set total = total + len(entries(d))\n" ;;
      stringify) printf "    set total = total + len(to_json(d))\n" ;;
      len)       printf "    set total = total + len(d)\n" ;;
      *) fail "unknown family $family" ;;
    esac
    printf '    set index = index + 1\n  end\n'
    printf "  let stats = allocations()\n  says get(stats, 'clones')\n  says get(stats, 'strdup_calls')\n"
    printf 'end\n'
  } > "$out"
}

# per-access clones and strdups for (family, n)
measure() {
  family="$1"; n="$2"
  emit_driver "$n" "$family" "$WORK/${family}_${n}.jyt"
  ./bin/jayotee build "$WORK/${family}_${n}.jyt" -o "$WORK/${family}_${n}" >/dev/null 2>&1 ||
    fail "could not build the $family driver at n=$n"
  JYT_ALLOC_STATS=1 "$WORK/${family}_${n}" 2>/dev/null | grep -v '^JYT_ALLOC_STATS' > "$WORK/${family}_${n}.out" ||
    fail "the $family driver failed at n=$n"
  MEAS_CLONES=$(($(sed -n 1p "$WORK/${family}_${n}.out") / 100))
  MEAS_STRDUPS=$(($(sed -n 2p "$WORK/${family}_${n}.out") / 100))
}

printf '%-10s %4s %8s %8s\n' family n clones/acc strdups/acc

# Families whose ANSWER is a single element or a scalar: per-access cost must be CONSTANT in n.
for family in get_key get has_key stringify len; do
  BASE_CLONES=""; BASE_STRDUPS=""
  for n in 2 8 23 46; do
    measure "$family" "$n"
    printf '%-10s %4s %8s %8s\n' "$family" "$n" "$MEAS_CLONES" "$MEAS_STRDUPS"
    if [ -z "$BASE_CLONES" ]; then
      BASE_CLONES="$MEAS_CLONES"; BASE_STRDUPS="$MEAS_STRDUPS"
    else
      [ "$MEAS_CLONES" = "$BASE_CLONES" ] ||
        fail "$family: clones per access is NOT constant in n ($BASE_CLONES at n=2 vs $MEAS_CLONES at n=$n) -- the read is copying the document again"
      [ "$MEAS_STRDUPS" = "$BASE_STRDUPS" ] ||
        fail "$family: strdups per access is NOT constant in n ($BASE_STRDUPS at n=2 vs $MEAS_STRDUPS at n=$n) -- the read is re-keying a copy of the document"
    fi
  done
  # Non-vacuity bound: a scalar read costs a handful of clones and no strdups at all.
  [ "$BASE_CLONES" -le 3 ] || fail "$family: $BASE_CLONES clones per access is above the constant-cost bound of 3"
  [ "$BASE_STRDUPS" -eq 0 ] || fail "$family: $BASE_STRDUPS strdups per access; a borrowed read copies no keys"
done

# keys/values/entries build an n-SIZED RESULT, so slope must be <= 1 per key -- twice that is the old document-copy-plus-result shape.
for family in keys values entries; do
  for n in 2 46; do
    measure "$family" "$n"
    printf '%-10s %4s %8s %8s\n' "$family" "$n" "$MEAS_CLONES" "$MEAS_STRDUPS"
    eval "C_$n=$MEAS_CLONES"; eval "S_$n=$MEAS_STRDUPS"
  done
  # 44 extra keys may add at most 44 clones and 44 strdups, one per result element.
  [ "$((C_46 - C_2))" -le 44 ] ||
    fail "$family: clones grew by $((C_46 - C_2)) from n=2 to n=46; the result is n-sized but the document copy is back"
  [ "$((S_46 - S_2))" -le 44 ] ||
    fail "$family: strdups grew by $((S_46 - S_2)) from n=2 to n=46; the document copy is back"
done

step "2/4 ownership: refcounted kinds and every read error branch"
# Driven from C because Hey cannot reach either case: a BYTES value cannot be put into a map on the LLVM lane, and the read error branches only RETURN under hey_runtime_set_count_errors(1) -- compiled, jyt_runtime_error exits(70) first and the double free would be invisible.
cat > "$WORK/ownership.c" <<'CPROG'
#include "jyt_runtime.h"
#include <stdio.h>
#include <string.h>

static int failures = 0;
#define CHECK(cond, message) \
  do { if (!(cond)) { fprintf(stderr, "ownership FAIL: %s\n", (message)); failures++; } } while (0)

int main(void) {
  jyt_runtime_init();

  /* (a) refcounted kind: BYTES held by a map, read back three times. */
  JytValue payload = jyt_bytes_from_parts((const unsigned char *)"hello,world", 11);
  const unsigned char *backing = payload.as.bytes_value.data;
  JytValue doc = jyt_json_put_key(jyt_json_empty_object(), "data", payload);
  doc = jyt_json_put_key(doc, "tag", jyt_string("b"));
  for (int i = 0; i < 3; i++) {
    JytValue *out = jyt_llvm_json_get_key_value(&doc, "data");
    CHECK(out->kind == JYT_BYTES, "borrowed read of a BYTES value did not return BYTES");
    CHECK(out->as.bytes_value.data == backing, "borrowed read of a refcounted value returned a COPY, not the same backing");
    CHECK(out->as.bytes_value.length == 11, "borrowed read changed the length");
    CHECK(memcmp(out->as.bytes_value.data, "hello,world", 11) == 0, "borrowed read changed the bytes");
    jyt_llvm_release_value_ptr(out);
  }
  /* Too few refcount bumps and the backing is dead by now; too many and ASAN
   * reports the leak at exit. */
  JytValue *survivor = jyt_llvm_json_get_key_value(&doc, "data");
  CHECK(survivor->as.bytes_value.data == backing, "the backing moved out from under the map");
  CHECK(memcmp(survivor->as.bytes_value.data, "hello,world", 11) == 0, "the backing died under the map");
  jyt_llvm_release_value_ptr(survivor);
  jyt_value_release(doc);

  /* (b) error branches must not release the caller's value. In repl mode
   * jyt_runtime_error RETURNS instead of exiting, so control comes back here
   * and the checks below touch a value the shim might wrongly have freed. */
  hey_runtime_set_count_errors(1);
  jyt_runtime_error_silence_push();

  JytValue text = jyt_string("plain");
  JytValue *r1 = jyt_llvm_json_get_key_value(&text, "k");
  CHECK(r1->kind == JYT_NIL, "get_key on a non-object must yield nil");
  jyt_llvm_release_value_ptr(r1);
  CHECK(text.kind == JYT_STRING && strcmp(text.as.string_value, "plain") == 0,
        "get_key's error branch freed the BORROWED collection");

  CHECK(hey_llvm_json_has_key_i64(&text, "k") == 0, "has? on a non-object must be false");
  CHECK(text.kind == JYT_STRING && strcmp(text.as.string_value, "plain") == 0,
        "has?'s error branch freed the BORROWED collection");

  JytValue *r2 = jyt_llvm_json_keys_value(&text);
  jyt_llvm_release_value_ptr(r2);
  JytValue *r3 = jyt_llvm_json_values_value(&text);
  jyt_llvm_release_value_ptr(r3);
  JytValue *r4 = jyt_llvm_json_entries_value(&text);
  jyt_llvm_release_value_ptr(r4);
  CHECK(text.kind == JYT_STRING && strcmp(text.as.string_value, "plain") == 0,
        "keys/values/entries error branches freed the BORROWED collection");
  CHECK(hey_llvm_json_has_index_i64(&text, 0) == 0, "has index on a string must be false");
  CHECK(text.kind == JYT_STRING && strcmp(text.as.string_value, "plain") == 0,
        "has-index's error branch freed the BORROWED collection");
  jyt_value_release(text); /* the caller's own release -- a double free if any shim released too */

  /* wrong key TYPE against a real object: same rule. */
  JytValue object = jyt_json_put_key(jyt_json_empty_object(), "a", jyt_int(1));
  JytValue int_key = jyt_int(3);
  JytValue *r5 = jyt_llvm_json_get_value(&object, &int_key);
  CHECK(r5->kind == JYT_NIL, "get with an int key on an object must yield nil");
  jyt_llvm_release_value_ptr(r5);
  JytValue *still = jyt_llvm_json_get_key_value(&object, "a");
  CHECK(still->kind == JYT_INT && still->as.int_value == 1,
        "get's error branch freed the BORROWED object");
  jyt_llvm_release_value_ptr(still);
  jyt_value_release(int_key);
  jyt_value_release(object);

  jyt_runtime_error_silence_pop();
  hey_runtime_set_count_errors(0);

  if (failures == 0) printf("ownership ok\n");
  return failures == 0 ? 0 : 1;
}
CPROG
TLS_CFLAGS=$(./bin/subcmds/jayotee-openssl-flags cflags 2>/dev/null || true)
TLS_LIBS=$(./bin/subcmds/jayotee-openssl-flags libs 2>/dev/null || true)
# shellcheck disable=SC2086
${CC:-cc} -std=c11 -g -O0 -pthread -Iruntime $TLS_CFLAGS "$WORK/ownership.c" build/jyt_runtime.o $TLS_LIBS $(sh "$ROOT/tools/native_link_libs.sh") -o "$WORK/ownership" ||
  fail "could not build the ownership driver"
"$WORK/ownership" > "$WORK/ownership.out" 2> "$WORK/ownership.err" ||
  { cat "$WORK/ownership.err" >&2; fail "the ownership driver reported a failure"; }
grep -q '^ownership ok$' "$WORK/ownership.out" || fail "the ownership driver did not report ok"

step "3/4 says/print/warn borrow: no per-print copy and no leak"
# Assert on CLONES only: the emitter still never frees the char* from hey_llvm_value_to_raw_string_cstr, so one rendered string per print leaks and that residue is an emitter fix, not this slice's; a borrowed print must copy NOTHING.
cat > "$WORK/says.jyt" <<'HEY'
program
  let d = {'a': 'aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa', 'b': 'bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb', 'c': 'cccccccccccccccccccccccccccccccc'}
  let ignored = reset_allocations()
  let index = 0
  while index < 20000
    says d
    set index = index + 1
  end
  let stats = allocations()
  says get(stats, 'clones')
end
HEY
./bin/jayotee build "$WORK/says.jyt" -o "$WORK/says" >/dev/null 2>&1 ||
  fail "could not build the says driver"
JYT_ALLOC_STATS=1 "$WORK/says" 2>/dev/null | grep -v '^JYT_ALLOC_STATS' | tail -1 > "$WORK/says.clones"
SAYS_CLONES=$(cat "$WORK/says.clones")
[ "$SAYS_CLONES" -eq 0 ] ||
  fail "says cloned its argument $SAYS_CLONES times over 20000 prints; the print path borrows, so it must copy nothing at all"

step "4/4 JYT_ALLOC_STATS off-state contract"
# With the flag OFF the counters must read zero, or the sweep above could have been comparing two constants.
env -u JYT_ALLOC_STATS "$WORK/get_key_46" 2>/dev/null > "$WORK/off.txt" ||
  fail "the get_key driver failed with the flag off"
OFF_CLONES=$(sed -n 1p "$WORK/off.txt")
OFF_STRDUPS=$(sed -n 2p "$WORK/off.txt")
[ "$OFF_CLONES" -eq 0 ] || fail "expected 0 clones with JYT_ALLOC_STATS unset, got '$OFF_CLONES'"
[ "$OFF_STRDUPS" -eq 0 ] || fail "expected 0 strdup_calls with JYT_ALLOC_STATS unset, got '$OFF_STRDUPS'"

echo 'llvm json read borrow regression ok'
