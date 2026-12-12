#!/usr/bin/env sh
set -eu
REPO_ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
BUILD_DIR="$REPO_ROOT/build/restructure-agent00-runtime-link"
cd "$REPO_ROOT"
. "$REPO_ROOT/libexec/htgz-env.sh"

mkdir -p "$BUILD_DIR"
make -s build/jyt_runtime.o

ruby test/lib/restructure_c_contract.rb \
  --root "$REPO_ROOT" \
  --name runtime-link-closure \
  --output "$BUILD_DIR/contract" \
  --include runtime \
  --source test/fixtures/restructure/agent00_runtime_link_contract.c \
  --source test/fixtures/restructure/agent00_optional_compiler_node_bridge_stub.c \
  --object build/jyt_runtime.o \
  >/dev/null

"$BUILD_DIR/contract"
grep -F 'agent00_optional_compiler_node_bridge_stub.c' \
  "$BUILD_DIR/runtime-link-closure.command.txt" >/dev/null

cat > "$BUILD_DIR/intentional-compile-error.c" <<'C'
int main(void) {
  this_is_an_intentional_agent00_compile_error
  return 0;
}
C
if ruby test/lib/restructure_c_contract.rb \
  --root "$REPO_ROOT" \
  --name intentional-compile-error \
  --output "$BUILD_DIR/intentional-compile-error" \
  --source "$BUILD_DIR/intentional-compile-error.c" \
  >"$BUILD_DIR/intentional-compile-error.runner.stdout" \
  2>"$BUILD_DIR/intentional-compile-error.runner.stderr"
then
  printf '%s\n' 'intentional C compile failure unexpectedly succeeded' >&2
  exit 1
fi
grep -F 'command:' "$BUILD_DIR/intentional-compile-error.runner.stderr" >/dev/null
grep -F 'intentional-compile-error.c' "$BUILD_DIR/intentional-compile-error.runner.stderr" >/dev/null
grep -F -- '--- stderr ---' "$BUILD_DIR/intentional-compile-error.runner.stderr" >/dev/null

printf '%s\n' 'PASS: Agent 00 runtime link closure records exact commands and compile diagnostics on Darwin/Linux'
