#!/usr/bin/env ruby
# frozen_string_literal: true

# Verification suite for compiler-architecture-correction (Subagent 7):
#   1. Retirement of legacy stdlib/HeyVerify.jyt, bin/subcmds/heyc-test, tools/check_llvm_verify.jyt,
#      and projection/closure/cruft-ratchet hygiene.
#   2. Single 8-stage native compiler pipeline (hey-selfc-pipeline) driven by bin/subcmds/jayotee-compile,
#      bin/subcmds/jayotee-phase, and bin/subcmds/jayotee-selfc with ZERO hey_compiler_nodes_bundle.c link
#      dependency and ZERO C-emitter / heyc fallback.
#   3. Maintainer Ruling B3 exit codes (0, 1, 2, 70).
#   4. Clean post-stage3 SDK simulation with runtime/hey_compiler_nodes_bundle.c,
#      compiler/generated/hey_node_compatibility.{c,h}, bin/heyc, runtime/heyc.c, and seed/ absent.

require 'digest'
require 'fileutils'
require 'json'
require 'open3'
require 'rbconfig'
require_relative 'support/llvm_intrinsic_abi'

ROOT = File.expand_path('..', __dir__)
TMP_BASE = File.join(ROOT, 'build/tmp')
FileUtils.mkdir_p(TMP_BASE)
ENV['TMPDIR'] = TMP_BASE

PIPELINE_CANDIDATES = [
  ENV['JYT_PIPELINE_BIN'],
  File.join(ROOT, 'build/jyt-selfc-pipeline'),
  File.join(ROOT, 'build/jyt-selfc-pipeline-product'),
  File.join(ROOT, 'libexec/hey/hey-selfc-pipeline'),
  File.join(ROOT, 'build/jyt-selfc-pipeline-stage1')
].compact

PIPELINE_BIN = PIPELINE_CANDIDATES.find { |p| File.executable?(p) }
unless PIPELINE_BIN
  warn "FAIL: no compiled 8-stage hey-selfc-pipeline binary found among #{PIPELINE_CANDIDATES.inspect}"
  exit 1
end

INTERP_BIN = File.join(ROOT, 'build/jayotee')
JYT_BIN = File.join(ROOT, 'bin/jayotee')
HEY_COMPILE = File.join(ROOT, 'bin/subcmds/jayotee-compile')
HEY_PHASE = File.join(ROOT, 'bin/subcmds/jayotee-phase')
HEY_SELFC = File.join(ROOT, 'bin/subcmds/jayotee-selfc')

$checks = 0
$failures = []

def check(label, ok, detail = nil)
  $checks += 1
  if ok
    puts "PASS: #{label}"
  else
    msg = detail ? "#{label} -- #{detail}" : label
    warn "FAIL: #{msg}"
    $failures << msg
  end
end

def base_env(extra = {})
  rt_cache = File.join(ROOT, 'build/cache/runtime-objects')
  FileUtils.mkdir_p(rt_cache)
  scrubbed = ENV.keys.grep(/\A(HEY_|HTGZ_)/).to_h { |k| [k, nil] }
  scrubbed.merge(
    'PATH' => "/opt/homebrew/bin:/usr/bin:/bin:/usr/sbin:/sbin:#{ENV.fetch('PATH', '')}",
    'TMPDIR' => TMP_BASE,
    'XDG_CACHE_HOME' => File.join(ROOT, 'build/cache'),
    'JYT_CACHE_HOME' => File.join(ROOT, 'build/cache/driver-cutover'),
    'JYT_RUNTIME_OBJECT_CACHE_DIR' => rt_cache,
    'JYT_ROOT' => ROOT,
    'JYT_STDLIB_PATH' => File.join(ROOT, 'stdlib'),
    'JYT_PIPELINE_BIN' => PIPELINE_BIN
  ).merge(extra)
end

def run_cmd(*cmd, env: {}, chdir: ROOT)
  Open3.capture3(base_env(env), *cmd, chdir: chdir)
end

work = File.join(TMP_BASE, "driver-cutover-test-#{Process.pid}")
FileUtils.rm_rf(work)
FileUtils.mkdir_p(work)

begin
  # ============================================================================
  # 1. Legacy HeyVerify / heyc-test Retirement & Projection Hygiene
  # ============================================================================
  retired_paths = %w[
    stdlib/HeyVerify.jyt
    stdlib/JytMirIntrinsics.jyt
    stdlib/runtime_bindings/HeyRuntimeBindings.jyt
    stdlib/runtime_bindings/HeyReceivers.jyt
    tools/check_llvm_verify.jyt
    test/fixtures/compiler/stage_oracle_contract.jyt
    bin/subcmds/heyc-test
    compiler/generated/selfhost_seed
    compiler/generated/runtime_callables.json
    compiler/generated/HeyRuntimeCallables.jyt
    tools/gen_runtime_callables.rb
    tools/hey_module_exposure_facts.jyt
  ]
  retired_paths.each do |rel|
    check("retired path absent: #{rel}", !File.exist?(File.join(ROOT, rel)), rel)
  end

  projection_files = %w[
    compiler/generated/module_closure_manifest.json
    stdlib/runtime_bindings/JytPrelude.jyt
  ]
  projection_files.each do |rel|
    text = File.read(File.join(ROOT, rel))
    check("zero HeyVerify references in #{rel}", !text.include?('HeyVerify'), rel)
  end

  manifest_text = File.read(File.join(ROOT, 'compiler/generated/module_closure_manifest.json'))
  check('JytMirVerify present in module_closure_manifest.json', manifest_text.include?('JytMirVerify'))
  check('JytMirLlvm present in module_closure_manifest.json', manifest_text.include?('JytMirLlvm'))
  check('HeyRuntimeCallables absent from module_closure_manifest.json', !manifest_text.include?('HeyRuntimeCallables'))

  [
    ['module_closure_manifest --verify', [File.join(ROOT, 'build/jyt-bootstrap'), 'module-closure', '--verify']],
    ['jyt_abi_id --verify', [INTERP_BIN, 'tools/jyt_abi_id.jyt', '--verify']],
    ['gate_selfhost_seed_pipeline_no_sidecar', ['sh', 'test/gate_selfhost_seed_pipeline_no_sidecar.sh']],
    ['gate_make_no_stage0', ['sh', 'test/gate_make_no_stage0.sh']],
    ['gate_cruft_classification', [RbConfig.ruby, 'test/gate_cruft_classification.rb']],
    ['gate_cruft_ratchet', ['bash', 'test/gate_cruft_ratchet.sh']]
  ].each do |label, argv|
    out, err, st = run_cmd(*argv)
    check(label, st.success?, "exit=#{st.exitstatus} out=#{out.strip} err=#{err.strip}")
  end

  retired_import_src = File.join(work, 'import_hey_verify.jyt')
  File.write(retired_import_src, "import 'stdlib:HeyVerify'\nprogram\n  says 1\nend\n")
  _o, chk_err, chk_st = run_cmd(JYT_BIN, 'check', retired_import_src)
  check('hey check rejects import stdlib:HeyVerify with exit 2', chk_st.exitstatus == 2, "exit=#{chk_st.exitstatus} err=#{chk_err}")
  if File.executable?(INTERP_BIN)
    _o, imp_err, imp_st = run_cmd(INTERP_BIN, retired_import_src)
    check('hey rejects import stdlib:HeyVerify', !imp_st.success?, "exit=#{imp_st.exitstatus} err=#{imp_err}")
  end

  # ============================================================================
  # 2. Single 8-Stage Native Pipeline Verification & Zero Compiler-Nodes Link
  # ============================================================================
  compile_driver_bytes = File.binread(HEY_COMPILE)
  c_driver_path = File.join(ROOT, 'runtime/jyt_cli_driver.c')
  c_driver_src = File.file?(c_driver_path) ? File.read(c_driver_path) : ''
  check(
    'hey-compile link commands contain zero hey_compiler_nodes references',
    !compile_driver_bytes.include?('hey_compiler_nodes'.b) && !c_driver_src.include?('hey_compiler_nodes')
  )
  check(
    'hey-compile contains zero C-emitter stage calls',
    !compile_driver_bytes.include?('annotate-emit-c'.b) &&
      !c_driver_src.match?(/annotate-emit-c|emit-c\b/)
  )

  # Wrap real 8-stage pipeline to record exact single-process invocations for `hey check` and `hey build`
  stage_log = File.join(work, 'stages.log')
  wrapper_pipeline = File.join(work, 'recording-pipeline')
  File.write(wrapper_pipeline, <<~SH)
    #!/bin/sh
    printf '%s\\n' "$1" >> "#{stage_log}"
    exec "#{PIPELINE_BIN}" "$@"
  SH
  File.chmod(0o755, wrapper_pipeline)

  # Also wrap a broken pipeline lacking check-source / compile-llvm to verify fail-closed exit 70 (zero legacy 8-process fallback!)
  broken_stage_wrapper = File.join(work, 'broken-stage-only-pipeline')
  File.write(broken_stage_wrapper, <<~SH)
    #!/bin/sh
    if [ "$1" = "compile-llvm" ] || [ "$1" = "check-source" ]; then
      echo 'hey error: unsupported compiler phase' >&2
      exit 1
    fi
    exec "#{PIPELINE_BIN}" "$@"
  SH
  File.chmod(0o755, broken_stage_wrapper)

  valid_src = File.join(work, 'valid_app.jyt')
  File.write(valid_src, <<~HEY)
    fn add_pair(a, b)
      return a + b
    end

    program
      let total = add_pair(19, 23)
      if total != 42
        let _bad = 1 / (total - total)
      end
    end
  HEY

  FileUtils.rm_f(stage_log)
  out, err, st = run_cmd(JYT_BIN, 'check', valid_src, env: { 'JYT_PIPELINE_BIN' => wrapper_pipeline })
  check('hey check valid source exits 0', st.exitstatus == 0, "exit=#{st.exitstatus} out=#{out} err=#{err}")
  recorded_check_stages = File.exist?(stage_log) ? File.readlines(stage_log, chomp: true) : []
  check(
    'hey check runs single-process in-memory check-source (zero inter-stage JSON on disk)',
    recorded_check_stages == ['check-source'],
    "got #{recorded_check_stages.inspect}"
  )

  FileUtils.rm_f(stage_log)
  built_app = File.join(work, 'valid_app_bin')
  out, err, st = run_cmd(
    JYT_BIN, 'build', '--receipt', '--keep-ir', valid_src, '-o', built_app,
    env: { 'JYT_PIPELINE_BIN' => wrapper_pipeline }
  )
  check('hey build --receipt --keep-ir exits 0', st.exitstatus == 0, "exit=#{st.exitstatus} err=#{err}")
  recorded_build_stages = File.exist?(stage_log) ? File.readlines(stage_log, chomp: true) : []
  check(
    'hey build runs single-process in-memory compile-llvm (zero inter-stage JSON on disk)',
    recorded_build_stages == ['compile-llvm'],
    "got #{recorded_build_stages.inspect}"
  )

  # Verify fail-closed exit 70 when check-source / compile-llvm are unsupported (legacy 8-process fallback retired!)
  _brk_chk_o, _brk_chk_e, brk_chk_st = run_cmd(
    JYT_BIN, 'check', valid_src,
    env: { 'JYT_PIPELINE_BIN' => broken_stage_wrapper }
  )
  check('hey check fails closed with exit 70 on broken pipeline lacking check-source', brk_chk_st.exitstatus == 70, "exit=#{brk_chk_st.exitstatus}")

  broken_app = File.join(work, 'broken_app_bin')
  _brk_b_o, _brk_b_e, brk_b_st = run_cmd(
    JYT_BIN, 'build', '--keep-ir', valid_src, '-o', broken_app,
    env: { 'JYT_PIPELINE_BIN' => broken_stage_wrapper }
  )
  check('hey build fails closed with exit 70 on broken pipeline lacking compile-llvm', brk_b_st.exitstatus == 70 && !File.exist?(broken_app), "exit=#{brk_b_st.exitstatus}")
  check('hey build --receipt emits selfhost_emitter_backend=llvm', out.include?("selfhost_emitter_backend=llvm\n"), out)
  check('hey build --receipt emits selfhost_consumer=hey-llvm-text', out.include?("selfhost_consumer=hey-llvm-text\n"), out)
  check('hey build --keep-ir writes .ll artifact', File.file?("#{built_app}.ll") && File.size("#{built_app}.ll").positive?)
  check('hey build writes .build-cache.json receipt', File.file?("#{built_app}.build-cache.json"))

  receipt_json = JSON.parse(File.read("#{built_app}.build-cache.json"))
  check('build receipt schema is hey-native-build-inputs-v1', receipt_json['schema'] == 'hey-native-build-inputs-v1')
  check('build receipt builder is product', receipt_json['builder'] == 'product')
  input_paths = receipt_json.dig('execution_inputs', 'inputs').to_a.map { |r| r['path'].to_s }
  check(
    'build receipt has zero hey_compiler_nodes inputs',
    input_paths.none? { |p| p.include?('compiler_nodes') },
    input_paths.inspect
  )

  nm_out, _nm_err, nm_st = run_cmd('nm', built_app)
  ir_mod = LlvmIntrinsicAbi.probe_module("#{built_app}.ll")
  check(
    'compiled native binary and emitted LLVM IR exclude hey_compiler_nodes_bundle / node_compatibility / node_builder',
    nm_st.success? &&
      (ir_mod.symbol_names | ir_mod.called_symbols).none? { |sym| sym.include?('compiler_node') } &&
      !nm_out.include?('hey_compiler_node_children_builtin') &&
      !nm_out.include?('hey_generated_node_pair_for_field_id') &&
      !nm_out.include?('hey_node_builder_'),
    "nm exit=#{nm_st.exitstatus}"
  )

  app_out, app_err, app_st = run_cmd(built_app)
  check('compiled native binary exits 0', app_st.exitstatus == 0 && app_err.empty?, "exit=#{app_st.exitstatus} out=#{app_out.inspect} err=#{app_err}")

  # Link-inputs and compiler-identity JSON checks
  li_out, li_err, li_st = run_cmd(HEY_COMPILE, '--link-inputs')
  check('hey-compile --link-inputs exits 0', li_st.exitstatus == 0, li_err)
  li_json = JSON.parse(li_out)
  check('link-inputs schema is hey-current-link-inputs-v2', li_json['schema'] == 'hey-current-link-inputs-v2')
  check('link-inputs has zero compiler_nodes field', !li_json.key?('compiler_nodes_sha256') && !li_out.include?('compiler_nodes'))

  ci_out, ci_err, ci_st = run_cmd(HEY_COMPILE, '--compiler-identity')
  check('hey-compile --compiler-identity exits 0', ci_st.exitstatus == 0, ci_err)
  ci_json = JSON.parse(ci_out)
  check('compiler-identity lane is product', ci_json['lane'] == 'product')
  check('compiler-identity files exclude compiler_nodes', ci_json.fetch('files', {}).keys.none? { |k| k.include?('compiler_nodes') })

  # `hey phase` end-to-end verification
  phase_dir = File.join(work, 'phase')
  FileUtils.mkdir_p(phase_dir)
  adm_path = File.join(phase_dir, 'out.admitted.json')
  hir_path = File.join(phase_dir, 'out.hir')
  mir_path = File.join(phase_dir, 'out.mir')
  ll_path  = File.join(phase_dir, 'out.ll')
  ph_bin   = File.join(phase_dir, 'phase_app')

  [
    ['hey phase admit', [JYT_BIN, 'phase', 'admit', valid_src, '-o', adm_path], adm_path, ['resolve-source']],
    ['hey phase hir',   [JYT_BIN, 'phase', 'hir', adm_path, '-o', hir_path], hir_path, ['emit-hir']],
    ['hey phase mir',   [JYT_BIN, 'phase', 'mir', hir_path, '-o', mir_path], mir_path, ['compile-mir']],
    ['hey phase llvm',  [JYT_BIN, 'phase', 'llvm', mir_path, '-o', ll_path], ll_path, ['emit-llvm']],
    ['hey phase build', [JYT_BIN, 'phase', 'build', mir_path, '-o', ph_bin], ph_bin, ['emit-llvm']]
  ].each do |label, argv, artifact, expected_stages|
    FileUtils.rm_f(stage_log)
    _o, e, s = run_cmd(*argv, env: { 'JYT_PIPELINE_BIN' => wrapper_pipeline })
    got_stages = File.exist?(stage_log) ? File.readlines(stage_log, chomp: true) : []
    check("#{label} exits 0, writes artifact, and runs 1 stage (#{expected_stages.join})",
          s.exitstatus == 0 && File.file?(artifact) && got_stages == expected_stages,
          "exit=#{s.exitstatus} stages=#{got_stages.inspect} err=#{e}")
  end

  # Delete source copy and prove `hey phase run` executes standalone verified MIR without reading source in 1 stage
  mir_copy = File.join(phase_dir, 'standalone.mir')
  FileUtils.cp(mir_path, mir_copy)
  FileUtils.rm_f(stage_log)
  ph_run_out, ph_run_err, ph_run_st = run_cmd(JYT_BIN, 'phase', 'run', mir_copy, env: { 'JYT_PIPELINE_BIN' => wrapper_pipeline })
  ph_run_stages = File.exist?(stage_log) ? File.readlines(stage_log, chomp: true) : []
  check('hey phase run executes MIR cleanly in 1 emit-llvm stage (exit 0)',
        ph_run_st.exitstatus == 0 && ph_run_err.empty? && ph_run_stages == ['emit-llvm'],
        "exit=#{ph_run_st.exitstatus} stages=#{ph_run_stages.inspect} out=#{ph_run_out.inspect} err=#{ph_run_err}")

  # Retired phase surfaces fail closed with exit 2
  _o, _e, syn_st = run_cmd(JYT_BIN, 'phase', 'syntax', valid_src, '-o', File.join(phase_dir, 'x.syntax'))
  check('hey phase syntax retired with exit 2', syn_st.exitstatus == 2)
  _o, _e, nc_st = run_cmd(JYT_BIN, 'phase', 'build', mir_path, '-o', File.join(phase_dir, 'nc'), '--backend', 'native-c')
  check('hey phase build --backend native-c rejected with exit 2', nc_st.exitstatus == 2)

  # `hey-selfc` compatibility shim verification
  shim_mir = File.join(phase_dir, 'shim.mir')
  shim_hir = File.join(phase_dir, 'shim.hir')
  shim_ll = File.join(phase_dir, 'shim.ll')
  shim_facts = File.join(phase_dir, 'shim.ll.facts.json')
  shim_bin = File.join(phase_dir, 'shim_app')
  _o, e1, s1 = run_cmd(HEY_SELFC, '--check', valid_src)
  check('hey-selfc --check delegates cleanly (exit 0)', s1.exitstatus == 0, e1)
  FileUtils.rm_f(stage_log)
  _o, eh, sh = run_cmd(HEY_SELFC, '--emit-hir', valid_src, '-o', shim_hir, env: { 'JYT_PIPELINE_BIN' => wrapper_pipeline })
  got_hir_stages = File.exist?(stage_log) ? File.readlines(stage_log, chomp: true) : []
  check('hey-selfc --emit-hir runs single-process compile-hir (exit 0)',
        sh.exitstatus == 0 && File.file?(shim_hir) && got_hir_stages == ['compile-hir'],
        "exit=#{sh.exitstatus} stages=#{got_hir_stages.inspect} err=#{eh}")
  FileUtils.rm_f(stage_log)
  _o, e2, s2 = run_cmd(HEY_SELFC, '--emit-mir', valid_src, '-o', shim_mir, env: { 'JYT_PIPELINE_BIN' => wrapper_pipeline })
  got_mir_stages = File.exist?(stage_log) ? File.readlines(stage_log, chomp: true) : []
  check('hey-selfc --emit-mir runs single-process compile-source-mir (exit 0)',
        s2.exitstatus == 0 && File.file?(shim_mir) && got_mir_stages == ['compile-source-mir'],
        "exit=#{s2.exitstatus} stages=#{got_mir_stages.inspect} err=#{e2}")
  _o, e3, s3 = run_cmd(HEY_SELFC, '--entry-symbol', 'main', '--facts', shim_facts, valid_src, '-o', shim_ll)
  check('hey-selfc .ll + --facts delegates cleanly (exit 0)', s3.exitstatus == 0 && File.file?(shim_ll) && File.file?(shim_facts), e3)
  _o, e4, s4 = run_cmd(HEY_SELFC, valid_src, '-o', shim_bin)
  check('hey-selfc binary build delegates cleanly (exit 0)', s4.exitstatus == 0 && File.executable?(shim_bin), e4)
  _o, _e5, s5 = run_cmd(HEY_SELFC, '--output-backend', 'native-c', valid_src, '-o', File.join(phase_dir, 'bad'))
  check('hey-selfc --output-backend native-c rejected with exit 2', s5.exitstatus == 2)

  # ============================================================================
  # 3. Maintainer Ruling B3 Exit Codes (0, 1, 2, 70)
  # ============================================================================
  fail_src = File.join(work, 'runtime_fail.jyt')
  File.write(fail_src, <<~HEY)
    fn zero_for(x)
      return x - x
    end

    program
      let _boom = 10 / zero_for(7)
    end
  HEY
  fail_bin = File.join(work, 'runtime_fail_bin')
  _o, build_fail_err, build_fail_st = run_cmd(JYT_BIN, 'build', fail_src, '-o', fail_bin)
  check('hey build runtime-failing program exits 0', build_fail_st.exitstatus == 0, build_fail_err)
  _o, run_fail_err, run_fail_st = run_cmd(fail_bin)
  check('compiled runtime failure exits 1 (B3)', run_fail_st.exitstatus == 1 && run_fail_err.include?('hey error:'), "exit=#{run_fail_st.exitstatus} err=#{run_fail_err}")

  fail_mir = File.join(work, 'runtime_fail.mir')
  # Each phase consumes the previous phase's artifact: admit -> hir -> mir.
  _o, _e, fa_st = run_cmd(JYT_BIN, 'phase', 'admit', fail_src, '-o', fail_mir + '.admitted')
  _o, _e, fh_st = run_cmd(JYT_BIN, 'phase', 'hir', fail_mir + '.admitted', '-o', fail_mir + '.hir')
  _o, _e, fm_st = run_cmd(JYT_BIN, 'phase', 'mir', fail_mir + '.hir', '-o', fail_mir)
  check('hey phase mir on runtime-failing source exits 0', fa_st.exitstatus == 0 && fh_st.exitstatus == 0 && fm_st.exitstatus == 0)
  _o, pr_fail_err, pr_fail_st = run_cmd(JYT_BIN, 'phase', 'run', fail_mir)
  check('hey phase run uncaught runtime failure exits 1 (B3)', pr_fail_st.exitstatus == 1 && pr_fail_err.include?('hey error:'), "exit=#{pr_fail_st.exitstatus} err=#{pr_fail_err}")

  bad_syntax_src = File.join(work, 'bad_syntax.jyt')
  File.write(bad_syntax_src, "program\n  let x =\nend\n")
  bad_syntax_out = File.join(work, 'bad_syntax_bin')
  _o, _e, syn_chk_st = run_cmd(JYT_BIN, 'check', bad_syntax_src)
  check('hey check syntax error exits 2 (B3)', syn_chk_st.exitstatus == 2)
  _o, _e, syn_bld_st = run_cmd(JYT_BIN, 'build', bad_syntax_src, '-o', bad_syntax_out)
  check('hey build syntax error exits 2 and writes nothing (B3)', syn_bld_st.exitstatus == 2 && !File.exist?(bad_syntax_out))

  undef_src = File.join(work, 'undef_var.jyt')
  File.write(undef_src, "program\n  says definitely_undefined_identifier_xyz\nend\n")
  _o, _e, undef_st = run_cmd(JYT_BIN, 'check', undef_src)
  check('hey check undefined identifier exits 2 (B3)', undef_st.exitstatus == 2)

  _o, _e, missing_st = run_cmd(JYT_BIN, 'build', File.join(work, 'nonexistent.jyt'), '-o', File.join(work, 'out'))
  check('hey build missing source exits 2 (B3)', missing_st.exitstatus == 2)

  _o, _e, bad_flag_st = run_cmd(JYT_BIN, 'build', '--backend', 'native-c', valid_src, '-o', File.join(work, 'out'))
  check('hey build --backend native-c exits 2 (B3)', bad_flag_st.exitstatus == 2)

  _o, _e, missing_pipe_st = run_cmd(
    JYT_BIN, 'check', valid_src,
    env: { 'JYT_PIPELINE_BIN' => File.join(work, 'missing-pipeline-binary') }
  )
  check('missing JYT_PIPELINE_BIN exits 70 (B3)', missing_pipe_st.exitstatus == 70, "exit=#{missing_pipe_st.exitstatus}")

  crash_pipe = File.join(work, 'crash-pipeline.sh')
  File.write(crash_pipe, "#!/bin/sh\necho 'internal compiler invariant bug' >&2\nexit 1\n")
  File.chmod(0o755, crash_pipe)
  _o, _e, bug_st = run_cmd(
    JYT_BIN, 'build', valid_src, '-o', File.join(work, 'bug_out'),
    env: { 'JYT_PIPELINE_BIN' => crash_pipe }
  )
  check('internal compiler invariant failure exits 70 (B3)', bug_st.exitstatus == 70, "exit=#{bug_st.exitstatus}")

  # ============================================================================
  # 4. Post-stage3 Retirement Simulation (SDK WITHOUT compiler_nodes / heyc / seed)
  # ============================================================================
  sdk = File.join(work, 'post-stage3-sdk')
  %w[bin/subcmds bin/lib libexec/hey runtime stdlib].each { |d| FileUtils.mkdir_p(File.join(sdk, d)) }

  FileUtils.cp(File.join(ROOT, 'bin/lib/jyt-version-lib'), File.join(sdk, 'bin/lib/jyt-version-lib'))
  %w[hey-compile hey-phase hey-selfc hey-version jayotee-openssl-flags].each do |sub|
    src = File.join(ROOT, 'bin/subcmds', sub)
    dst = File.join(sdk, 'bin/subcmds', sub)
    FileUtils.cp(src, dst)
    File.chmod(0o755, dst)
  end
  FileUtils.cp(File.join(ROOT, 'bin/subcmds/jayotee-compile'), File.join(sdk, 'bin/jayotee-compile'))
  File.chmod(0o755, File.join(sdk, 'bin/jayotee-compile'))
  FileUtils.cp(File.join(ROOT, 'libexec/jayotee-command'), File.join(sdk, 'libexec/jayotee-command'))
  File.chmod(0o755, File.join(sdk, 'libexec/jayotee-command'))
  FileUtils.cp(File.join(ROOT, 'libexec/jyt-target-runtime'), File.join(sdk, 'libexec/jyt-target-runtime'))
  File.chmod(0o755, File.join(sdk, 'libexec/jyt-target-runtime'))
  FileUtils.cp(PIPELINE_BIN, File.join(sdk, 'libexec/hey/hey-selfc-pipeline'))
  File.chmod(0o755, File.join(sdk, 'libexec/hey/hey-selfc-pipeline'))
  FileUtils.cp(File.join(ROOT, 'build/jyt-driver'), File.join(sdk, 'libexec/hey/hey-driver'))
  File.chmod(0o755, File.join(sdk, 'libexec/hey/hey-driver'))

  # Zero-shell native post-stage3 bin/jayotee binary
  sdk_hey = File.join(sdk, 'bin/jayotee')
  FileUtils.cp(JYT_BIN, sdk_hey)
  File.chmod(0o755, sdk_hey)

  # Copy stdlib/ and ONLY pure runtime files (excluding ALL legacy compiler_nodes, node_builder, heyc.c)
  FileUtils.cp_r(Dir.glob(File.join(ROOT, 'stdlib/*')), File.join(sdk, 'stdlib'))
  retired_runtime_basenames = %w[
    hey_compiler_nodes_bundle.c
    hey_compiler_nodes.c
    hey_compiler_nodes.h
    hey_compiler_nodes_generated.h
    hey_node_builder.c
    hey_node_builder.h
    heyc.c
    hey_interp.c
    hey_interpreter_front.c
    hey_repl.c
  ]
  Dir.glob(File.join(ROOT, 'runtime/*')).each do |entry|
    next if retired_runtime_basenames.include?(File.basename(entry))
    FileUtils.cp_r(entry, File.join(sdk, 'runtime', File.basename(entry)))
  end

  # Verify ALL post-stage3 retired artifacts are completely deleted from the repository AND absent from the staged SDK
  %w[
    runtime/hey_compiler_nodes_bundle.c
    runtime/hey_compiler_nodes.c
    runtime/hey_compiler_nodes.h
    runtime/hey_compiler_nodes_generated.h
    runtime/hey_node_builder.c
    runtime/hey_node_builder.h
    runtime/heyc.c
    compiler/generated/hey_node_compatibility.c
    compiler/generated/hey_node_compatibility.h
    compiler/generated/HeyStdlibArchiveMaterialization.tsv
    compiler/generated/selfhost_seed
    stdlib/HeyVerify.jyt
    bin/heyc
    bin/subcmds/hey-target-archive
    tools/build_stdlib_final_archive.rb
    tools/build_stdlib_final_archive.sh
    tools/build_typed_archive.rb
    tools/stdlib_archive_units.rb
    tools/stdlib_target_archive.rb
  ].each do |deleted_rel|
    check("repository deletes retired #{deleted_rel}", !File.exist?(File.join(ROOT, deleted_rel)), deleted_rel)
  end
  %w[
    runtime/hey_compiler_nodes_bundle.c
    runtime/hey_compiler_nodes.h
    runtime/hey_compiler_nodes_generated.h
    runtime/hey_node_builder.c
    runtime/hey_node_builder.h
    runtime/heyc.c
    compiler/generated/hey_node_compatibility.c
    compiler/generated/hey_node_compatibility.h
    compiler/generated/selfhost_seed
    stdlib/HeyVerify.jyt
    bin/heyc
    libexec/hey/hey-toolchain
    seed
  ].each do |absent_rel|
    check("post-stage3 SDK omits #{absent_rel}", !File.exist?(File.join(sdk, absent_rel)), absent_rel)
  end

  sdk_env = {
    'JYT_ROOT' => sdk,
    'JYT_STDLIB_PATH' => File.join(sdk, 'stdlib'),
    'JYT_PIPELINE_BIN' => nil,
    'XDG_CACHE_HOME' => File.join(sdk, 'cache')
  }

  ver_out, ver_err, ver_st = run_cmd(sdk_hey, '--version', env: sdk_env, chdir: sdk)
  expected_ver = File.read(File.join(ROOT, 'stdlib/Version.jyt'))[/return '([^']+)'/, 1]
  check('post-stage3 SDK: hey --version exits 0', ver_st.exitstatus == 0 && ver_out.strip == expected_ver, "ver=#{ver_out.inspect} err=#{ver_err}")

  sdk_chk_out, sdk_chk_err, sdk_chk_st = run_cmd(sdk_hey, 'check', valid_src, env: sdk_env, chdir: sdk)
  check('post-stage3 SDK: hey check succeeds without compiler_nodes/seed/heyc', sdk_chk_st.exitstatus == 0, "out=#{sdk_chk_out} err=#{sdk_chk_err}")

  sdk_app = File.join(work, 'post_stage3_app')
  sdk_bld_out, sdk_bld_err, sdk_bld_st = run_cmd(sdk_hey, 'build', '--receipt', '--keep-ir', valid_src, '-o', sdk_app, env: sdk_env, chdir: sdk)
  check('post-stage3 SDK: hey build succeeds without compiler_nodes/seed/heyc', sdk_bld_st.exitstatus == 0 && File.executable?(sdk_app), "out=#{sdk_bld_out} err=#{sdk_bld_err}")

  sdk_run_out, sdk_run_err, sdk_run_st = run_cmd(sdk_app, env: sdk_env, chdir: sdk)
  check('post-stage3 SDK: compiled binary runs cleanly', sdk_run_st.exitstatus == 0 && sdk_run_err.empty?, "out=#{sdk_run_out.inspect} err=#{sdk_run_err}")

  sdk_mir = File.join(work, 'post_stage3.mir')
  _o, sdk_pa_err, sdk_pa_st = run_cmd(sdk_hey, 'phase', 'admit', valid_src, '-o', sdk_mir + '.admitted', env: sdk_env, chdir: sdk)
  _o, sdk_ph_err, sdk_ph_st = run_cmd(sdk_hey, 'phase', 'hir', sdk_mir + '.admitted', '-o', sdk_mir + '.hir', env: sdk_env, chdir: sdk)
  _o, sdk_pm_err, sdk_pm_st = run_cmd(sdk_hey, 'phase', 'mir', sdk_mir + '.hir', '-o', sdk_mir, env: sdk_env, chdir: sdk)
  sdk_pm_err = sdk_pa_err + sdk_ph_err + sdk_pm_err unless sdk_pa_st.exitstatus == 0 && sdk_ph_st.exitstatus == 0
  check('post-stage3 SDK: hey phase mir succeeds', sdk_pm_st.exitstatus == 0 && File.file?(sdk_mir), sdk_pm_err)

  sdk_pr_out, sdk_pr_err, sdk_pr_st = run_cmd(sdk_hey, 'phase', 'run', sdk_mir, env: sdk_env, chdir: sdk)
  check('post-stage3 SDK: hey phase run succeeds', sdk_pr_st.exitstatus == 0 && sdk_pr_err.empty?, "out=#{sdk_pr_out.inspect} err=#{sdk_pr_err}")

  # Verify libexec/jyt-target-runtime builds pure runtime object when hey_compiler_nodes_bundle.c is absent
  tr_out_dir = File.join(work, 'post-stage3-target-rt')
  tr_stdout, tr_stderr, tr_st = run_cmd(
    File.join(sdk, 'libexec/jyt-target-runtime'),
    tr_out_dir,
    'clang',
    env: sdk_env,
    chdir: sdk
  )
  check(
    'post-stage3 SDK: libexec/jyt-target-runtime builds hey_runtime.o without hey_compiler_nodes_bundle.c',
    tr_st.exitstatus == 0 && File.file?(File.join(tr_out_dir, 'hey_runtime.o')) && !File.exist?(File.join(tr_out_dir, 'hey_compiler_nodes.o')),
    "exit=#{tr_st.exitstatus} out=#{tr_stdout} err=#{tr_stderr}"
  )
ensure
  FileUtils.rm_rf(work)
end

if $failures.empty?
  puts "driver_single_pipeline_cutover_test: ALL #{$checks} CHECKS PASSED"
  exit 0
else
  warn "driver_single_pipeline_cutover_test: #{$failures.size}/#{$checks} CHECKS FAILED"
  exit 1
end
