#!/usr/bin/env sh
# Builds each program with the product compiler (`bin/jayotee build`) and checks the lines it prints.
# Formerly `heyc build --backend llvm-direct` (stage 0, deleted). The stage-0 .ll symbol greps that sat beside the
# output checks (jyt_llvm_value_to_i64, hey_llvm_json_put_key_bool, hey_llvm_write_target_string,
# hey_llvm_from_hex_value, hey_llvm_base64_value_string, jyt_llvm_json_len_i64, hey_llvm_read_file_string) went with stage 0: an emitted-IR grep is not a product assertion.
# RED: a planted wrong expected line must not match (checked after the first program).
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
BUILD_DIR="${BUILD_DIR:-build}"
if ! command -v clang >/dev/null 2>&1; then
  echo 'skipping llvm-build-smoke: clang not found'
  exit 0
fi
mkdir -p "$BUILD_DIR"
# A missing product compiler is a failure, never a skip.
[ -x build/jyt-selfc ] || { echo "llvm-build-smoke: RED build/jyt-selfc is missing (run make build/jyt-selfc)" >&2; exit 1; }

build_expect_any() {
  src="$1"
  out="$2"
  pattern="$3"
  echo "llvm build smoke: $src"
  ./bin/jayotee build "$src" -o "$out" >/dev/null
  "$out" | grep -E "$pattern" >/dev/null
}

build_expect_line() {
  src="$1"
  out="$2"
  expected="$3"
  echo "llvm build smoke: $src"
  ./bin/jayotee build "$src" -o "$out" >/dev/null
  "$out" | grep -F -x "$expected" >/dev/null
}

expect_line() {
  out="$1"
  expected="$2"
  "$out" | grep -F -x "$expected" >/dev/null
}

build_expect_any examples/llvm_scalar_smoke.jyt "$BUILD_DIR/llvm-scalar-smoke" 'llvm smoke|42'
build_expect_line examples/llvm_runtime_call_smoke.jyt "$BUILD_DIR/llvm-runtime-call-smoke" 'alpha beta'
# RED control: a planted wrong expected line must not match.
if expect_line "$BUILD_DIR/llvm-runtime-call-smoke" 'alpha gamma'; then
  echo 'llvm_build_smoke: RED control matched a planted wrong line' >&2; exit 1
fi
build_expect_line specs/language/358_function_branch_returns.jyt "$BUILD_DIR/llvm-spec-358" '7'
expect_line "$BUILD_DIR/llvm-spec-358" '0'
build_expect_line specs/language/359_llvm_string_locals_and_len.jyt "$BUILD_DIR/llvm-spec-359" 'Hello, Ada'
expect_line "$BUILD_DIR/llvm-spec-359" 'letters: 3'
build_expect_line specs/language/360_llvm_string_return_function.jyt "$BUILD_DIR/llvm-spec-360" 'status: ready'
build_expect_line specs/language/655_llvm_string_return_concat.jyt "$BUILD_DIR/llvm-spec-655" 'prefix:Ada:suffix'
build_expect_line specs/language/660_llvm_string_function_local_concat.jyt "$BUILD_DIR/llvm-spec-660" 'prefix:Ada:suffix'
build_expect_line specs/language/662_llvm_nested_boxed_key_chain.jyt "$BUILD_DIR/llvm-spec-662" 'Ada'
expect_line "$BUILD_DIR/llvm-spec-662" 'true'
build_expect_line specs/language/669_llvm_string_function_helper_calls.jyt "$BUILD_DIR/llvm-spec-669" 'Ada!'
expect_line "$BUILD_DIR/llvm-spec-669" 'Ada'
build_expect_line specs/language/670_llvm_string_function_text_module_helpers.jyt "$BUILD_DIR/llvm-spec-670" 'Ada:ok'
build_expect_line specs/language/671_llvm_string_function_file_path_helpers.jyt "$BUILD_DIR/llvm-spec-671" 'build/llvm-671.txt'
expect_line "$BUILD_DIR/llvm-spec-671" 'ok:llvm-671.txt'
build_expect_line specs/language/672_llvm_string_function_split_index.jyt "$BUILD_DIR/llvm-spec-672" 'Ada-Lovelace'
expect_line "$BUILD_DIR/llvm-spec-672" 'Lovelace'
build_expect_line specs/language/673_sleep_decimal_milliseconds.jyt "$BUILD_DIR/llvm-spec-673" 'before'
expect_line "$BUILD_DIR/llvm-spec-673" 'after'
build_expect_line specs/language/678_llvm_string_multi_arg_function.jyt "$BUILD_DIR/llvm-spec-678" 'Hey Ada'
build_expect_line specs/language/680_llvm_string_three_arg_function.jyt "$BUILD_DIR/llvm-spec-680" 'Hey Ada now'
build_expect_line specs/language/682_typed_ir_control_loop_backend.jyt "$BUILD_DIR/llvm-spec-682" '6'
expect_line "$BUILD_DIR/llvm-spec-682" 'true'
build_expect_line specs/language/684_typed_ir_c_string_backend.jyt "$BUILD_DIR/llvm-spec-684" 'Hey Ada'
expect_line "$BUILD_DIR/llvm-spec-684" 'Ada now'
build_expect_line specs/language/688_typed_ir_c_mixed_scalar_string_backend.jyt "$BUILD_DIR/llvm-spec-688" '42'
expect_line "$BUILD_DIR/llvm-spec-688" 'Hey Ada'
expect_line "$BUILD_DIR/llvm-spec-688" 'true'
build_expect_line specs/language/689_typed_ir_c_mixed_branch_backend.jyt "$BUILD_DIR/llvm-spec-689" 'Hey Ada'
expect_line "$BUILD_DIR/llvm-spec-689" '42'
expect_line "$BUILD_DIR/llvm-spec-689" 'true'
expect_line "$BUILD_DIR/llvm-spec-689" 'Ada chosen'
build_expect_line specs/language/690_typed_ir_c_string_len_backend.jyt "$BUILD_DIR/llvm-spec-690" 'Hey Ada'
expect_line "$BUILD_DIR/llvm-spec-690" '7'
expect_line "$BUILD_DIR/llvm-spec-690" 'true'
build_expect_line specs/language/691_typed_ir_c_string_predicate_backend.jyt "$BUILD_DIR/llvm-spec-691" 'true'
expect_line "$BUILD_DIR/llvm-spec-691" '3'
expect_line "$BUILD_DIR/llvm-spec-691" 'match'
build_expect_line specs/language/692_typed_ir_c_string_slice_trim_backend.jyt "$BUILD_DIR/llvm-spec-692" 'Ada'
expect_line "$BUILD_DIR/llvm-spec-692" 'Lovelace'
expect_line "$BUILD_DIR/llvm-spec-692" 'true'
build_expect_line specs/language/693_imported_module_math_parity.jyt "$BUILD_DIR/llvm-spec-693" '42'
expect_line "$BUILD_DIR/llvm-spec-693" '9'
expect_line "$BUILD_DIR/llvm-spec-693" '2'
build_expect_line specs/language/698_typed_ir_c_boxed_spread_literals_backend.jyt "$BUILD_DIR/llvm-spec-698" '{"name":"Ada","score":42,"city":"London"}'
expect_line "$BUILD_DIR/llvm-spec-698" '["Ada","Grace","Katherine"]'
build_expect_line specs/language/699_typed_ir_c_boxed_control_flow_backend.jyt "$BUILD_DIR/llvm-spec-699" 'has title'
expect_line "$BUILD_DIR/llvm-spec-699" '2'
expect_line "$BUILD_DIR/llvm-spec-699" 'loop'
build_expect_line specs/language/704_llvm_actor_boxed_numeric_arg_backend.jyt "$BUILD_DIR/llvm-spec-704" 'done'
build_expect_line specs/language/706_llvm_sleep_delay_ms_backend.jyt "$BUILD_DIR/llvm-spec-706" 'before'
expect_line "$BUILD_DIR/llvm-spec-706" 'after'
build_expect_line specs/language/140_imports.jyt "$BUILD_DIR/llvm-spec-140" 'pong'
build_expect_line specs/language/540_string_interpolation.jyt "$BUILD_DIR/llvm-spec-540" 'count=3 truth=true json={"name":"Ada"}'
build_expect_line specs/language/576_actor_tiny_spawn_args.jyt "$BUILD_DIR/llvm-spec-576" 'Ada'
build_expect_line specs/language/708_llvm_value_string_rendering_backend.jyt "$BUILD_DIR/llvm-spec-708" 'truth=true doc={"name":"Ada"}'
expect_line "$BUILD_DIR/llvm-spec-708" 'Ada'
build_expect_line specs/language/709_llvm_json_bool_nil_file_actor_parity_backend.jyt "$BUILD_DIR/llvm-spec-709" '{"name":"Ada","ok":true,"fail":false}'
expect_line "$BUILD_DIR/llvm-spec-709" 'missing: nil'
expect_line "$BUILD_DIR/llvm-spec-709" 'true'
expect_line "$BUILD_DIR/llvm-spec-709" 'alphabeta'
build_expect_line specs/language/711_llvm_bytes_codecs_backend.jyt "$BUILD_DIR/llvm-spec-711" '00ff41'
expect_line "$BUILD_DIR/llvm-spec-711" 'AP9B'
expect_line "$BUILD_DIR/llvm-spec-711" 'hi'

# Honest 1BRC source must compile as ordinary Hey without a benchmark ABI.
build_expect_line specs/language/921_file_range_and_cpu_primitives.jyt "$BUILD_DIR/llvm-spec-921" 'bcd'
expect_line "$BUILD_DIR/llvm-spec-921" 'true'
build_expect_line specs/language/922_llvm_boxed_branch_slot_initialization.jyt "$BUILD_DIR/llvm-spec-922" 'safe'
build_expect_line specs/language/887_property_sugar_backend_parity.jyt "$BUILD_DIR/llvm-spec-887" '3'
build_expect_line specs/language/891_llvm_collection_property_chain_backend.jyt "$BUILD_DIR/llvm-spec-891" '3'
expect_line "$BUILD_DIR/llvm-spec-891" '2'
build_expect_line specs/compiler/926_llvm_boxed_return_mixed_parameter_abi.jyt "$BUILD_DIR/llvm-spec-926" 'program'
expect_line "$BUILD_DIR/llvm-spec-926" 'true'

printf 'llvm_build_smoke ok\n'

build_expect_line specs/language/975_named_jobs_reliability.jyt "$BUILD_DIR/llvm-spec-975" 'completed'
