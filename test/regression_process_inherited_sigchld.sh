#!/usr/bin/env sh
set -eu

ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"

out_dir="build/regression-process-inherited-sigchld"
fixture="test/fixtures/compiler/process_inherited_sigchld.jyt"
launcher_source="test/fixtures/process/ignore_sigchld_exec.c"
child_source="test/fixtures/process/exit_zero_child.c"
launcher="$out_dir/ignore-sigchld-exec"
child="$out_dir/exit-zero-child"
llvm_app="$out_dir/llvm-app"
expected="$out_dir/expected.txt"

rm -rf "$out_dir"
mkdir -p "$out_dir"

cat > "$expected" <<'EXPECTED'
true
0
inherited-child-ok
true
true
true
EXPECTED

"${CC:-cc}" -std=c11 -Wall -Wextra -Werror "$launcher_source" -o "$launcher"
"${CC:-cc}" -std=c11 -Wall -Wextra -Werror "$child_source" -o "$child"
# The native-C lane is gone (stage0 lane retired: stage 0 deleted); the interpreter runs the fixture under the
./bin/jayotee build "$fixture" -o "$llvm_app" >/dev/null

for lane in interpreter llvm
do
  case "$lane" in
    interpreter) set -- "$ROOT/build/jayotee" "$fixture" "$child" ;;
    llvm) set -- "$llvm_app" "$child" ;;
  esac
  "$launcher" "$@" > "$out_dir/$lane.out" 2> "$out_dir/$lane.err"
  if [ "$lane" = interpreter ]; then
  :
  fi
  test ! -s "$out_dir/$lane.err" || {
    cat "$out_dir/$lane.err" >&2
    exit 1
  }
  cmp -s "$expected" "$out_dir/$lane.out" || {
    echo "inherited SIGCHLD process regression failed in $lane lane" >&2
    diff -u "$expected" "$out_dir/$lane.out" >&2 || true
    exit 1
  }
done

"$launcher" "$ROOT/build/jayotee" test specs/language/746_process_run_argv_safe_execution.jyt \
  > "$out_dir/heyc-test.out" 2> "$out_dir/heyc-test.err"
test ! -s "$out_dir/heyc-test.err" || {
  cat "$out_dir/heyc-test.err" >&2
  exit 1
}
grep -F 'PASS: process run argv safe execution' "$out_dir/heyc-test.out" >/dev/null || {
  cat "$out_dir/heyc-test.out" >&2
  exit 1
}

echo 'process inherited SIGCHLD regression ok lanes=2 generated_child=true run_argv_status=true spawn_wait_status=true heyc_test_status=true auto_reap_normalized=true'
