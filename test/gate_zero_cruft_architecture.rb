#!/usr/bin/env ruby
# frozen_string_literal: true

# Permanent zero-cruft architectural boundary gate (Findings 51 & 52):
# 1. Retired Stage-0, C-bridge, C-route wrapper, benchmark trees, dead generator scripts, and overlay relics remain absent.
# 2. Zero .tsv files exist anywhere under compiler/, stdlib/, or tools/ (except tools/product_matrix/registry.tsv).
# 3. Zero STRING_TABLE or space-padded ' key=val ' lookup blobs exist in compiler/ or stdlib/.
# 4. Zero 'jyt_llvm_' / 'hey_str_' / 'hey_sds_' / 'hey_frame_' / 'hey_region_' runtime symbol literals appear in
#    JytHir*, JytMirFacts, JytMirLiveness, JytMirPhysical, JytMirOwnership, or JytMirVerify.
# 5. Zero negative runtime_target_id (-90xx) or 7+ digit magic FNV target IDs appear in stdlib/Hey*.hey.
# 6. Zero __hey_mir_fast_ / __hey_mir_check_ / __hey_mir_global_ inline textual IR helpers appear in JytMirLlvm or JytMirC.
# 7. Zero retired budget/compatibility/cruft tokens appear in Makefile, stdlib/, runtime/, compiler/, bin/, libexec/, or docker/.
# 8. Makefile references zero missing test/* or tools/* scripts; tools/jyt_run.jyt uses AST admission; zero unreferenced
#    private fns exist in stdlib/Hey*.jyt or tools/hey_*.hey.
# 9. Zero non-extern annotations, zero *_choose ternary helpers, and zero fn/worker/actor/program blocks > 50 lines.
# 10. Runtime boundary (docs/humans/runtime-boundary.md lines 38-42): zero C stdlib codec files (jyt_rt_{json,yaml,markdown,base64,url,hex}*.c) or jyt_llvm_json_decode* C symbols.

ROOT = File.expand_path('..', __dir__)
failures = []

RETIRED_PATHS = %w[
  bench
  benchmarks
  docker/linux/bench
  DEVELOPER-DOCS-MANIFEST.sha256
  DEVELOPER-DOCS-OVERLAY.md
  OPEN-SEMANTICS.md
  OVERLAY-README.md
  PERFORMANCE_NEXT_STEPS.md
  PROCESS-HEY-SOURCE-HANDOFF.sh
  STDLIB-ALGORITHMS-ML-OVERLAY.md
  STDLIB-DATA-STRUCTURES-MANIFEST.sha256
  STDLIB-DATA-STRUCTURES-OVERLAY.md
  status_update.md
  bin/heyc
  bin/hirb
  bin/subcmds/hey-advise
  bin/subcmds/hey-build
  bin/subcmds/hey-calibrate
  bin/subcmds/hey-challenge
  bin/subcmds/hey-clean
  bin/subcmds/hey-expressions
  bin/subcmds/hey-learn
  bin/subcmds/hey-rebuild
  bin/subcmds/jayotee-doc-publish
  bin/subcmds/hey-rubyquiz-archive
  tools/hey_rubyquiz_archive.jyt
  bin/subcmds/hey-browser-js
  bin/subcmds/hey-ehy
  bin/subcmds/hey-llvm-gap-report
  bin/subcmds/hey-llvm-plan
  bin/subcmds/hey-llvm-priority-proof
  bin/subcmds/hey-selfhost-benchmark
  bin/subcmds/hey-selfhost-coverage
  bin/subcmds/hey-target-archive
  bin/subcmds/hey-verify-current
  bin/subcmds/hey-verify-plan
  compiler/fixtures/checked_numeric_call_arguments.jyt
  compiler/fixtures/checked_numeric_direct_refused.jyt
  compiler/schema/box_return_abi.tsv
  compiler/schema/boxed_call_results.tsv
  compiler/schema/candidate_names_diagnostics.tsv
  compiler/schema/candidate_names_facts.tsv
  compiler/schema/candidate_names_roles.tsv
  compiler/schema/final_syntax_defaults.tsv
  compiler/schema/final_syntax_fields.tsv
  compiler/schema/final_syntax_header.tsv
  compiler/schema/final_syntax_nodes.tsv
  compiler/schema/final_syntax_operators.tsv
  compiler/schema/generate_candidate_names_projection.rb
  compiler/schema/nodes.tsv
  compiler/schema/operators.tsv
  compiler/schema/runtime_callable_twins.tsv
  compiler/schema/runtime_native_value_abis.tsv
  compiler/schema/selfc_pipeline_lanes.tsv
  compiler/schema/structural_hir/operations.tsv
  compiler/schema/structural_hir/parser_form_coverage.tsv
  compiler/generated/final_syntax/final_syntax_schema.json
  libexec/claude01-env.sh
  libexec/hey-agent-campaign
  runtime/compiler_execution_inputs.h
  runtime/heyc.c
  runtime/hey_boxed_call_results.inc
  runtime/hey_compiled_in_modules.inc
  runtime/hey_compiler_nodes.c
  runtime/hey_compiler_nodes.h
  runtime/hey_compiler_nodes_bundle.c
  runtime/hey_compiler_nodes_generated.h
  runtime/hey_compress.c
  runtime/hey_compress.h
  runtime/hey_interp.c
  runtime/hey_interpreter_front.c
  runtime/hey_logical_operations.h
  runtime/hey_mir_native_arguments.h
  runtime/hey_native_value_abis.inc
  runtime/hey_node_builder.c
  runtime/hey_node_builder.h
  runtime/hey_package_project.inc
  runtime/hey_property_protocols.inc
  runtime/hey_receiver_operations.inc
  runtime/hey_receiver_protocols.inc
  runtime/hey_repl.c
  runtime/hey_runtime.c
  runtime/hey_runtime_core_adapters.h
  runtime/hey_runtime_core_adapters.inc
  runtime/hey_runtime_callables.inc
  runtime/hey_typed_intrinsics.inc
  runtime/interpreter_admission.h
  runtime/source_origin.h
  compiler/generated/HeyLogicalOperations.jyt
  compiler/generated/HeyModuleExposures.jyt
  compiler/generated/HeyNativeValueAbis.jyt
  compiler/generated/HeyPropertyProtocols.jyt
  compiler/generated/HeyReceiverProtocols.jyt
  compiler/generated/HeyRuntimeCallables.jyt
  compiler/generated/HeyStdlibArchiveMaterialization.tsv
  compiler/generated/HeyTypedIntrinsics.jyt
  compiler/generated/hey_node_compatibility.c
  compiler/generated/hey_node_compatibility.h
  compiler/generated/property_protocols.json
  compiler/generated/receiver_protocols.json
  compiler/generated/runtime_callables.json
  compiler/generated/runtime_operation_pairs.json
  compiler/generated/typed_intrinsic_registry.json
  compiler/module_exposure_forms.json
  compiler/schema/facade_delegations.tsv
  compiler/schema/property_protocols.tsv
  compiler/schema/receiver_protocols.tsv
  compiler/typed_intrinsic_registry.json
  stdlib/module_exposure_catalog.json
  stdlib/HeyAst.jyt
  stdlib/HeyC.jyt
  stdlib/HeyCEncoder.jyt
  stdlib/HeyExtern.jyt
  stdlib/JytLlvm.jyt
  stdlib/HeyParser.jyt
  stdlib/HeyResolutionProtocols.jyt
  stdlib/HeyRuntimeDescriptors.jyt
  stdlib/HeySyntax.jyt
  stdlib/runtime_bindings/HeyCompilerIntrinsics.jyt
  docs/developers/runtime-descriptor.md
  tools/actor_bench
  tools/actor_bench/efficiency_scorecard.rb
  tools/agents
  tools/bounded_native_phase.rb
  tools/bootstrap_stage1.rb
  tools/build_c_route.rb
  tools/build_cache/clang
  tools/build_cache/hey_build_cache.rb
  tools/build_from_seed.sh
  tools/c_route_build.rb
  tools/census_stdlib_direct_facade.rb
  tools/gen_module_closure_manifest.rb
  tools/gen_stdlib_facade_tables.rb
  tools/hey_ehy.jyt
  tools/hey_ehy_render_main.jyt
  tools/jyt_packager/metadata.jyt
  tools/runtime_abi_id.rb
  tools/time_rss.rb
  tools/update_seed.rb
  tools/build_stdlib_final_archive.rb
  tools/build_stdlib_final_archive.sh
  tools/build_typed_archive.rb
  tools/bump_alpha_version.rb
  tools/check_hir_mir_goldens.jyt
  tools/check_ll_link_compiler.rb
  tools/check_llvm_first_native_boundary.jyt
  tools/diagnose_selfc_build.sh
  tools/doc_examples_check.jyt
  tools/footprint.rb
  tools/gen_module_exposure_projection.rb
  tools/gen_prelude_builtins.rb
  tools/gen_property_protocols.rb
  tools/gen_receiver_protocols.rb
  tools/gen_runtime_callables.rb
  tools/gen_stdlib_archive.jyt
  tools/gen_typed_intrinsic_registry.rb
  tools/generate_facade_delegations.rb
  tools/derive_facade_delegations.rb
  tools/generate_final_syntax_nodes.rb
  tools/generate_logical_operations.rb
  tools/generate_logical_operations.sh
  tools/generate_module_exposure_catalog.rb
  tools/generate_restructure_operators.rb
  tools/generate_restructure_operators.sh
  tools/hey_browser_js_cli.js
  tools/hey_front_end_facts.jyt
  tools/hey_llvm_gap_report.jyt
  tools/hey_module_exposure_facts.jyt
  tools/hey_prelude_facts.jyt
  tools/hey_selfc.jyt
  tools/hey_selfhost_benchmark.jyt
  tools/hey_selfhost_coverage.jyt
  tools/hey_stage_oracles.jyt
  tools/llvm_archive_abi.rb
  tools/llvm_stage_instruction_count.cpp
  tools/perf_scaling_probe.rb
  tools/phase1_coverage_check.rb
  tools/phase1_coverage_check.sh
  tools/phase2_capability_census.rb
  tools/phase2_capability_census.sh
  tools/project_runtime_callables.rb
  tools/restructure_gate_ratchet.rb
  tools/restructure_gate_ratchet.sh
  tools/restructure_legacy_set_census.rb
  tools/restructure_legacy_set_census.sh
  tools/route_census.rb
  tools/self_host_tiny_probe.jyt
  tools/stdlib_archive_units.rb
  tools/stdlib_target_archive.rb
  specs/hir
  specs/mir
  specs/repl/180_stdlib_hey_c_import.in
  specs/repl/180_stdlib_hey_c_import.out
  test/check_external_metadata_contract.rb
  test/compress_wire_interop_test.c
  test/fixtures/native/external_metadata_contract.c
  test/gate_checked_numeric_call_arguments.rb
  test/gate_checked_numeric_call_environment.rb
  test/gate_external_metadata_contract.sh
  test/gate_i64arr_inline_element_read.sh
  test/gate_i64arr_inline_store_alias.sh
  test/gate_i64arr_param_take.sh
  test/gate_runtime_build_lock.rb
  test/known_red/i64arr_parameter_abi_contract.sh
  test/known_red/interpreted_emit_hir_segfault_contract.sh
  test/fixtures/compiler/interpreted_emit_hir_segfault_input.jyt
  tools/namespace_rename_rows.tsv
  tools/check_fixed_field_ergonomics.jyt
  tools/stdlib_lane_census.rb
  test/fixtures/stdlib_lanes/census_ceiling.txt
  specs/compiler/1019_fixed_fields_and_generated_heredocs_contract.jyt
  test/unwired_gates.tsv
  test/gate_unwired_gates.sh
  test/generated_code_text_scan_allowlist.tsv
  test/gate_no_generated_code_text_scan.rb
  test/run_release_verify.sh
  test/run_unwired_verify.sh
].freeze

RETIRED_PATHS.each do |rel|
  failures << "retired path resurrected: #{rel}" if File.exist?(File.join(ROOT, rel))
end

# Finding 52.1: Zero .tsv files anywhere under compiler/, stdlib/, or tools/ (except product_matrix registry)
ALLOWED_TSV_PATHS = %w[tools/product_matrix/registry.tsv].freeze
Dir.glob(File.join(ROOT, '{compiler,stdlib,tools}/**/*.tsv')).sort.each do |tsv_path|
  rel = tsv_path.delete_prefix("#{ROOT}/")
  next if ALLOWED_TSV_PATHS.include?(rel)
  failures << "banned .tsv table under compiler/stdlib/tools: #{rel}"
end

# Makefile script/path reference check
makefile_path = File.join(ROOT, 'Makefile')
makefile_text = File.read(makefile_path, mode: 'rb').force_encoding('UTF-8')
makefile_code = makefile_text.lines.reject { |line| line.lstrip.start_with?('#') }.join
makefile_code.scan(%r{(?<![A-Za-z0-9_$/.-])((?:test|tools)/[A-Za-z0-9_./-]+)(?![A-Za-z0-9_$/.*-])}).flatten.uniq.sort.each do |rel|
  next if rel.include?('$')
  full = File.join(ROOT, rel)
  next if File.exist?(full)
  failures << "Makefile references missing script/path: #{rel}"
end

# Finding 52.2: Zero STRING_TABLE or space-padded ' key=val ' lookup blobs in compiler/ or stdlib/
STRING_TABLE_BLOB_REGEX = /\bSTRING_TABLE\b|'(?: [A-Za-z0-9_.?:-]+=[A-Za-z0-9_.?,:|-]*)+ '|"(?: [A-Za-z0-9_.?:-]+=[A-Za-z0-9_.?,:|-]*)+ "/
Dir.glob(File.join(ROOT, '{compiler,stdlib}/**/*.{jyt,hey}')).sort.each do |path|
  rel = path.delete_prefix("#{ROOT}/")
  content = File.read(path, mode: 'rb').force_encoding('UTF-8')
  next unless content.match?(STRING_TABLE_BLOB_REGEX)

  content.each_line.with_index(1) do |line, lineno|
    next if line.lstrip.start_with?('#')
    next unless line.match?(STRING_TABLE_BLOB_REGEX)
    failures << "banned STRING_TABLE / space-padded lookup blob in #{rel}:#{lineno}: #{line.strip[0, 140]}"
  end
end

# Finding 52.3: Zero runtime C symbol literals in HIR or middle-end MIR passes
RUNTIME_SYM_LITERAL_REGEX = /['"]hey_(?:llvm|str|sds|frame|region)_/
middle_end_files = (
  Dir.glob(File.join(ROOT, 'stdlib/JytHir*.jyt')) +
  %w[
    stdlib/JytMirFacts.jyt
    stdlib/JytMirLiveness.jyt
    stdlib/JytMirPhysical.jyt
    stdlib/JytMirOwnership.jyt
    stdlib/JytMirVerify.jyt
  ].map { |rel| File.join(ROOT, rel) }
).uniq.sort

middle_end_files.each do |path|
  next unless File.file?(path)
  rel = path.delete_prefix("#{ROOT}/")
  content = File.read(path, mode: 'rb').force_encoding('UTF-8')
  next unless content.match?(RUNTIME_SYM_LITERAL_REGEX)

  content.each_line.with_index(1) do |line, lineno|
    next if line.lstrip.start_with?('#')
    next unless line.match?(RUNTIME_SYM_LITERAL_REGEX)
    failures << "banned runtime C symbol literal in middle-end pass #{rel}:#{lineno}: #{line.strip[0, 140]}"
  end
end

# Finding 52.4: Zero negative runtime_target_id (-90xx) or 7+ digit magic FNV target IDs in stdlib/Hey*.jyt
MAGIC_TARGET_ID_REGEX = /runtime_target_id:\s*-\d+|target\s*==\s*-90\d\d|\b(?:runtime_target_id|target_id|sem_tid|rtid|target)\s*(?:==|!=|:|=)\s*-?\d{7,}\b/
Dir.glob(File.join(ROOT, 'stdlib/Jyt*.jyt')).sort.each do |path|
  rel = path.delete_prefix("#{ROOT}/")
  content = File.read(path, mode: 'rb').force_encoding('UTF-8')
  next unless content.match?(MAGIC_TARGET_ID_REGEX)

  content.each_line.with_index(1) do |line, lineno|
    next if line.lstrip.start_with?('#')
    next unless line.match?(MAGIC_TARGET_ID_REGEX)
    failures << "banned synthetic negative or magic FNV target ID in #{rel}:#{lineno}: #{line.strip[0, 140]}"
  end
end

# Finding 52.5: Zero __hey_mir_fast_ / __hey_mir_check_ / __hey_mir_global_ inline textual IR helpers in JytMirLlvm or JytMirC
INLINE_MIR_HELPER_REGEX = /__hey_mir_(?:fast|check|global)_/
%w[stdlib/JytMirLlvm.jyt stdlib/JytMirC.jyt].each do |rel|
  path = File.join(ROOT, rel)
  next unless File.file?(path)
  content = File.read(path, mode: 'rb').force_encoding('UTF-8')
  next unless content.match?(INLINE_MIR_HELPER_REGEX)

  content.each_line.with_index(1) do |line, lineno|
    next if line.lstrip.start_with?('#')
    next unless line.match?(INLINE_MIR_HELPER_REGEX)
    failures << "banned inline textual IR helper in #{rel}:#{lineno}: #{line.strip[0, 140]}"
  end
end

# Finding 52.6: Zero retired budget, compatibility, or legacy cruft tokens across active trees
BANNED_TOKENS = %w[
  hey_c_emit_
  HeyCReachability
  __compiler_node_
  libhey_stdlib.a
  stdlib-archive
  HeyStdlibArchiveMaterialization
  heyc-bootstrap
  hey-browser-js
  hey_runtime_set_repl_mode
  hey_runtime_repl_mode
  token-budget
  occurrence_budget
  invalid_occurrence_budget
  name_traversal_budget
  resolution_budget
  ehy_registry_token_bound
  stdlib_compatibility
  HEYC_TEST_RUNTIME
  actor_definition_named_value
  spread_prefix
  __hey_mir_global_
  HeyPropertyProtocols
  HeyReceiverProtocols
  HeyModuleExposures
  HeyTypedIntrinsics
  HeyRuntimeDescriptors
  HeyRuntimeCallables
  jyt_llvm_json_decode
].freeze
BANNED_REGEX = Regexp.union(BANNED_TOKENS)

scan_files = [makefile_path]
%w[stdlib runtime compiler bin libexec docker].each do |dir|
  base = File.join(ROOT, dir)
  next unless File.directory?(base)
  Dir.glob(File.join(base, '**', '*')).sort.each do |path|
    next unless File.file?(path)
    scan_files << path
  end
end

scan_files.each do |path|
  rel = path.delete_prefix("#{ROOT}/")
  content = File.read(path, mode: 'rb')
  next unless content.match?(BANNED_REGEX)

  content.each_line.with_index(1) do |line, lineno|
    BANNED_TOKENS.each do |token|
      next unless line.include?(token)
      failures << "banned cruft token #{token.inspect} in #{rel}:#{lineno}: #{line.strip[0, 140]}"
    end
  end
end

# jyt_run AST admission invariant
hey_run_path = File.join(ROOT, 'tools/jyt_run.jyt')
jyt_run = File.read(hey_run_path, mode: 'rb').force_encoding('UTF-8')
unless jyt_run.include?("import 'stdlib:JytProgramResolution'") &&
       jyt_run.include?('JytFinalSyntaxNodes.jyt')
  failures << 'tools/jyt_run.jyt must import stdlib:JytProgramResolution and JytFinalSyntaxNodes'
end
unless jyt_run.include?('JytProgramResolution.collect(') &&
       jyt_run.include?('JytProgramResolution.collect_inline_eval(') &&
       jyt_run.include?('JytProgramResolution.write_admitted_snapshot(')
  failures << 'tools/jyt_run.jyt must admit file and -e units once through JytProgramResolution and stage admitted snapshots'
end
%w[heyc_parse_spec hey_run_eval_scan_line hey_run_eval_code_head hey_run_spec_strip_comment hey_run_wrap_eval_source hey_run_spec_blocks].each do |retired_ident|
  if jyt_run.include?(retired_ident)
    failures << "tools/jyt_run.jyt still contains retired scanner or source-rewriting marker #{retired_ident}"
  end
end

# Finding 52.7: Zero unreferenced private fns in stdlib/Jyt*.jyt or tools/jyt_*.jyt
Dir.glob(File.join(ROOT, '{stdlib/Jyt*.jyt,tools/jyt_*.jyt}')).sort.each do |path|
  rel = path.delete_prefix("#{ROOT}/")
  src = File.read(path, mode: 'rb').force_encoding('UTF-8')
  src.each_line.with_index(1) do |line, lineno|
    next unless line =~ /^\s*private\s+fn\s+([a-zA-Z0-9_?]+)(?=\(|\s|$)/
    name = Regexp.last_match(1)
    rx = /(?<![a-zA-Z0-9_])#{Regexp.escape(name)}(?![a-zA-Z0-9_?])/
    failures << "unreferenced private fn #{name} in #{rel}:#{lineno}" if src.scan(rx).size <= 1
  end
end

# Finding 52.8: Zero non-extern surface or internal carrier type annotations in stdlib/, compiler/, or tools/
NON_EXTERN_DECL_REGEX = /^\s*(?:private\s+|implicit\s+)?(?:fn|worker|actor)\s+[A-Za-z_]/
NON_EXTERN_ANNOT_REGEX = /:\s*[A-Za-z_][A-Za-z0-9_]*|\)\s*->\s*[A-Za-z_][A-Za-z0-9_]*/
Dir.glob(File.join(ROOT, '{stdlib,compiler,tools}/**/*.{jyt,hey}')).sort.each do |path|
  rel = path.delete_prefix("#{ROOT}/")
  src = File.read(path, mode: 'rb').force_encoding('UTF-8')
  src.each_line.with_index(1) do |line, lineno|
    next if line.lstrip.start_with?('#')
    next unless line.match?(NON_EXTERN_DECL_REGEX)
    next if line =~ /^\s*extern\s+fn\b/
    next unless line.match?(NON_EXTERN_ANNOT_REGEX)
    failures << "non-extern type/carrier annotation in #{rel}:#{lineno}: #{line.strip[0, 140]}"
  end
end

# Finding 52.9: Zero eager 3-arg ternary *_choose(cond, a, b) anti-pattern helpers in stdlib/ or tools/
Dir.glob(File.join(ROOT, '{stdlib,tools}/**/*.{jyt,hey}')).sort.each do |path|
  rel = path.delete_prefix("#{ROOT}/")
  src = File.read(path, mode: 'rb').force_encoding('UTF-8')
  src.each_line.with_index(1) do |line, lineno|
    next unless line =~ /^\s*(?:private\s+)?fn\s+[A-Za-z0-9_]*_choose\s*\(/
    failures << "banned eager *_choose ternary helper in #{rel}:#{lineno}: #{line.strip[0, 140]}"
  end
end

# Finding 52.10: Zero functions (fn/worker/actor) or program blocks > 50 lines across {stdlib,compiler,tools}/**/*.jyt
HEY_BLOCK_OPENERS = %w[fn worker actor program module spec if unless while until for supervise job case].freeze
HEY_HEREDOC_PREV = ['=', '(', ',', 'return', 'says', 'print', 'warn', 'fail', 'let', 'set', '+', ':', '[', '{'].freeze

def scan_hey_unit_lengths(src)
  stack = []
  finished = []
  heredoc_end = nil
  in_str = nil

  src.each_line.with_index(1) do |raw_line, lineno|
    if heredoc_end
      heredoc_end = nil if raw_line.strip == heredoc_end
      next
    end

    i = 0
    n = raw_line.length
    line_heredoc = nil
    prev_word = nil
    at_stmt_head = true

    while i < n
      ch = raw_line[i]
      if in_str.is_a?(String)
        if ch == '\\'
          i += 2
          next
        elsif in_str.length == 3 && raw_line[i, 3] == in_str
          in_str = nil
          i += 3
          next
        elsif in_str.length == 1 && ch == in_str
          in_str = nil
        end
        i += 1
        next
      elsif in_str.is_a?(Array)
        _, open_ch, close_ch, _ = in_str
        if ch == '\\'
          i += 2
          next
        elsif open_ch != close_ch && ch == open_ch
          in_str[3] += 1
        elsif ch == close_ch
          in_str[3] -= 1
          in_str = nil if in_str[3] == 0
        end
        i += 1
        next
      end

      if ch == '#'
        break
      elsif raw_line[i, 3] == '"""' || raw_line[i, 3] == "'''"
        in_str = raw_line[i, 3]
        at_stmt_head = false
        i += 3
      elsif ch == '\'' || ch == '"'
        in_str = ch
        at_stmt_head = false
        i += 1
      elsif ch == '%' && (raw_line[i + 1] == 'q' || raw_line[i + 1] == 'Q') && i + 2 < n && raw_line[i + 2] !~ /[A-Za-z0-9_]/
        delim = raw_line[i + 2]
        close_delim = { '(' => ')', '[' => ']', '{' => '}', '<' => '>' }[delim] || delim
        in_str = [:percent, delim, close_delim, 1]
        at_stmt_head = false
        i += 3
      elsif ch == '<' && raw_line[i + 1] == '<' && raw_line[i..-1] =~ /\A<<[-~]?['"]?([A-Za-z_][A-Za-z0-9_]*)['"]?/
        full_m = Regexp.last_match(0)
        tag = Regexp.last_match(1)
        if full_m.start_with?('<<~', '<<-') || prev_word.nil? || HEY_HEREDOC_PREV.include?(prev_word)
          line_heredoc ||= tag
          i += full_m.length
          at_stmt_head = false
        else
          prev_word = '<<'
          at_stmt_head = false
          i += 2
        end
      elsif ch =~ /[A-Za-z_]/
        m = raw_line[i..-1][/\A[A-Za-z_][A-Za-z0-9_?!]*/]
        before = i > 0 ? raw_line[i - 1] : nil
        after_ch = raw_line[i + m.length]
        if before != '.' && after_ch != ':'
          if m == 'end' && at_stmt_head
            top = stack.pop
            return [:unmatched_end, lineno] if top.nil?
            finished << [top[0], top[1], lineno, top[2]]
          elsif at_stmt_head && HEY_BLOCK_OPENERS.include?(m)
            stack << [m, lineno, raw_line.strip] unless m == 'fn' && prev_word == 'extern'
          elsif !at_stmt_head && m == 'fn' && raw_line[i + m.length..-1] =~ /\A\s*\(/ && ['=', '(', ',', '[', ':', 'return'].include?(prev_word)
            stack << ['fn_expr', lineno, raw_line.strip]
          elsif !at_stmt_head && m == 'end' && !stack.empty? && stack.last[0] == 'fn_expr'
            top = stack.pop
            finished << [top[0], top[1], lineno, top[2]]
          end
          prev_word = m
          at_stmt_head = false unless %w[private implicit extern].include?(m)
        else
          prev_word = '.' + m
          at_stmt_head = false
        end
        i += m.length
      elsif ch == ';'
        at_stmt_head = true
        prev_word = ';'
        i += 1
      elsif ch =~ /\s/
        i += 1
      else
        prev_word = ch
        at_stmt_head = false
        i += 1
      end
    end

    heredoc_end = line_heredoc if line_heredoc
  end

  return [:unclosed, stack.last[1]] unless stack.empty?
  [:ok, finished]
end

hey_unit_sources = {}
hey_unit_blocks = {}
hey_code_lines = {}

def strip_hey_comments_and_heredocs_for_gate(src)
  out = []
  heredoc = nil
  src.each_line do |raw|
    if heredoc
      if raw.strip == heredoc
        heredoc = nil
        out << ''
      else
        # Preserve #{...} interpolations inside heredocs while dropping raw literal text
        interp = []
        raw.scan(/#\{([^}]*)\}/) { |m| interp << m[0] }
        out << interp.join(' ')
      end
      next
    end
    line = raw.sub(/(^|\s)#(?!\{).*/, '\1')
    if (m = line.match(/<<[-~]?['"]?([A-Z_][A-Z0-9_]*)['"]?/))
      heredoc = m[1]
    end
    out << line.chomp
  end
  out
end

Dir.glob(File.join(ROOT, '{stdlib,compiler,tools}/**/*.{jyt,hey}')).sort.each do |path|
  rel = path.delete_prefix("#{ROOT}/")
  src = File.read(path, mode: 'rb').force_encoding('UTF-8')
  hey_unit_sources[rel] = src
  hey_code_lines[rel] = strip_hey_comments_and_heredocs_for_gate(src)
  status, blocks = scan_hey_unit_lengths(src)
  if status != :ok
    failures << "unbalanced block structure (#{status}) in #{rel}:#{blocks}"
    next
  end
  hey_unit_blocks[rel] = blocks
  blocks.each do |kind, start_ln, end_ln, head|
    next unless %w[fn worker actor program].include?(kind)
    span_len = end_ln - start_ln + 1
    next unless span_len > 50
    failures << "function/program block exceeds 50 lines (#{span_len} lines) in #{rel}:#{start_ln}-#{end_ln}: #{head[0, 100]}"
  end
end

# Finding 52.11: Zero self-recursive, shadowed duplicate, or unreferenced private fns across ALL {stdlib,compiler,tools}/**/*.jyt
hey_unit_blocks.each do |rel, blks|
  lines = hey_code_lines[rel]
  seen_priv = {}
  blks.each do |kind, s_ln, e_ln, head|
    next unless kind == 'fn' && head =~ /^\s*private\s+fn\s+([a-zA-Z0-9_?!]+)(?=\(|\s|$)/
    fname = Regexp.last_match(1)
    if seen_priv[fname]
      failures << "duplicate shadowed private fn #{fname} in #{rel}:#{s_ln} (first at :#{seen_priv[fname]})"
    end
    seen_priv[fname] = s_ln
    outside = (lines[0...(s_ln - 1)].to_a + lines[e_ln..].to_a).join("\n")
    rx = /(?<![a-zA-Z0-9_]|(?<!\.\.)\.)#{Regexp.escape(fname)}(?![a-zA-Z0-9_?!])/
    failures << "unreferenced private fn #{fname} in #{rel}:#{s_ln}" unless outside.match?(rx)
  end
end

# Finding 52.12: Zero global 0-read write-only internal record fields
reads_global = Hash.new(0)
hey_code_lines.each_value do |lines|
  lines.each do |l|
    l.scan(/(?<!\.)\.([a-z_][a-z0-9_?!]*)(?!\s*\()/) { |m| reads_global[m[0]] += 1 }
    l.scan(/['"]([a-z_][a-z0-9_?!-]*)['"]/) { |m| reads_global[m[0]] += 1 }
  end
end
(Dir.glob('{runtime,test,specs,tools}/**/*.{c,h,inc,rb,sh,jyt,hey}', base: ROOT) + ['bootstrap.c', 'Makefile']).uniq.each do |rel|
  next if hey_code_lines.key?(rel)
  full = File.join(ROOT, rel)
  next unless File.file?(full)
  txt = File.read(full, mode: 'rb').force_encoding('UTF-8')
  if rel.end_with?('.jyt', '.jyt')
    strip_hey_comments_and_heredocs_for_gate(txt).each do |l|
      l.scan(/(?<!\.)\.([a-z_][a-z0-9_?!]*)(?!\s*\()/) { |m| reads_global[m[0]] += 1 }
      l.scan(/['"]([a-z_][a-z0-9_?!-]*)['"]/) { |m| reads_global[m[0]] += 1 }
    end
  else
    txt.scan(/['":.>]([a-z_][a-z0-9_?!-]*)/) { |m| reads_global[m[0]] += 1 }
    txt.scan(/\b([a-z_][a-z0-9_?!]*):(?!:)/) { |m| reads_global[m[0]] += 1 } if rel.end_with?('.rb')
  end
end

MANIFEST_SCHEMA_TOOLS = %w[
  tools/jyt_windows_http_plan.jyt tools/jyt_windows_iocp_plan.jyt
  tools/jyt_windows_platform_plan.jyt tools/jyt_windows_process_plan.jyt
  tools/jyt_windows_sdk_stage.jyt tools/jyt_windows_test_bundle.jyt
  tools/jyt_android_sdk_stage.jyt tools/jyt_ios_sdk_stage.jyt
  tools/jyt_target_archive.jyt
  tools/jyt_abi_id.jyt tools/jyt_compile_request.jyt
  tools/jyt_bootstrap.jyt tools/jyt_bootstrap_cache.jyt tools/jyt_bootstrap_seed.jyt
  tools/jyt_module_closure.jyt tools/jyt_native_generate.jyt
  tools/jyt_package.jyt tools/jyt_packager.jyt tools/jyt_toolchain_core.jyt
  tools/jyt_challenges.jyt tools/jyt_run.jyt tools/jyt_repl.jyt tools/jyt_script_audit.jyt
  tools/jyt_codegen_sdk.jyt tools/jyt_codegen_stubs.jyt
].freeze

hey_code_lines.each do |rel, lines|
  next if MANIFEST_SCHEMA_TOOLS.include?(rel) || rel.start_with?('stdlib/runtime_bindings/')
  next unless rel.start_with?('stdlib/Jyt', 'compiler/', 'tools/') || %w[stdlib/Http.jyt stdlib/Tar.jyt].include?(rel)
  lines.each_with_index do |line, idx|
    next if rel == 'stdlib/Http.jyt' && idx + 1 >= 1840 # public transport_capabilities record
    clean = line.gsub(/'(?:\\.|[^'\\])*'(?!\s*:)/, "''").gsub(/"(?:\\.|[^"\\])*"(?!\s*:)/, '""')
    clean.scan(/(?:\{\s*|,\s*|\A\s*)([a-z_][a-z0-9_]*)\s*:(?!:)/) do |m|
      k = m[0]
      failures << "write-only internal record field `#{k}` in #{rel}:#{idx + 1}" if reads_global[k] == 0
    end
  end
end

# Finding 52.13: Zero closed IR string-tag comparisons, 'DUPLICATE' sentinels, or magic kind_id literals
ir_files = hey_code_lines.keys.select { |r| r == 'stdlib/JytIr.jyt' || r.start_with?('stdlib/JytHir', 'stdlib/JytMir') || r == 'tools/jyt_selfc_pipeline.jyt' }
ir_files.each do |rel|
  hey_code_lines[rel].each_with_index do |line, idx|
    if line =~ /\.(kind|form|effect|piece_form)\s*(?:==|!=)\s*['"]([a-zA-Z0-9_]+)['"]/
      next if rel == 'tools/jyt_selfc_pipeline.jyt' && Regexp.last_match(1) == 'kind' && Regexp.last_match(2) == 'hey'
      failures << "IR string-tag comparison `.#{Regexp.last_match(1)}` == '#{Regexp.last_match(2)}' in #{rel}:#{idx + 1}"
    end
    failures << "IR string sentinel 'DUPLICATE' in #{rel}:#{idx + 1}" if line =~ /==\s*['"]DUPLICATE['"]/
    if line =~ /\bkind_id\b[^=\n]*(?:==|!=)\s*(-?\d+)/ && ![-1, 0].include?(Regexp.last_match(1).to_i)
      failures << "magic kind_id integer literal #{Regexp.last_match(1)} in #{rel}:#{idx + 1}"
    end
  end
end

# Finding 52.14: Zero integer-keyed {} maps or internal composite string lookup keys
hey_code_lines.each do |rel, lines|
  int_maps = {}
  lines.each_with_index do |line, idx|
    if line =~ /\blet\s+([a-z_][a-z0-9_]*)\s*=\s*\{\s*\}/
      next if rel == 'stdlib/Collections.jyt' && lines[[idx - 2, 0].max..idx].join("\n").include?('fn index_by(')
      int_maps[Regexp.last_match(1)] = idx + 1
    end
    int_maps.each_key do |mvar|
      if line =~ /\bput\s*\(\s*#{Regexp.escape(mvar)}\s*,\s*(?:to_s\(|''\s*\+|\d+|[a-z_][a-z0-9_]*\.(?:unit_id|node_id|source_unit|id|index|slot_id)\b)/
        failures << "integer-keyed {} map `#{mvar}` (from :#{int_maps[mvar]}) in #{rel}:#{idx + 1}"
      end
    end
    if line =~ /\b(?:put|has\?)\s*\([^,]+,\s*[a-z_][a-z0-9_.]*\s*\+\s*['"][:|\/]['"]\s*\+/
      next if rel == 'stdlib/ScriptAudit.jyt'
      failures << "composite string lookup key in #{rel}:#{idx + 1}"
    end
  end
end

# Finding 52.15: Zero Perceus COW double-owners or nil-widening record/dictionary container detachments
NULLABLE_DOMAIN_FIELDS = %w[
  left right root tree parent next prev head tail child node owner target
  pending current active error err cause callback handler timer socket
  stream body cursor match cached fallback default_value sentinel
].freeze
GATE_CONTAINER_MUT_RX = /\b(?:push|put|del|delete|Dictionary\.put|Dictionary\.delete|Set\.add|Set\.delete|Deque\.push_front|Deque\.push_back|Deque\.pop_front|Deque\.pop_back|Heap\.push|Heap\.pop|[a-z_]*push_all)\s*\(/

hey_unit_blocks.each do |rel, blks|
  next if rel == 'stdlib/Backtracking.jyt'
  lines = hey_code_lines[rel]
  blks.each do |kind, s_ln, e_ln, _head|
    next unless %w[fn worker actor program].include?(kind)
    fbody = lines[(s_ln - 1)...e_ln]
    fbody.each_with_index do |line, bi|
      ln = s_ln + bi
      rest_of_fn = fbody[bi..].join("\n")

      if line =~ /\{\s*\.\.\.([a-z_][a-z0-9_.]*)\s*,([^{}]+)\}/
        base = Regexp.last_match(1)
        inner = Regexp.last_match(2)
        if inner =~ /\b(?:push|put|del|delete|Heap\.pop|Heap\.push|[a-z_]+_(?:put|delete|update)_node|[a-z_]+_bump|[a-z_]+_add)\s*\(\s*#{Regexp.escape(base)}\.([a-z_][a-z0-9_]*)\b/
          failures << "COW inline double-owner spread `{...#{base}, ... #{base}.#{Regexp.last_match(1)}}` in #{rel}:#{ln}"
        end
      end
      if line =~ /\bput\s*\(\s*([a-z_][a-z0-9_]*)\s*,\s*['"]([a-z_][a-z0-9_]*)['"]\s*,\s*[a-zA-Z0-9_.]+\(\s*\1\.\2\b/
        failures << "COW inline put double-owner on `#{Regexp.last_match(1)}.#{Regexp.last_match(2)}` in #{rel}:#{ln}"
      end
      if line =~ /\b(?:push|put|del|delete|Heap\.pop|Heap\.push|[a-z_]*push_all|tx_bump)\s*\(\s*([a-z_][a-z0-9_]*)\.([a-z_][a-z0-9_.]*)\b/
        rec_var = Regexp.last_match(1)
        fld_path = Regexp.last_match(2)
        later_lines = fbody[(bi + 1)..].to_a
        same_line_other = line.gsub(/\b#{Regexp.escape(rec_var)}\.#{Regexp.escape(fld_path)}\b/, '')
        live_same = same_line_other.match?(/(?<![a-zA-Z0-9_.])#{Regexp.escape(rec_var)}(?![a-zA-Z0-9_?!])/) &&
                    line !~ /\A\s*set\s+#{Regexp.escape(rec_var)}\s*=/
        live_later = false
        later_lines.each do |ll|
          if ll =~ /\A\s*set\s+#{Regexp.escape(rec_var)}\s*=(.*)/
            live_later = true if Regexp.last_match(1).match?(/(?<![a-zA-Z0-9_.])#{Regexp.escape(rec_var)}(?![a-zA-Z0-9_?!])/)
            break
          elsif ll.match?(/(?<![a-zA-Z0-9_.])#{Regexp.escape(rec_var)}(?![a-zA-Z0-9_?!])/)
            live_later = true
            break
          end
        end
        failures << "COW live-parent mutation on `#{rec_var}.#{fld_path}` while `#{rec_var}` stays live in #{rel}:#{ln}" if live_same || live_later
      end
      if line =~ /\{\s*\.\.\.[a-z_][a-z0-9_]*\s*,([^{}]*\bnil\b[^{}]*)\}/
        Regexp.last_match(1).scan(/(?:\A|,)\s*([a-z_][a-z0-9_]*)\s*:\s*nil\b/) do |m|
          fld = m[0]
          next if NULLABLE_DOMAIN_FIELDS.include?(fld)
          after = fbody[(bi + 1)..].to_a.join("\n")
          reattached = after.match?(/\b#{Regexp.escape(fld)}\s*:(?!\s*nil\b)/) || after.match?(/\bput\s*\([^,]+,\s*['"]#{Regexp.escape(fld)}['"]\s*,\s*(?!nil\b)/)
          if reattached && rest_of_fn.match?(GATE_CONTAINER_MUT_RX)
            failures << "nil-widening container detachment `#{fld}: nil` in #{rel}:#{ln} (use `[]` or `{}`)"
          end
        end
      end
      if line =~ /\b(Dictionary\.put|put)\s*\(\s*([a-z_][a-z0-9_]*)\s*,\s*([^,]+?)\s*,\s*nil\s*\)/
        put_fn = Regexp.last_match(1)
        obj_var = Regexp.last_match(2)
        key_expr = Regexp.last_match(3).strip
        next if put_fn == 'put' && !key_expr.start_with?("'", '"')
        fld_name = key_expr.gsub(/\A['"]|['"]\z/, '')
        next if NULLABLE_DOMAIN_FIELDS.include?(fld_name)
        after = fbody[(bi + 1)..].to_a.join("\n")
        reput = after.match?(/\b#{Regexp.escape(put_fn)}\s*\(\s*[a-z_][a-z0-9_]*\s*,\s*#{Regexp.escape(key_expr)}\s*,\s*(?!nil\b)/) ||
                (key_expr.start_with?("'", '"') && after.match?(/\b#{Regexp.escape(fld_name)}\s*:(?!\s*nil\b)/))
        if reput && after.match?(GATE_CONTAINER_MUT_RX)
          failures << "nil-widening container detachment `#{put_fn}(#{obj_var}, #{key_expr}, nil)` in #{rel}:#{ln} (use `[]` or `{}`)"
        end
      end
    end
  end
end

# Finding 52.16: Zero retired CLI subcommand citations across .jyt and runtime/*.{c,h,inc}
VALID_CLI_SUBCMDS = %w[
  help commands version hay expressions repl build check compile build-self
  phase phases selfc native toolchain link-ll test fmt doc docs describe
  package packages packager vendor doc-site site tour challenge challenges
  learn learning playground calibrate advise rubyquiz perf zip
  windows mobile verify rebuild clean cache install openssl-flags
  fix audit explain lsp target doctor
].freeze

# Invariant 17 (L-REL-105): Zero unwired test/gate_*.{sh,rb} and test/regression_*.{sh,rb} scripts (no TSV allowlist).
wiring_sources = [File.join(ROOT, 'Makefile')] +
  Dir.glob('{bin,libexec,tools,test}/**/*', base: ROOT)
     .reject { |rel| rel.start_with?('test/fixtures/') || rel.end_with?('.txt', '.tsv', '.md', '.json', '.html') || rel == 'test/regression_harness_integrity.sh' }
     .map { |rel| File.join(ROOT, rel) }
     .select { |p| File.file?(p) && !File.basename(p).start_with?('gate_') }
wiring_corpus = wiring_sources.map do |p|
  raw = File.read(p, mode: 'rb') rescue nil
  next '' if raw.nil? || raw.include?("\x00")
  raw.force_encoding('UTF-8').scrub('')
     .lines
     .reject { |l| l.lstrip.start_with?('#') }
     .join
end.join("\n")
Dir.glob('test/gate_*.{sh,rb}', base: ROOT).sort.each do |rel|
  base = File.basename(rel)
  next if base == 'gate_zero_cruft_architecture.rb' || wiring_corpus.include?(base)
  failures << "unwired gate script #{rel} (must be invoked by Makefile, VERIFY-HEY-RELEASE.sh, or a wired runner; L-REL-105)"
end

strip_shell_comments = lambda do |text|
  text.lines.reject { |line| line.lstrip.start_with?('#') }.join
end
reg_runner_sources = [File.join(ROOT, 'Makefile')] +
  Dir.glob('{bin,libexec,tools}/**/*', base: ROOT)
     .reject { |rel| rel.end_with?('_required_paths.txt') }
     .map { |rel| File.join(ROOT, rel) }
     .select { |p| File.file?(p) } +
  Dir.glob('test/{run_*,gate_*}.{sh,rb}', base: ROOT)
     .map { |rel| File.join(ROOT, rel) }
     .select { |p| File.file?(p) }
reg_spec_exec = Dir.glob('specs/**/*.jyt', base: ROOT).map do |rel|
  File.read(File.join(ROOT, rel), mode: 'rb').force_encoding('UTF-8')
      .lines.select { |l| !l.lstrip.start_with?('#') && l.include?('regression_') && !l.include?('Files.read_text') && !l.lstrip.start_with?('fail ') }
      .join
end.join("\n")
reg_base_corpus = reg_runner_sources.map { |p| strip_shell_comments.call(File.read(p, mode: 'rb').force_encoding('UTF-8')) rescue '' }.join("\n") + "\n" + reg_spec_exec
reg_files = Dir.glob('test/regression_*.{sh,rb}', base: ROOT).sort
reg_code = reg_files.reject { |r| r == 'test/regression_harness_integrity.sh' }
                    .to_h { |rel| [rel, strip_shell_comments.call(File.read(File.join(ROOT, rel), mode: 'rb').force_encoding('UTF-8'))] }
reg_files.each do |rel|
  base = File.basename(rel)
  next if reg_base_corpus.include?(base) || reg_code.any? { |other, txt| other != rel && txt.include?(base) }
  failures << "unwired regression script #{rel} (must be invoked by Makefile, VERIFY-HEY-RELEASE.sh, a wired runner, or a spec; L-REL-105)"
end

(hey_unit_sources.keys + Dir.glob('runtime/**/*.{c,h,inc}', base: ROOT).sort).uniq.each do |rel|
  txt = hey_unit_sources[rel] || File.read(File.join(ROOT, rel), mode: 'rb').force_encoding('UTF-8')
  txt.each_line.with_index(1) do |l, ln|
    next unless l =~ /(?:`|\b\.\/bin\/)hey\s+([a-z][a-z0-9_-]*)(?=[\s`'")]|$)/
    sub = Regexp.last_match(1)
    next if VALID_CLI_SUBCMDS.include?(sub) || sub.end_with?('.jyt', '.jyt') || %w[error warning lang runtime].include?(sub)
    failures << "retired CLI subcommand citation `hey #{sub}` in #{rel}:#{ln}"
  end
end

# Invariant 18 (docs/humans/runtime-boundary.md lines 38-42):
# Pure-JAyoTee stdlib owns JSON, YAML, Markdown, Base64, URL, and Hex codecs — never C runtime files,
# hidden C JSON parsers/encoders, or compiler stdlib-unit hijacks.
FORBIDDEN_RUNTIME_CODEC_GLOBS = %w[
  runtime/jyt_rt_json*.c
  runtime/jyt_rt_yaml*.c
  runtime/jyt_rt_markdown*.c
  runtime/jyt_rt_base64*.c
  runtime/jyt_rt_url*.c
  runtime/jyt_rt_hex*.c
].freeze
FORBIDDEN_RUNTIME_CODEC_GLOBS.each do |pattern|
  Dir.glob(File.join(ROOT, pattern)).sort.each do |path|
    rel = path.delete_prefix("#{ROOT}/")
    failures << "runtime-boundary violation (docs/humans/runtime-boundary.md:38-42): forbidden C codec file #{rel}"
  end
end
FORBIDDEN_RUNTIME_CODEC_TOKENS = %w[
  jyt_llvm_json_decode
  jyt_tjson_
  jyt_llvm_tensor_from_json
  jyt_llvm_json_try_encode_
  jyt_json_append_record_array_mode
].freeze
Dir.glob(File.join(ROOT, '{runtime,stdlib,tools}/**/*.{c,h,inc,jyt}')).sort.each do |path|
  rel = path.delete_prefix("#{ROOT}/")
  content = File.read(path, mode: 'rb')
  next unless FORBIDDEN_RUNTIME_CODEC_TOKENS.any? { |tok| content.include?(tok) }
  content.each_line.with_index(1) do |line, lineno|
    FORBIDDEN_RUNTIME_CODEC_TOKENS.each do |tok|
      next unless line.include?(tok)
      failures << "runtime-boundary violation (docs/humans/runtime-boundary.md:38-42): forbidden C codec symbol `#{tok}` in #{rel}:#{lineno}: #{line.strip[0, 120]}"
    end
  end
end
FORBIDDEN_LLVM_STDLIB_HIJACK_TOKENS = %w[
  json_unit_id
  llvm_is_json_encode_impl
].freeze
llvm_emitter_path = File.join(ROOT, 'stdlib/JytMirLlvm.jyt')
if File.file?(llvm_emitter_path)
  content = File.read(llvm_emitter_path, mode: 'rb')
  content.each_line.with_index(1) do |line, lineno|
    FORBIDDEN_LLVM_STDLIB_HIJACK_TOKENS.each do |tok|
      next unless line.include?(tok)
      failures << "runtime-boundary violation (Invariant 18): forbidden compiler stdlib hijack `#{tok}` in stdlib/JytMirLlvm.jyt:#{lineno}: #{line.strip[0, 120]}"
    end
  end
end

unless failures.empty?
  warn "gate_zero_cruft_architecture: RED (#{failures.length} violation(s))"
  failures.each { |msg| warn "  - #{msg}" }
  exit 1
end

puts "gate_zero_cruft_architecture: PASS (#{RETIRED_PATHS.length} retired paths absent, #{scan_files.length} files clean, all 17 Pure-IR, Perceus COW & L-REL-105 invariants verified)"
