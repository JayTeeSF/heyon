#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
OUT=build/regression-get-builtin-arity-semantic-boundary
rm -rf "$OUT"
mkdir -p "$OUT"
# Checked and built with the product compiler (`hey check`, `hey build`; they were heyc --check and heyc build).
# A missing product compiler is a failure, never a skip.
[ -x "$ROOT/build/hey-selfc" ] || { echo 'get builtin arity: build/hey-selfc is missing; run make build/hey-selfc' >&2; exit 1; }

POSITIVE=specs/language/1134_boxed_query_row_access_llvm.hey
INVALID=test/fixtures/compiler/get_builtin_arity_three.hey
DECLARATION=test/fixtures/compiler/get_declaration_not_builtin.hey
PROVENANCE=test/fixtures/compiler/llvm_unsupported_provenance.hey
MULTILINE_VALID=test/fixtures/compiler/get_builtin_arity_multiline_valid.hey
MULTILINE_INVALID=test/fixtures/compiler/get_builtin_arity_multiline_three.hey

./bin/heyon test "$POSITIVE" >"$OUT/positive-test.out" 2>"$OUT/positive-test.err"
./bin/heyon build "$POSITIVE" -o "$OUT/positive-llvm" >"$OUT/positive-build.out" 2>"$OUT/positive-build.err"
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
./bin/heyon check "$DECLARATION" >"$OUT/declaration-check.out" 2>"$OUT/declaration-check.err"
./bin/heyon "$DECLARATION" >"$OUT/declaration-run.out" 2>"$OUT/declaration-run.err"
printf 'HOME\n' >"$OUT/declaration.expected"
cmp "$OUT/declaration.expected" "$OUT/declaration-run.out"
test ! -s "$OUT/declaration-run.err"

# Unresolved identifiers fail in semantic resolution before MIR or LLVM lowering.
set +e
./bin/heyon build "$PROVENANCE" -o "$OUT/unsupported-app" >"$OUT/provenance.out" 2>"$OUT/provenance.err"
provenance_status=$?
set -e
test "$provenance_status" -ne 0
grep -F 'test/fixtures/compiler/llvm_unsupported_provenance.hey' "$OUT/provenance.err" >/dev/null
grep -F 'binding read requires a selected value reference' "$OUT/provenance.err" >/dev/null
test ! -e "$OUT/unsupported-app"


# Multiline builtin calls share the same source scanner: two args stay accepted, three must fail before HIR/MIR.
./bin/heyon check "$MULTILINE_VALID" >"$OUT/multiline-valid-check.out" 2>"$OUT/multiline-valid-check.err"
./bin/heyon "$MULTILINE_VALID" >"$OUT/multiline-valid-run.out" 2>"$OUT/multiline-valid-run.err"
printf 'session_abc\n' >"$OUT/multiline-valid.expected"
cmp "$OUT/multiline-valid.expected" "$OUT/multiline-valid-run.out"
test ! -s "$OUT/multiline-valid-run.err"
assert_semantic_arity_failure multiline-check ./bin/heyon check "$MULTILINE_INVALID"
assert_semantic_arity_failure multiline-run ./bin/heyon "$MULTILINE_INVALID"
assert_semantic_arity_failure multiline-build ./bin/heyon build "$MULTILINE_INVALID" -o "$OUT/multiline-invalid-app"
test ! -e "$OUT/multiline-invalid-app"

assert_semantic_arity_failure check ./bin/heyon check "$INVALID"
assert_semantic_arity_failure run ./bin/heyon "$INVALID"
assert_semantic_arity_failure build ./bin/heyon build "$INVALID" -o "$OUT/invalid-app"
test ! -e "$OUT/invalid-app"

printf '%s\n' 'get builtin arity semantic-boundary regression ok check=true run=true build=true direct_llvm_valid_access=true declaration_safe=true multiline=true semantic_report=true provenance=true no_mir_consumer_cascade=true'
