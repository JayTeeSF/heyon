#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"

phase() {
  printf '\n== current verification: %s ==\n' "$1"
}

run() {
  label="$1"
  shift
  phase "$label"
  if "$@"
  then
    return 0
  else
    status=$?
    printf 'current_verification_failed=%s status=%s\n' "$label" "$status" >&2
    return "$status"
  fi
}

scope="${1:---full}"
case "$scope" in
  --current-slice|--focused|--full) ;;
  *) printf 'usage: ./bin/jayotee verify [--current-slice|--focused|--full]\n' >&2; exit 2 ;;
esac

if [ "${JYT_VERIFIED_BUILD_REUSE:-0}" = 1 ] && [ -x build/jayotee ] && [ -x build/jyt-full ] && [ -x build/jyt-selfc-pipeline-product ] && [ -x build/jyt-repl ]; then
  phase 'reusing verified build'
else
  if [ "$scope" != '--current-slice' ]; then
    run 'clean' make clean
  fi
  run 'build' make -j"${JYT_BUILD_JOBS:-4}"
fi
run 'version' ./bin/jayotee --version
run 'canonical CamelCase module migration' test/regression_canonical_camelcase_modules.sh
run 'jayotee fix migrate-hey regression' test/regression_fix_migrate_hey.sh
run 'canonical module Git index casing' test/regression_canonical_module_git_index_case.sh
run 'unbalanced delimiters are refused by both front ends' test/regression_unbalanced_delimiters.sh
run 'value semantics guard (I5 acceptance gate)' test/regression_value_semantics_guard.sh
run 'public native-C retirement regression' test/regression_public_native_c_retired.sh
run 'public native-C retirement language contract' ./bin/jayotee test specs/language/1138_public_native_c_retirement.hey
run 'public native-C retirement compiler contract' ./bin/jayotee test specs/compiler/1108_public_native_c_retirement_contract.hey
run 'release finalizer regression' test/regression_release_finalizer.sh
run 'release finalizer language contract' ./bin/jayotee test specs/language/1139_release_finalizer.hey
run 'release finalizer compiler contract' ./bin/jayotee test specs/compiler/1109_release_finalizer_contract.hey
run 'canonical compile request regression' test/regression_compile_request.sh
run 'canonical compile request compiler contract' ./bin/jayotee test specs/compiler/1110_compile_request_contract.hey
run 'LLVM fragment REPL regression' test/regression_llvm_fragment_repl.sh
run 'LLVM fragment REPL language contract' ./bin/jayotee test specs/language/1141_llvm_fragment_repl.hey
run 'LLVM fragment REPL compiler contract' ./bin/jayotee test specs/compiler/1111_llvm_fragment_repl_contract.hey
run 'LLVM-only tooling regression' test/regression_llvm_only_tooling.sh
run 'LLVM-only tooling language contract' ./bin/jayotee test specs/language/1142_llvm_only_tooling.hey
run 'LLVM-only tooling compiler contract' ./bin/jayotee test specs/compiler/1112_llvm_only_tooling_contract.hey
run 'package find index type preservation' test/regression_package_find_index_type_preservation.sh
run 'package find index language contract' ./bin/jayotee test specs/language/1137_package_find_index_type_preservation.hey
run 'package find index compiler contract' ./bin/jayotee test specs/compiler/1107_package_find_index_type_preservation_contract.hey
run 'inherited SIGCHLD process status regression' test/regression_process_inherited_sigchld.sh
run 'inherited SIGCHLD process compiler contract' ./bin/jayotee test specs/compiler/1105_process_inherited_sigchld_contract.hey
run 'source ZIP fail-fast regression' test/regression_source_zip_fail_fast.sh
run 'Windows generated child component receipt' test/regression_windows_component_receipts.sh
run 'Windows generated child native receipt contract' test/regression_windows_native_receipt_contract.sh
run 'Windows generated child test bundle contract' ./bin/jayotee test specs/compiler/990_windows_native_test_bundle_contract.hey
run 'Windows generated child promotion receipt contract' ./bin/jayotee test specs/language/1027_windows_native_receipt.hey
run 'Windows generated child test bundle' test/regression_windows_native_test_bundle.sh

if [ "$scope" = '--current-slice' ]; then
  run 'verification manifest' ./bin/jayotee tools/check_verification_manifest.jyt
  printf '\ncurrent verification ok scope=%s\n' "$scope"
  exit 0
fi

run 'source ZIP deflate' test/regression_source_zip_deflate.sh
run 'source archive smoke' make source-zip-smoke
run 'project package consumer language contract' ./bin/jayotee test specs/language/1116_package_project_consumer_workflow.hey
run 'project package local transaction regression' test/regression_package_project_ensure.sh
run 'project package graph audit regression' test/regression_package_project_graph_audit.sh
run 'project package graph failure regression' test/regression_package_project_graph_failures.sh
run 'project package graph backtracking regression' test/regression_package_project_backtracking.sh
run 'project package HTTP transaction regression' test/regression_package_project_remote_http.sh
run 'published package surface gate' test/gate_package_publish_exposes.sh
run 'user command-line contract gate' test/gate_user_cli_contract.sh
run 'fail-fast stdout order gate' test/gate_fail_fast_stdout_order.sh
run 'heyc native run gate' test/gate_heyc_run_native.sh
run 'interpreter and compiled lanes agree on the differential corpus' bash test/gate_differential_corpus.sh
run 'safepoint stack-limit gate' test/gate_safepoint_stack_limit.sh
run 'worker-pool scale policy gate' test/gate_jobs_scale_policy.sh
run 'actor per-message epilogue release regression' test/regression_actor_epilogue_release.sh
run 'interactive hey REPL command gate' test/gate_interactive_hey_repl.sh
run 'user bin layout regression' test/regression_cli_porcelain_layout.sh
run 'distributed runners build once regression' test/regression_distributed_runners_build_once.sh
run 'distributed examples default to TLS regression' test/regression_distributed_examples_tls_default.sh
run 'project package command registration regression' test/regression_package_command_registration.sh
run 'project package compiler contract' ./bin/jayotee test specs/compiler/1084_package_project_consumer_contract.hey
run 'schema validation language contract' ./bin/jayotee test specs/language/1118_schema_validation.hey
run 'schema validation LLVM regression' test/regression_schema_validation_llvm.sh
run 'schema validation compiler contract' ./bin/jayotee test specs/compiler/1086_schema_validation_llvm_contract.hey
run 'ordinary recursive language contract' ./bin/jayotee test specs/language/1115_naive_recursive_llvm.hey
run 'ordinary recursive LLVM regression' test/regression_naive_recursive_llvm.sh
run 'ordinary recursive compiler contract' ./bin/jayotee test specs/compiler/1083_naive_recursive_llvm_contract.hey
run 'mapped bytes and ordinary maps language contract' ./bin/jayotee test specs/language/923_mapped_bytes_and_ordinary_maps.hey
run 'generalized LLVM value facts language contract' ./bin/jayotee test specs/language/1119_generalized_llvm_value_facts.hey
run 'LLVM expression closure language contract' ./bin/jayotee test specs/language/1120_llvm_expression_closure.hey
run 'LLVM expression closure regression' test/regression_llvm_expression_closure.sh
run 'LLVM expression closure compiler contract' ./bin/jayotee test specs/compiler/1088_llvm_expression_closure_contract.hey
run 'lexical loop binding LLVM regression' test/regression_llvm_lexical_loop_binding_identity.sh
run 'lexical loop binding compiler contract' ./bin/jayotee test specs/compiler/1089_llvm_lexical_loop_binding_identity_contract.hey
run 'ordinary 1BRC compiler and application lanes' test/regression_honest_1brc_product_lanes.sh
run 'scheduler profile contract' ./bin/jayotee test specs/compiler/974_scheduler_cost_profile_contract.hey
run 'scheduler contention contract' ./bin/jayotee test specs/compiler/975_scheduler_contention_reduction_contract.hey
run 'generation-2 scheduler contract' ./bin/jayotee test specs/compiler/976_generation2_scheduler_contract.hey
run 'persistent reactor contract' ./bin/jayotee test specs/compiler/977_persistent_reactor_shutdown_contract.hey
run 'persistent reactor descriptor budget contract' ./bin/jayotee test specs/language/994_persistent_reactor_descriptor_budget.hey
run 'persistent reactor constrained-fd regression' sh -c 'ulimit -n 256 2>/dev/null || true; exec test/regression_persistent_reactor_shutdown.sh'
run 'Linux SDK compiler toolchain contract' ./bin/jayotee test specs/compiler/978_linux_sdk_toolchain_closure_contract.hey
run 'vendor target-contained SDK contract' ./bin/jayotee test specs/language/995_vendor_compiler_contained_sdk.hey
run 'SDK tree symlink-cycle regression' test/regression_sdk_tree_symlink_cycles.sh
run 'normalized SDK tree copy contract' ./bin/jayotee test specs/compiler/986_sdk_normalized_tree_copy_contract.hey
run 'Unix SDK target closure contract' ./bin/jayotee test specs/compiler/979_unix_sdk_target_closure_contract.hey
run 'Windows PE bootstrap writer contract' ./bin/jayotee test specs/language/999_windows_pe_bootstrap_writer.hey
run 'Windows PE bootstrap contract' ./bin/jayotee test specs/compiler/981_windows_pe_bootstrap_contract.hey
run 'Windows platform shim plan' ./bin/jayotee test specs/language/1000_windows_platform_shim_plan.hey
run 'Windows platform shim contract' ./bin/jayotee test specs/compiler/982_windows_platform_shim_contract.hey
run 'Windows process shim plan' ./bin/jayotee test specs/language/1001_windows_process_shim_plan.hey
run 'Windows process shim contract' ./bin/jayotee test specs/compiler/983_windows_process_shim_contract.hey
run 'Windows IOCP shim plan' ./bin/jayotee test specs/language/1002_windows_iocp_shim_plan.hey
run 'Windows IOCP shim contract' ./bin/jayotee test specs/compiler/984_windows_iocp_shim_contract.hey
run 'Windows HTTP TLS shim plan' ./bin/jayotee test specs/language/1003_windows_http_shim_plan.hey
run 'Windows HTTP TLS shim contract' ./bin/jayotee test specs/compiler/985_windows_http_shim_contract.hey
run 'normalized SDK tree copy contract' ./bin/jayotee test specs/compiler/986_sdk_normalized_tree_copy_contract.hey
run 'Windows cross SDK package contract' ./bin/jayotee test specs/compiler/987_windows_sdk_package_contract.hey
run 'Windows cross verification' test/run_windows_cross_verify.sh
run 'native FFI generation contract' ./bin/jayotee test specs/compiler/988_native_ffi_generation_contract.hey
run 'native FFI loader product contract' ./bin/jayotee test specs/compiler/989_native_ffi_loader_product_contract.hey
run 'external database package boundary' test/regression_external_database_package_boundary.sh
run 'external database package language contract' ./bin/jayotee test specs/language/1012_external_database_packages.hey
run 'external database package compiler contract' ./bin/jayotee test specs/compiler/996_external_database_package_boundary_contract.hey
run 'package launcher unrelated cwd' test/regression_package_launcher_unrelated_cwd.sh
run 'package launcher unrelated cwd language contract' ./bin/jayotee test specs/language/1013_package_launcher_unrelated_cwd.hey
run 'executable Tour of Hey' ./bin/jayotee tour verify
run 'Tour unrelated cwd regression' test/regression_tour_of_hey.sh
run 'Tour language contract' ./bin/jayotee test specs/language/1014_executable_tour_of_hey.hey
run 'documentation information architecture contract' ./bin/jayotee test specs/language/1015_documentation_information_architecture.hey
run 'documentation information architecture audit' ./bin/jayotee tools/check_docs_information_architecture.jyt
run 'browser playground profile contract' ./bin/jayotee test specs/language/1020_browser_playground_profile.hey
run 'integrated learning portal contract' ./bin/jayotee test specs/language/1021_integrated_learning_portal.hey
run 'learning portal product contract' ./bin/jayotee test specs/compiler/997_browser_learning_portal_product_contract.hey
run 'learning portal product lane' test/regression_learning_portal_product_lane.sh
run 'learning portal live regression' test/regression_learning_portal.sh
run 'nested boxed boolean contract' ./bin/jayotee test specs/compiler/994_nested_boxed_boolean_result_contract.hey
run 'Linux target-contained SDK and run bundle' test/regression_linux_sdk_target_closure.sh
run 'Darwin target-contained SDK and run bundle' test/regression_darwin_sdk_target_closure.sh
run 'Linux release and contained-toolchain closure' test/regression_vendor_container_modern_llvm.sh
run 'scheduler profile smoke' ./libexec/perf scheduler --skip-build --max-workers 2 --runs 1 --actor-items 200 --worker-items 200 --job-items 100 --stream-items 40 --rounds 2 --out build/regression-scheduler-profile
run 'verification manifest' ./bin/jayotee tools/check_verification_manifest.jyt
run 'documentation smoke' make docs-smoke
run 'documentation layout smoke' make docs-layout-smoke

if [ "$scope" = '--full' ]; then
  run 'observable suite' ./libexec/test --full
  run 'compiler contracts' ./libexec/test --compiler-contract
  run 'conformance' ./libexec/test --conformance
  run 'sanitizers' make sanitize-smoke
fi

printf '\ncurrent verification ok scope=%s\n' "$scope"
