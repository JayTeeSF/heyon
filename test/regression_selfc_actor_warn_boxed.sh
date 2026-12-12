#!/usr/bin/env sh
set -eu

ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
. "$ROOT/libexec/htgz-env.sh"
ROOT="$JYT_ROOT"

JYT_BIN="${JYT_BIN:-$ROOT/bin/jayotee}"
if [ ! -x "$JYT_BIN" ]; then
  printf '%s\n' 'FAIL: bin/jayotee is missing; run make first' >&2
  exit 2
fi

WORK_DIR="${OUT:-$ROOT/build/selfc-actor-warn-$$}"
rm -rf "$WORK_DIR"
mkdir -p "$WORK_DIR"
trap 'rm -rf "$WORK_DIR"' EXIT

build_fixture() {
  source=$1
  out=$2
  rm -f "$out" "$out.ll" "$out.log" "$out.err"
  if ! "$JYT_BIN" build --keep-ir "$source" -o "$out" >"$out.log" 2>"$out.err"; then
    printf '%s\n' "FAIL: $source did not build through bin/jayotee build" >&2
    cat "$out.log" "$out.err" >&2
    return 1
  fi
}

check_runtime() {
  out=$1
  expected_stdout=$2
  expected_stderr=$3
  failed=0
  test -x "$out" || failed=1
  JYT_RC_ASSERT=1 "$out" >"$out.stdout" 2>"$out.stderr" || failed=1
  test "$(cat "$out.stdout")" = "$expected_stdout" || failed=1
  test "$(cat "$out.stderr")" = "$expected_stderr" || failed=1
  if [ "$failed" -ne 0 ]; then
    printf '%s\n' "FAIL: $out output, exit, or RC assert lane differed" >&2
    printf '%s\n' "--- stdout ---" >&2
    cat "$out.stdout" 2>/dev/null >&2 || true
    printf '%s\n' "--- stderr ---" >&2
    cat "$out.stderr" 2>/dev/null >&2 || true
    return 1
  fi
}

BOXED_OUT="$WORK_DIR/selfc-actor-warn-boxed"
build_fixture test/fixtures/compiler/llvm_actor_warn_boxed.jyt "$BOXED_OUT"
awk '
  /call void @jyt_llvm_warn_value\(ptr / {
    if (!match($0, /ptr %[A-Za-z0-9_]+/)) exit 1
    operand = substr($0, RSTART, RLENGTH)
    released = 0
    for (i = 0; i < 4 && getline > 0; i++) {
      if ($0 == "  call void @jyt_llvm_release_value_ptr(" operand ")") {
        released = 1
        break
      }
      if ($0 ~ /^}/ || $0 ~ /^bb_/) break
    }
    if (!released) exit 1
    found++
  }
  END { if (found < 1) exit 1 }
' "$BOXED_OUT.ll" || {
  printf '%s\n' 'FAIL: owned computed warning operand was not released immediately after warning' >&2
  exit 1
}
check_runtime "$BOXED_OUT" done 'worker failed: n=1'

BORROWED_OUT="$WORK_DIR/selfc-actor-warn-borrowed"
build_fixture test/fixtures/compiler/llvm_actor_warn_borrowed.jyt "$BORROWED_OUT"
awk '
  /call void @jyt_llvm_warn_value\(ptr / {
    count++
    if (!match($0, /ptr %[A-Za-z0-9_]+/)) exit 1
    operand = substr($0, RSTART, RLENGTH)
    while (getline > 0) {
      if ($0 == "  call void @jyt_llvm_release_value_ptr(" operand ")") exit 1
      if ($0 ~ /^}/) break
    }
  }
  END { if (count < 1) exit 1 }
' "$BORROWED_OUT.ll" || {
  printf '%s\n' 'FAIL: borrowed actor warning operand was incorrectly released by the warning consumer' >&2
  exit 1
}
check_runtime "$BORROWED_OUT" done 'borrowed-message
borrowed-message'

printf '%s\n' 'PASS: actor boxed warnings preserve owned and borrowed lifetimes, output, containment'
