#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
OUT=build/regression-get-builtin-arity-semantic-boundary
rm -rf "$OUT"
mkdir -p "$OUT"
# Checked and built with the product compiler (`hey check`, `hey build`; they were heyc --check and heyc build).
# A missing product compiler is a failure, never a skip.
[ -x "$ROOT/build/jyt-selfc" ] || { echo 'get builtin arity: build/jyt-selfc is missing; run make build/jyt-selfc' >&2; exit 1; }

POSITIVE=specs/language/1134_boxed_query_row_access_llvm.jyt
INVALID=test/fixtures/compiler/get_builtin_arity_three.jyt
DECLARATION=test/fixtures/compiler/get_declaration_not_builtin.jyt
PROVENANCE=test/fixtures/compiler/llvm_unsupported_provenance.jyt
MULTILINE_VALID=test/fixtures/compiler/get_builtin_arity_multiline_valid.jyt
MULTILINE_INVALID=test/fixtures/compiler/get_builtin_arity_multiline_three.jyt

./bin/jayotee test "$POSITIVE" >"$OUT/positive-test.out" 2>"$OUT/positive-test.err"
./bin/jayotee build "$POSITIVE" -o "$OUT/positive-llvm" >"$OUT/positive-build.out" 2>"$OUT/positive-build.err"
"$OUT/positive-llvm" >"$OUT/positive-run.out" 2>"$OUT/positive-run.err"
printf 'session_abc\n' >"$OUT/positive.expected"
cmp "$OUT/positive.expected" "$OUT/positive-run.out"
test ! -s "$OUT/positive-run.err"

assert_semantic_arity_failure() {
  phase="$1"; shift
  set +e
  "$@" >"$OUT/$phase.out" 2>"$OUT/$phase.err"
  status=$?
  set -e
  if test "$status" -eq 0; then
    echo "$phase accepted invalid get(value, key, default) arity" >&2
    return 1
  fi
  cat "$OUT/$phase.out" "$OUT/$phase.err" >"$OUT/$phase.log"
  grep -F 'takes 2 positional arguments' "$OUT/$phase.log" >/dev/null || {
    echo "$phase omitted the semantic builtin-arity diagnostic" >&2
    cat "$OUT/$phase.log" >&2
    return 1
  }
  for forbidden in 'shared MIR consumer failed' 'llvm backend supported subset cannot lower' '__hir_local boxed' 'expression `at`' 'string expression `get('
  do
    if grep -F "$forbidden" "$OUT/$phase.log" >/dev/null; then
      echo "$phase leaked invalid source past semantic analysis: $forbidden" >&2
      cat "$OUT/$phase.log" >&2
      return 1
    fi
  done
}


# A module method named `get` is not a builtin call and must remain valid.
./bin/jayotee check "$DECLARATION" >"$OUT/declaration-check.out" 2>"$OUT/declaration-check.err"
./bin/jayotee "$DECLARATION" >"$OUT/declaration-run.out" 2>"$OUT/declaration-run.err"
printf 'HOME\n' >"$OUT/declaration.expected"
cmp "$OUT/declaration.expected" "$OUT/declaration-run.out"
test ! -s "$OUT/declaration-run.err"

# Unresolved identifiers fail in semantic resolution before MIR or LLVM lowering.
set +e
./bin/jayotee build "$PROVENANCE" -o "$OUT/unsupported-app" >"$OUT/provenance.out" 2>"$OUT/provenance.err"
provenance_status=$?
set -e
test "$provenance_status" -ne 0
grep -F 'test/fixtures/compiler/llvm_unsupported_provenance.jyt' "$OUT/provenance.err" >/dev/null
grep -F 'binding read requires a selected value reference' "$OUT/provenance.err" >/dev/null
test ! -e "$OUT/unsupported-app"


# Multiline builtin calls share the same source scanner: two args stay accepted, three must fail before HIR/MIR.
./bin/jayotee check "$MULTILINE_VALID" >"$OUT/multiline-valid-check.out" 2>"$OUT/multiline-valid-check.err"
./bin/jayotee "$MULTILINE_VALID" >"$OUT/multiline-valid-run.out" 2>"$OUT/multiline-valid-run.err"
printf 'session_abc\n' >"$OUT/multiline-valid.expected"
cmp "$OUT/multiline-valid.expected" "$OUT/multiline-valid-run.out"
test ! -s "$OUT/multiline-valid-run.err"
assert_semantic_arity_failure multiline-check ./bin/jayotee check "$MULTILINE_INVALID"
assert_semantic_arity_failure multiline-run ./bin/jayotee "$MULTILINE_INVALID"
assert_semantic_arity_failure multiline-build ./bin/jayotee build "$MULTILINE_INVALID" -o "$OUT/multiline-invalid-app"
test ! -e "$OUT/multiline-invalid-app"

assert_semantic_arity_failure check ./bin/jayotee check "$INVALID"
assert_semantic_arity_failure run ./bin/jayotee "$INVALID"
assert_semantic_arity_failure build ./bin/jayotee build "$INVALID" -o "$OUT/invalid-app"
test ! -e "$OUT/invalid-app"

printf '%s\n' 'get builtin arity semantic-boundary regression ok check=true run=true build=true direct_llvm_valid_access=true declaration_safe=true multiline=true semantic_report=true provenance=true no_mir_consumer_cascade=true'
