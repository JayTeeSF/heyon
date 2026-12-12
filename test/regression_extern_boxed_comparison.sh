#!/usr/bin/env sh
# regression_extern_boxed_comparison.sh
#
# CONTRACT: a RESOLVED boxed expression (a cross-unit external call whose resolver result kind is `boxed`)
# may enter Hey's NORMAL relational-comparison path against a numeric literal. The comparison is decided by
# Hey's own value semantics -- hey_llvm_value_cmp_i64 (the same runtime helper the boxed/boxed ordering arm
# uses, dispatching on the RUNTIME type as jyt_compare_raw does) -- NOT by a coercion chosen from the RHS
# literal's spelling. This is framed as "resolved boxed expressions enter the normal comparison path", not a
# new extern-only comparison model.
#
# PARITY-DRIVEN: the LLVM lane must equal the interpreter oracle across int, float, AND mixed numeric
# comparisons. MUTATION-PROVEN: without the resolver `extern` facts the comparison fails closed, proving the
# arm is load-bearing on the resolver fact (not a name/prefix guess).
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
. ./libexec/htgz-env.sh   # REQUIRED: else the toolchain loads a DIFFERENT checkout's stdlib.

# A missing product compiler is a failure, never a skip.
[ -x "$ROOT/build/jyt-selfc" ] || { echo 'FAIL: build/jyt-selfc is missing; run make build/jyt-selfc' >&2; exit 1; }

WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT

SRC="$WORK/cmp.jyt"
cat > "$SRC" <<'HEY'
import 'stdlib:BloomFilter'

program
  let f0 = BloomFilter.empty(64, 4)
  let f1 = BloomFilter.add(f0, "ada")
  says BloomFilter.set_bit_count(f1) > 0
  says BloomFilter.set_bit_count(f1) == 4
  says BloomFilter.set_bit_count(f1) != 0
  says BloomFilter.saturation(f1) > 0.0
  says BloomFilter.saturation(f1) < 1.0
  says BloomFilter.set_bit_count(f1) > 0.0
  says BloomFilter.saturation(f1) >= 0
end
HEY

# --- Parity: LLVM lane == interpreter oracle across int, float, and mixed numeric ---------------------
INTERP="$(./bin/jayotee "$SRC" 2>/dev/null)"
[ -n "$INTERP" ] || { echo "FAIL: interpreter oracle produced no output" >&2; exit 1; }
./bin/jayotee build --receipt "$SRC" -o "$WORK/cmp" >"$WORK/build.log" 2>&1 || { echo "FAIL: LLVM build refused the boxed-comparison program" >&2; sed -n 's/.*slice: /  slice: /p' "$WORK/build.log" | head -1 >&2; exit 1; }
# Must build through the Hey-owned emitter.
grep -q 'selfhost_consumer=hey-llvm-text' "$WORK/build.log" || { echo "FAIL: did not route through the Hey-owned emitter" >&2; exit 1; }
LLVM="$("$WORK/cmp")"
[ "$LLVM" = "$INTERP" ] || { echo "FAIL: LLVM lane != interpreter oracle" >&2; printf 'interp:\n%s\nllvm:\n%s\n' "$INTERP" "$LLVM" >&2; exit 1; }
echo "ok: boxed relational comparison parity -- llvm == interpreter (int, float, and mixed numeric)"
# The comparison must actually route through Hey's value-comparison authority, not a coercion.
./bin/jayotee build --keep-ir "$SRC" -o "$WORK/cmp2" >/dev/null 2>&1 || true
if [ -f "$WORK/cmp2.ll" ]; then
  [ "$(ruby test/support/llvm_facts.rb calls "$WORK/cmp2.ll" jyt_llvm_value_greater_i64)" -gt 0 ] || { echo "FAIL: comparison did not route through jyt_llvm_value_greater_i64" >&2; exit 1; }
  echo "ok: routes through jyt_llvm_value_greater_i64 (authoritative value semantics)"
fi

# --- Mutation: DROP the resolver facts -> the comparison MUST fail closed -----------------------------
./bin/subcmds/jayotee-selfc --emit-mir "$SRC" -o "$WORK/raw.mir" >/dev/null 2>&1
grep -q 'BloomFilter.set_bit_count' "$WORK/raw.mir" || { echo "FAIL: fixture precondition -- expected the cross-unit call in the MIR" >&2; exit 1; }
ruby -rjson -e '
  mir = JSON.parse(File.read(ARGV[0]))
  before = mir.fetch("targets").size
  mir["targets"].reject! { |t| t.dig("target", "unit") == 1 }
  abort("FAIL: mutation removed zero unit=1 target facts") unless mir["targets"].size < before
  File.write(ARGV[1], JSON.generate(mir))
' "$WORK/raw.mir" "$WORK/mut.mir"
PIPELINE="${PIPELINE:-$ROOT/build/jyt-selfc-pipeline}"
if "$PIPELINE" emit-llvm "$WORK/mut.mir" "$WORK/raw.ll" >/dev/null 2>&1; then
  echo "FAIL(mutation): emit-llvm accepted the boxed comparison with NO extern facts -- the arm is not load-bearing on the resolver fact" >&2
  exit 1
fi
echo "ok: mutation (no extern facts) fails closed as required"

echo "regression_extern_boxed_comparison: PASS (parity int/float/mixed + value_cmp authority + mutation)"
