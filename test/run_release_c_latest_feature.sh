#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
VERSION="$(./bin/subcmds/heyon-version current)"
step() { printf '\n== release-c: %s ==\n' "$*"; }

# Build unconditionally: this gate is directly runnable and no preceding verifier can be assumed to have left the product
# tools behind. (Formerly it checked build/heyc; stage 0 is deleted.)
step "development compiler build"
if [ "${HEY_VERIFIED_BUILD_REUSE:-0}" = 1 ] && [ -x build/hey-selfc ] && [ -x build/hey-toolchain ] && [ -x build/hey-selfc-pipeline-product ] && [ -x build/hey-repl ]; then
  printf 'release-c: reusing verified build\n'
else
  make -j "${HEY_RELEASE_JOBS:-3}"
fi
for tool in build/hey-selfc build/hey-toolchain build/hey-selfc-pipeline-product build/hey-repl; do
  test -x "$tool" || { echo "release-c: RED $tool is missing (run make)" >&2; exit 1; }
done
./bin/heyon --version | grep "^${VERSION}$" >/dev/null

# Latest-slice only by design: Release A owns the full compiler/language matrix, so do not re-add it here.
step "current north-star artifact safety"
test/regression_program_mode_no_nil.sh
test/regression_runtime_object_cache_parallel_publish.sh
test/regression_process_dual_pipe_capture.sh
test/regression_target_matrix.sh

step "v${VERSION} latest compiler/runtime slices"
test/regression_canonical_camelcase_modules.sh
./bin/heyon test specs/compiler/1069_source_runner_cache_contract.hey
./bin/heyon test specs/language/1102_process_exec_env_argv_surface.hey
./bin/heyon test specs/language/1105_receiver_method_operator_precedence.hey
./bin/heyon test specs/compiler/1073_receiver_method_operator_precedence_contract.hey
./bin/heyon test specs/language/1106_boxed_property_param_llvm.hey
./bin/heyon test specs/language/1107_jobs_dynamic_journal_path_llvm.hey
./bin/heyon test specs/language/1114_package_index_llvm.hey
./bin/heyon test specs/language/1115_naive_recursive_llvm.hey
test/regression_naive_recursive_llvm.sh
./bin/heyon test specs/compiler/1083_naive_recursive_llvm_contract.hey
./bin/heyon test specs/language/923_mapped_bytes_and_ordinary_maps.hey
./bin/heyon test specs/language/1119_generalized_llvm_value_facts.hey
./bin/heyon test specs/language/1120_llvm_expression_closure.hey
test/regression_llvm_expression_closure.sh
./bin/heyon test specs/compiler/1088_llvm_expression_closure_contract.hey
test/regression_llvm_lexical_loop_binding_identity.sh
./bin/heyon test specs/compiler/1089_llvm_lexical_loop_binding_identity_contract.hey
test/regression_honest_1brc_product_lanes.sh
./bin/heyon test specs/compiler/1034_target_matrix_contract.hey

step "two independent Hey hosts through MIR and LLVM"
make selfhost-llvm-emitter-smoke

step "product distribution layout"
make dist-host >/dev/null
DIST="$(find dist -maxdepth 1 -type d -name "hey-${VERSION}-*" -print | head -1)"
test -n "$DIST"
test -x "$DIST/bin/heyon"
test -x "$DIST/bin/heyon-selfc"
test -x "$DIST/bin/heyon-package"
test -x "$DIST/libexec/hey/hey-toolchain"
test ! -e "$DIST/bin/heyc"

printf '\nrelease-c latest feature proof ok version=%s lanes=2\n' "$VERSION"
