#!/usr/bin/env sh
# Ordering operators over two BOXED operands used to lower to a comparison of DECIMAL SPELLINGS, so the invariant pinned here is that each fixture's COMPILED stdout is byte-identical to the INTERPRETER's (the reference for Hey comparison semantics -- hard-coded expectations would let a future change move both lanes together).
# The compiled lane is the product compiler (`hey build`); it was the stage-0 `heyc build-mir --backend llvm` MIR
# RED: any byte of divergence from the interpreter, and the pinned `ten received=10` fan-out count.
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT HUP INT TERM
# A missing product tool is a failure, never a skip.
[ -x "$ROOT/build/jyt-selfc" ] || { echo 'boxed relational compare: build/jyt-selfc is missing; run make build/jyt-selfc' >&2; exit 1; }

check_fixture() {
  name="$1"
  src="$ROOT/test/fixtures/compiler/$name.jyt"
  "$ROOT/bin/jayotee" "$src" > "$work/$name.interp" 2>"$work/$name.interp.err" || {
    echo "compile-and-run lane failed for $name" >&2
    cat "$work/$name.interp.err" >&2
    exit 1
  }
  "$ROOT/bin/jayotee" build "$src" -o "$work/$name.bin" > "$work/$name.build.log" 2>&1 || {
    echo "the product compiler (hey build) did not build $name" >&2
    tail -5 "$work/$name.build.log" >&2
    exit 1
  }
  "$work/$name.bin" > "$work/$name.compiled" 2>"$work/$name.compiled.err" || {
    echo "compiled lane failed for $name" >&2
    cat "$work/$name.compiled.err" >&2
    exit 1
  }
  if ! cmp -s "$work/$name.interp" "$work/$name.compiled"; then
    echo "COMPILED LANE DIVERGES FROM THE INTERPRETER for $name:" >&2
    echo "--- interpreter ---" >&2; cat "$work/$name.interp" >&2
    echo "--- compiled ---" >&2; cat "$work/$name.compiled" >&2
    exit 1
  fi
}

# (1) The operator matrix over boxed ints, equal boxed ints and boxed strings: the int rows fail under a blanket strcmp, the string rows under a blanket to_i64.
check_fixture boxed_relational_compare_llvm

# (2) The boxed-FLOAT rows, split out because the Hey emitter still fails closed on a float-valued object literal; the pair straddles one integer, so a to_i64 coercion answers both rows false.
check_fixture boxed_relational_float_compare_llvm

# (3) Acceptance for the ">8 workers silently drops partials" defect: a ten-worker fan-out whose collector stops on `received >= expected` must count all ten, with nine as the control because it is the largest fan-out the defect got right by accident.
check_fixture boxed_relational_actor_fanout
grep -q 'ten received=10' "$work/boxed_relational_actor_fanout.compiled" || {
  echo 'ten-worker fan-out did not count all ten partials in the compiled lane' >&2
  cat "$work/boxed_relational_actor_fanout.compiled" >&2
  exit 1
}

# (4) The intentional string-relational path is untouched: a comparison with a string LITERAL operand still agrees
# across lanes. (The stage-0 `heyc llvm-ir-from-mir` grep for hey_sds_compare went with stage 0: it read stage-0
# emitted IR text.)
check_fixture string_relational_llvm

printf 'boxed relational compare ok ints=lanes-agree floats=lanes-agree strings=lexical fanout_10=all-counted string_relational=lanes-agree\n'
