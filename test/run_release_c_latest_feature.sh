#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
VERSION="$(./bin/subcmds/jayotee-version current)"
step() { printf '\n== release-c: %s ==\n' "$*"; }

# Build unconditionally: this gate is directly runnable and no preceding verifier can be assumed to have left the product
# tools behind. (Formerly it checked build/heyc; stage 0 is deleted.)
step "development compiler build"
if [ "${HEY_VERIFIED_BUILD_REUSE:-0}" = 1 ] && [ -x build/jyt-selfc ] && [ -x build/jyt-toolchain ] && [ -x build/jyt-selfc-pipeline-product ] && [ -x build/jyt-repl ]; then
  printf 'release-c: reusing verified build\n'
else
  make -j "${JYT_RELEASE_JOBS:-3}"
fi
for tool in build/jyt-selfc build/jyt-toolchain build/jyt-selfc-pipeline-product build/jyt-repl; do
  test -x "$tool" || { echo "release-c: RED $tool is missing (run make)" >&2; exit 1; }
done
./bin/jayotee --version | grep "^${VERSION}$" >/dev/null

# Latest-slice only by design: Release A owns the full compiler/language matrix, so do not re-add it here.
step "current north-star artifact safety"
test/regression_program_mode_no_nil.sh
test/regression_runtime_object_cache_parallel_publish.sh
test/regression_process_dual_pipe_capture.sh
test/regression_target_matrix.sh

step "v${VERSION} latest compiler/runtime slices"
test/regression_canonical_camelcase_modules.sh
./bin/jayotee test specs/compiler/1069_source_runner_cache_contract.jyt
./bin/jayotee test specs/language/1102_process_exec_env_argv_surface.jyt
./bin/jayotee test specs/language/1105_receiver_method_operator_precedence.jyt
./bin/jayotee test specs/compiler/1073_receiver_method_operator_precedence_contract.jyt
./bin/jayotee test specs/language/1106_boxed_property_param_llvm.jyt
./bin/jayotee test specs/language/1107_jobs_dynamic_journal_path_llvm.jyt
./bin/jayotee test specs/language/1114_package_index_llvm.jyt
./bin/jayotee test specs/language/1115_naive_recursive_llvm.jyt
test/regression_naive_recursive_llvm.sh
./bin/jayotee test specs/compiler/1083_naive_recursive_llvm_contract.jyt
./bin/jayotee test specs/language/923_mapped_bytes_and_ordinary_maps.jyt
./bin/jayotee test specs/language/1119_generalized_llvm_value_facts.jyt
./bin/jayotee test specs/language/1120_llvm_expression_closure.jyt
test/regression_llvm_expression_closure.sh
./bin/jayotee test specs/compiler/1088_llvm_expression_closure_contract.jyt
test/regression_llvm_lexical_loop_binding_identity.sh
./bin/jayotee test specs/compiler/1089_llvm_lexical_loop_binding_identity_contract.jyt
test/regression_honest_1brc_product_lanes.sh
./bin/jayotee test specs/compiler/1034_target_matrix_contract.jyt

step "two independent Hey hosts through MIR and LLVM"
make selfhost-llvm-emitter-smoke

step "product distribution layout"
make dist-host >/dev/null
DIST="$(find dist -maxdepth 1 -type d -name "hey-${VERSION}-*" -print | head -1)"
test -n "$DIST"
test -x "$DIST/bin/jayotee"
test -x "$DIST/bin/jayotee-selfc"
test -x "$DIST/bin/jayotee-package"
test -x "$DIST/libexec/hey/hey-toolchain"
test ! -e "$DIST/bin/heyc"

printf '\nrelease-c latest feature proof ok version=%s lanes=2\n' "$VERSION"
