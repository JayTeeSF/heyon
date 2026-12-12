#!/bin/sh
# Every Ehy program in the tree (examples/ehy_templating.jyt and the four Ehy specs) is held to its own spec block
# on the compiled route: `hey test FILE` compiles the program and its templates and checks stdout, the error text
# and the exit status the spec block states. Spec 713 is the template-miss path (ehy_template_not_compiled, exit 70).
# The interpreter is retired (Maintainer, November 11, 2026); this gate replaces
# gate_ehy_interpreter_differential.sh and keeps what its product lane and its spec lane asserted.
# Controls, on a copy of spec 712 outside the tree (its import spelled stdlib:Ehy):
#   GREEN  the copy unchanged passes, so a refusal below is the mutation and not the copy;
#   RED    the copy with one byte of its expected stdout changed (value: 42 -> value: 43) must FAIL;
#   RED    the copy with one byte of its template changed (Hello -> Hallo), expectation unchanged, must FAIL:
#          the compiled template's bytes are what is compared, not a stored answer.
# Usage: test/gate_ehy_compiled_programs.sh [--list]
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
# program<TAB>spec name
PROGRAMS='examples/ehy_templating.jyt	ehy templating example
specs/language/712_ehy_templating.jyt	ehy templating
specs/language/713_ehy_uncompiled_template_negative.jyt	ehy uncompiled template negative
specs/language/803_llvm_tooling_runtime_bugfix_cluster_backend.jyt	llvm tooling runtime bugfix cluster backend
specs/language/837_web_ehy_form_view_example.jyt	web ehy form view dispatch example'
TAB=$(printf '\t')
# --list: the programs alone, one per line (the Makefile's spec targets keep them off the interpreter loops).
if [ "${1:-}" = --list ]; then printf '%s\n' "$PROGRAMS" | cut -f1; exit 0; fi
WORK=$(mktemp -d "${TMPDIR:-/tmp}/gate-ehy-compiled.XXXXXX")
trap 'rm -rf "$WORK"' EXIT
. "$ROOT/test/lib_ehy_build_time.sh"
fail() { echo "gate_ehy_compiled_programs: FAIL: $*" >&2; exit 1; }
[ -x "$ROOT/bin/jayotee" ] || fail 'bin/jayotee is missing'


compiled_test() { # compiled_test DIR FILE LOG: `hey test FILE` from DIR; prints the exit status
  set +e
  (cd "$1" && env JYT_ROOT="$ROOT" JYT_STDLIB_PATH="$ROOT/stdlib" JYT_COMPILER_BUILD_DIR="$ROOT/build" \
    "$ROOT/bin/jayotee" test "$2") > "$3" 2>&1
  compiled_status=$?
  set -e
  echo "$compiled_status"
}

index=0
printf '%s\n' "$PROGRAMS" > "$WORK/programs.tsv"
while IFS="$TAB" read -r PROGRAM NAME; do
  index=$((index + 1))
  [ -f "$ROOT/$PROGRAM" ] || fail "$PROGRAM is missing"
  status=$(compiled_test "$ROOT" "$PROGRAM" "$WORK/$index.out")
  [ "$status" = 0 ] || { cat "$WORK/$index.out" >&2; fail "$PROGRAM: hey test exited $status"; }
  grep -qxF "PASS: $NAME" "$WORK/$index.out" || { cat "$WORK/$index.out" >&2; fail "$PROGRAM: no line 'PASS: $NAME'"; }
  if grep -q '^FAIL' "$WORK/$index.out"; then cat "$WORK/$index.out" >&2; fail "$PROGRAM: a spec failed"; fi
  echo "ok   hey test $PROGRAM: PASS: $NAME"
done < "$WORK/programs.tsv"
[ "$index" = 5 ] || fail "ran $index programs, not 5"

mkdir -p "$WORK/control"
sed "s|^import '../../stdlib/Ehy.jyt'\$|import 'stdlib:Ehy'|" "$ROOT/specs/language/712_ehy_templating.jyt" > "$WORK/control/green.jyt"
grep -qxF "import 'stdlib:Ehy'" "$WORK/control/green.jyt" || fail 'control: the copy of spec 712 does not import stdlib:Ehy'
status=$(compiled_test "$WORK/control" green.jyt "$WORK/green.out")
[ "$status" = 0 ] && grep -qxF 'PASS: ehy templating' "$WORK/green.out" || { cat "$WORK/green.out" >&2; fail "GREEN control: the unchanged copy of spec 712 did not pass (exit $status)"; }
echo "ok   GREEN control: the copy of spec 712 passes"

sed 's/value: 42\\n/value: 43\\n/' "$WORK/control/green.jyt" > "$WORK/control/red_expectation.jyt"
cmp -s "$WORK/control/green.jyt" "$WORK/control/red_expectation.jyt" && fail 'RED control: the expectation mutation changed nothing'
status=$(compiled_test "$WORK/control" red_expectation.jyt "$WORK/red_expectation.out")
if [ "$status" = 0 ] || grep -qxF 'PASS: ehy templating' "$WORK/red_expectation.out"; then cat "$WORK/red_expectation.out" >&2; fail 'RED control: a wrong expected stdout passed'; fi
echo "ok   RED control: one byte changed in the expected stdout fails (exit $status)"

sed "s/'Hello, <%= name %>!'/'Hallo, <%= name %>!'/" "$WORK/control/green.jyt" > "$WORK/control/red_template.jyt"
cmp -s "$WORK/control/green.jyt" "$WORK/control/red_template.jyt" && fail 'RED control: the template mutation changed nothing'
status=$(compiled_test "$WORK/control" red_template.jyt "$WORK/red_template.out")
if [ "$status" = 0 ] || grep -qxF 'PASS: ehy templating' "$WORK/red_template.out"; then cat "$WORK/red_template.out" >&2; fail 'RED control: a changed template still passed'; fi
echo "ok   RED control: one byte changed in the template fails (exit $status)"

echo "gate_ehy_compiled_programs: PASS ($index programs, 3 controls)"
