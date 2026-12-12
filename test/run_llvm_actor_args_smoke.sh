#!/usr/bin/env sh
# Builds each program with the product compiler (`bin/jayotee build`) and checks the lines it prints.
# Formerly `heyc build --backend llvm-direct` (stage 0, deleted). The stage-0 .ll symbol greps that sat beside the
# output checks (hey_llvm_actor_spawn_values, hey_llvm_actor_arg_value, i64 4, jyt_llvm_actors_value, jyt_llvm_actor_pid_i64,
# hey_llvm_join_value_string, jyt_llvm_value_to_i64) went with stage 0: an emitted-IR grep is not a product assertion.
# RED: a planted wrong expected line must not match (checked after the first program).
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
BUILD_DIR="${BUILD_DIR:-build}"
if ! command -v clang >/dev/null 2>&1; then
  echo 'skipping llvm-actor-args-smoke: clang not found'
  exit 0
fi
mkdir -p "$BUILD_DIR"
# A missing product compiler is a failure, never a skip.
[ -x build/jyt-selfc ] || { echo "llvm-actor-args-smoke: RED build/jyt-selfc is missing (run make build/jyt-selfc)" >&2; exit 1; }

build_spec() {
  src="$1"
  out="$2"
  echo "llvm actor smoke: $src"
  ./bin/jayotee build "$src" -o "$out" >/dev/null
}
expect_line() {
  out="$1"
  expected="$2"
  "$out" | grep -F -x "$expected" >/dev/null
}

build_spec examples/actor_chain.jyt "$BUILD_DIR/llvm-actor-chain"
expect_line "$BUILD_DIR/llvm-actor-chain" 'final: through chain'
# RED control: a planted wrong expected line must not match.
if expect_line "$BUILD_DIR/llvm-actor-chain" 'final: not through chain'; then
  echo 'llvm_actor_args_smoke: RED control matched a planted wrong line' >&2; exit 1
fi

build_spec specs/language/700_llvm_actor_spawn_args_backend.jyt "$BUILD_DIR/llvm-spec-700"
expect_line "$BUILD_DIR/llvm-spec-700" 'final: Ada'

build_spec specs/language/701_llvm_actor_many_args_backend.jyt "$BUILD_DIR/llvm-spec-701"
expect_line "$BUILD_DIR/llvm-spec-701" 'A'
expect_line "$BUILD_DIR/llvm-spec-701" 'D'

build_spec specs/language/702_llvm_actor_registry_facades_backend.jyt "$BUILD_DIR/llvm-spec-702"
expect_line "$BUILD_DIR/llvm-spec-702" 'echo'

build_spec specs/language/703_llvm_join_boxed_collection_backend.jyt "$BUILD_DIR/llvm-spec-703"
expect_line "$BUILD_DIR/llvm-spec-703" 'a,b,c'

build_spec specs/language/704_llvm_actor_boxed_numeric_arg_backend.jyt "$BUILD_DIR/llvm-spec-704"
expect_line "$BUILD_DIR/llvm-spec-704" 'done'

build_spec specs/language/709_llvm_json_bool_nil_file_actor_parity_backend.jyt "$BUILD_DIR/llvm-spec-709"
expect_line "$BUILD_DIR/llvm-spec-709" 'true'

printf 'llvm_actor_args_smoke ok\n'
