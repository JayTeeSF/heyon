# Phase 5 Formal Verification Assurance Hardening integration & negative-control test suite:
#   1. Small zero-dependency self-hosted Proof Certificate Checker (`stdlib/HeyCertCheck.hey`, < 350 LOC, solver_trust: 'none')
#   2. Lean 4 L5 Escape-Hatch Exporter (`stdlib/HeyLeanExport.hey`, zero sorry / zero custom axiom + SHA-256 manifest)
#   3. MutDafny-style Spec Mutation Testing & IronSpec-style Spec Sanity Checks (`--spec-mutate`)
#   4. Pure-Core Reference Evaluator Differential Oracle vs Compiled Native Heyon (`--diff-eval`, 60+ cases)
#   5. External negative controls (tampered Farkas certs, forged interval matrices, weak-spec surviving mutants)
#   6. Alive2-style MIR -> LLVM IR Translation Validation (`--validate-llvm`, Z3 QF_BV + 4 negative controls)
#   7. Diverse Double-Compiling (`--ddc`, Wheeler Trusting-Trust defense + identical-compiler negative control)

require 'digest'
require 'fileutils'
require 'json'
require 'open3'
require 'tmpdir'

WORKTREE = File.expand_path('..', __dir__)
HEY_ROOT = ENV.fetch('HEY_ROOT') do
  if File.file?(File.join(WORKTREE, 'build', 'hey-full'))
    WORKTREE
  else
    File.expand_path('../..', WORKTREE)
  end
end
STDLIB_PATH = ENV.fetch('HEY_STDLIB_PATH', File.join(WORKTREE, 'stdlib'))
PIPELINE_BIN = ENV.fetch('HEY_PIPELINE_BIN', File.join(HEY_ROOT, 'build', 'hey-selfc-pipeline-product'))
HEY_FULL = ENV.fetch('HEY_RUN_FULL', File.join(HEY_ROOT, 'build', 'hey-full'))
HARDEN_TOOL = File.join(WORKTREE, 'tools', 'hey_harden.hey')

def has_compiler_driver?(dir)
  %w[bin/heyon-compile build/hey-compile].any? { |rel| File.file?(File.join(dir, rel)) }
end

LAUNCHER_ROOT = if has_compiler_driver?(HEY_ROOT)
                  HEY_ROOT
                else
                  cand = File.expand_path('../../..', HEY_FULL)
                  has_compiler_driver?(cand) ? cand : HEY_ROOT
                end

RUN_ENV = {
  'HEY_ROOT' => LAUNCHER_ROOT,
  'HEY_SOURCE_ROOT' => WORKTREE,
  'HEY_STDLIB_PATH' => STDLIB_PATH,
  'HEY_PIPELINE_BIN' => PIPELINE_BIN,
  'HEY_RUN_FULL' => HEY_FULL
}.freeze

def need(cond, msg)
  raise "ASSERTION FAILED: #{msg}" unless cond
end

def run_harden(*argv)
  cmd = [HEY_FULL, HARDEN_TOOL, *argv]
  Open3.capture3(RUN_ENV, *cmd, chdir: WORKTREE)
end

def strip_lean_comments(src)
  out = +''
  i = 0
  n = src.length
  depth = 0
  while i < n
    if depth > 0
      if src[i, 2] == '/-'
        depth += 1
        i += 2
      elsif src[i, 2] == '-/'
        depth -= 1
        i += 2
      else
        out << "\n" if src[i] == "\n"
        i += 1
      end
    elsif src[i, 2] == '/-'
      depth = 1
      i += 2
    elsif src[i, 2] == '--'
      i += 1 while i < n && src[i] != "\n"
    else
      out << src[i]
      i += 1
    end
  end
  out
end

passed = 0
failed = 0
results = []

def run_case(name, results)
  row = { name: name, passed: false }
  begin
    yield row
    row[:passed] = true
  rescue => e
    row[:failure] = e.message
  end
  puts JSON.generate(row)
  results << row
  row[:passed]
end

Dir.mktmpdir('hey-phase5-hardening-') do |tmpdir|
  # ---------------------------------------------------------------------------
  # Case 1: HeyCertCheck.hey zero-dependency & < 350 LOC kernel invariants
  # ---------------------------------------------------------------------------
  run_case('cert_checker_kernel_footprint_and_zero_deps', results) do |row|
    cert_path = File.join(STDLIB_PATH, 'HeyCertCheck.hey')
    need(File.file?(cert_path), "missing #{cert_path}")
    src = File.read(cert_path)
    loc = src.lines.length
    imports = src.lines.select { |l| l.strip.start_with?('import ') }
    need(loc > 0 && loc < 350, "HeyCertCheck.hey must be < 350 LOC, got #{loc}")
    need(imports.empty?, "HeyCertCheck.hey must have zero imports, found: #{imports.inspect}")
    row[:loc] = loc
    row[:imports] = imports.length
    row[:sha256] = Digest::SHA256.hexdigest(src)
  end

  # ---------------------------------------------------------------------------
  # Case 2: --check-certs positive L4 theorems + built-in negative controls + receipt
  # ---------------------------------------------------------------------------
  run_case('cli_check_certs_l4_and_receipt', results) do |row|
    receipt_file = File.join(tmpdir, 'certs_receipt.json')
    out, err, st = run_harden('--check-certs', '--json', '--receipt', receipt_file)
    need(st.success?, "--check-certs failed (exit #{st.exitstatus}): #{err}\n#{out}")
    doc = JSON.parse(out)
    need(doc['schema'] == 'heyon-verify-receipt-v1', "unexpected receipt schema: #{doc['schema']}")
    need(doc['level'] == 'L4-certified', "expected level L4-certified, got #{doc['level']}")
    need(doc['solver_trust'] == 'none', "expected solver_trust none, got #{doc['solver_trust']}")
    need(doc['status'] == 'proved' && doc['ok'] == true, "expected proved receipt, got #{doc['status']}")
    cc = doc.dig('engines', 'check_certs')
    need(cc['ok'] == true, 'check_certs engine must pass')
    need(cc['checker_loc'] > 0 && cc['checker_loc'] < 350, "checker_loc out of bounds: #{cc['checker_loc']}")
    need(cc['theorems_verified'] == 7 && cc['theorems_total'] == 7, "expected 7/7 theorems, got #{cc['theorems_verified']}/#{cc['theorems_total']}")
    need(cc['farkas_obligations_checked'] == 20, "expected 20 Farkas obligations, got #{cc['farkas_obligations_checked']}")
    need(cc['standalone_passed'] == 3 && cc['standalone_total'] == 3, 'expected 3/3 standalone Farkas certs')
    need(cc['negative_controls_rejected'] == 7 && cc['negative_controls_total'] == 7, 'expected 7/7 negative controls rejected')
    need(File.file?(receipt_file), 'receipt file was not written')
    parsed_receipt = JSON.parse(File.read(receipt_file))
    need(parsed_receipt['level'] == 'L4-certified' && parsed_receipt['solver_trust'] == 'none', 'receipt file mismatch')
    row[:checker_loc] = cc['checker_loc']
    row[:theorems_verified] = cc['theorems_verified']
    row[:farkas_obligations] = cc['farkas_obligations_checked']
  end

  # ---------------------------------------------------------------------------
  # Case 3: External tampered certificate negative controls (--verify-cert-file)
  # ---------------------------------------------------------------------------
  run_case('negative_controls_tampered_farkas_and_interval_certs', results) do |row|
    # Positive control: Ruby-crafted rational Farkas certificate
    good_cert = {
      schema: 'heyon-proof-cert-v1',
      kind: 'farkas_unsat',
      vars: %w[x y],
      constraints: [
        { coeffs: [2, -1], rhs: 1 },
        { coeffs: [-1, 1], rhs: 0 },
        { coeffs: [-1, 0], rhs: -2 }
      ],
      multipliers: [{ num: 1, den: 2 }, { num: 1, den: 2 }, { num: 1, den: 2 }]
    }
    good_path = File.join(tmpdir, 'good_farkas.json')
    File.write(good_path, JSON.generate(good_cert))
    out_g, err_g, st_g = run_harden('--verify-cert-file', good_path, '--json')
    need(st_g.success?, "valid rational Farkas cert rejected: #{err_g} #{out_g}")
    need(JSON.parse(out_g)['ok'] == true, 'valid cert must return ok: true')

    # Tampered negative controls
    tampered = [
      ['neg_mult', 'cert_negative_multiplier', {
        schema: 'heyon-proof-cert-v1', kind: 'farkas_unsat', vars: ['x'],
        constraints: [{ coeffs: [1], rhs: 3 }, { coeffs: [-1], rhs: -4 }],
        multipliers: [-1, 1]
      }],
      ['bad_var_sum', 'cert_nonzero_var_sum', {
        schema: 'heyon-proof-cert-v1', kind: 'farkas_unsat', vars: ['x'],
        constraints: [{ coeffs: [1], rhs: 3 }, { coeffs: [-1], rhs: -4 }],
        multipliers: [3, 1]
      }],
      ['nonneg_rhs', 'cert_nonnegative_rhs', {
        schema: 'heyon-proof-cert-v1', kind: 'farkas_unsat', vars: ['x'],
        constraints: [{ coeffs: [1], rhs: 5 }, { coeffs: [-1], rhs: -5 }],
        multipliers: [1, 1]
      }],
      ['forged_matrix', 'cert_constraint_mismatch', {
        schema: 'heyon-proof-cert-v1', kind: 'interval_soundness', op: 'add',
        proofs: {
          lower_bound: {
            schema: 'heyon-proof-cert-v1', kind: 'farkas_unsat', vars: ['x'],
            constraints: [{ coeffs: [0], rhs: -1 }], multipliers: [1]
          },
          upper_bound: {
            schema: 'heyon-proof-cert-v1', kind: 'farkas_unsat', vars: ['x'],
            constraints: [{ coeffs: [0], rhs: -1 }], multipliers: [1]
          }
        }
      }],
      ['unknown_kind', 'cert_unknown_kind', {
        schema: 'heyon-proof-cert-v1', kind: 'smt_trust_me'
      }]
    ]

    rejected_codes = {}
    tampered.each do |label, expected_code, payload|
      p = File.join(tmpdir, "bad_#{label}.json")
      File.write(p, JSON.generate(payload))
      out_b, _err_b, st_b = run_harden('--verify-cert-file', p, '--json')
      need(!st_b.success?, "tampered cert #{label} MUST fail closed, got exit 0: #{out_b}")
      j = JSON.parse(out_b)
      need(j['ok'] == false && j['code'] == expected_code, "tampered #{label}: expected #{expected_code}, got #{j.inspect}")
      rejected_codes[label] = j['code']
    end
    row[:rejected] = rejected_codes
  end

  # ---------------------------------------------------------------------------
  # Case 4: --export-lean FILE (L5 Lean 4 export, zero sorry/axiom, SHA-256)
  # ---------------------------------------------------------------------------
  run_case('cli_export_lean_l5_and_audit', results) do |row|
    lean_out = File.join(tmpdir, 'HeyIntRanges.lean')
    out, err, st = run_harden('--export-lean', lean_out, '--json')
    need(st.success?, "--export-lean failed (exit #{st.exitstatus}): #{err}\n#{out}")
    doc = JSON.parse(out)
    el = doc.dig('engines', 'export_lean')
    mf = el['manifest']
    need(el['ok'] == true && el['wrote_file'] == true, 'export_lean must succeed and write file')
    need(el['auditor_negative_controls_ok'] == true, 'Lean auditor negative controls must pass')
    need(File.file?(lean_out), "expected Lean file at #{lean_out}")

    lean_text = File.read(lean_out)
    actual_sha = Digest::SHA256.hexdigest(lean_text)
    need(mf['schema'] == 'heyon-lean-export-v1', "unexpected Lean manifest schema: #{mf['schema']}")
    need(mf['lean_sha256'] == actual_sha, "Lean SHA-256 mismatch: manifest=#{mf['lean_sha256']} actual=#{actual_sha}")
    need(mf['sorry_count'] == 0 && mf['axiom_count'] == 0 && mf['admit_count'] == 0, "nonzero sorry/axiom/admit: #{mf.inspect}")

    code_only = strip_lean_comments(lean_text)
    need(!code_only.match?(/\bsorry\b/), 'exported Lean code contains sorry!')
    need(!code_only.match?(/\baxiom\b/), 'exported Lean code contains axiom!')
    need(!code_only.match?(/\badmit\b/), 'exported Lean code contains admit!')

    expected_theorems = %w[
      join_sound intersect_strict_sound add_sound subtract_sound
      negate_sound fits_i64_sound div_safe_sound
    ]
    expected_theorems.each do |thm|
      need(code_only.include?("theorem #{thm}"), "missing theorem #{thm} in exported Lean 4 module")
    end
    row[:theorems] = expected_theorems.length
    row[:lean_lines] = mf['lean_lines']
    row[:lean_sha256] = actual_sha
  end

  # ---------------------------------------------------------------------------
  # Case 5: --spec-mutate (MutDafny kill score + IronSpec weak-spec negative control)
  # ---------------------------------------------------------------------------
  run_case('cli_spec_mutate_kill_score_and_weak_spec_control', results) do |row|
    out, err, st = run_harden('--spec-mutate', '--json')
    need(st.success?, "--spec-mutate failed (exit #{st.exitstatus}): #{err}\n#{out}")
    doc = JSON.parse(out)
    sm = doc.dig('engines', 'spec_mutate')
    need(sm['ok'] == true, 'spec_mutate must pass')
    need(sm['total'] >= 10, "expected >= 10 mutants, got #{sm['total']}")
    need(sm['killed'] == sm['total'], "expected 100% mutation kill score, got #{sm['killed']}/#{sm['total']}")
    need(sm['baseline_passed'] == sm['baseline_total'], 'unmutated baseline must have 0 false kills')
    iron = sm['ironspec_checks']
    need(iron['baseline_pass'] == true && iron['vacuity_ok'] == true, 'IronSpec baseline/vacuity checks must pass')
    wc = iron['weak_spec_control']
    need(wc['survived'] > 0 && wc['detected_weak_spec'] == true, "weak-spec negative control MUST detect surviving mutants, got #{wc.inspect}")
    row[:killed] = sm['killed']
    row[:total] = sm['total']
    row[:kill_rate] = sm['kill_rate']
    row[:weak_spec_survived] = wc['survived']
  end

  # ---------------------------------------------------------------------------
  # Case 6: --diff-eval (Pure-Core Reference Evaluator vs compiled native Heyon)
  # ---------------------------------------------------------------------------
  run_case('cli_diff_eval_pure_core_vs_native', results) do |row|
    out, err, st = run_harden('--diff-eval', '--json')
    need(st.success?, "--diff-eval failed (exit #{st.exitstatus}): #{err}\n#{out}")
    doc = JSON.parse(out)
    de = doc.dig('engines', 'diff_eval')
    need(de['ok'] == true, "diff_eval failed: #{de.inspect}")
    need(de['total'] >= 50, "expected >= 50 diff-eval cases, got #{de['total']}")
    need(de['passed'] == de['total'] && de['failed'] == 0, "expected 100% diff-eval agreement, got #{de['passed']}/#{de['total']} mismatches=#{de['mismatches'].inspect}")
    need(de['abort_passed'] == de['abort_cases'] && de['abort_cases'] >= 5, "expected all abort probes to agree, got #{de['abort_passed']}/#{de['abort_cases']}")
    row[:cases_passed] = de['passed']
    row[:total] = de['total']
    row[:value_cases] = de['value_cases']
    row[:abort_cases] = de['abort_cases']
  end

  # ---------------------------------------------------------------------------
  # Case 7: --diff-eval --fuzz 500 (Scaled 500-Program Pure-Core Differential Fuzzer)
  # ---------------------------------------------------------------------------
  run_case('cli_diff_eval_fuzz_500_pure_core_vs_native', results) do |row|
    out, err, st = run_harden('--diff-eval', '--fuzz', '500', '--seed', '20261229', '--json')
    need(st.success?, "--diff-eval --fuzz 500 failed (exit #{st.exitstatus}): #{err}\n#{out}")
    doc = JSON.parse(out)
    de = doc.dig('engines', 'diff_eval')
    need(de['ok'] == true, "diff_eval --fuzz 500 failed: #{de.inspect}")
    need(de['fuzz_seed'] == 20261229, "expected fuzz_seed=20261229, got #{de['fuzz_seed']}")
    need(de['fuzz_total'] == 500, "expected fuzz_total=500, got #{de['fuzz_total']}")
    need(de['fuzz_passed'] == 500 && de['fuzz_failed'] == 0, "expected 500/500 fuzz pass, got #{de['fuzz_passed']}/#{de['fuzz_total']} mismatches=#{de['mismatches'].inspect}")
    need(de['fuzz_value_cases'] >= 480 && de['fuzz_abort_cases'] >= 10, "unexpected fuzz lane split: values=#{de['fuzz_value_cases']} aborts=#{de['fuzz_abort_cases']}")
    need(de['fuzz_abort_passed'] == de['fuzz_abort_cases'], "expected all fuzzed aborts to agree: #{de['fuzz_abort_passed']}/#{de['fuzz_abort_cases']}")
    need(de['passed'] == de['total'] && de['failed'] == 0 && de['total'] == 562, "expected 562/562 total agreement, got #{de['passed']}/#{de['total']}")
    row[:fuzz_passed] = de['fuzz_passed']
    row[:fuzz_total] = de['fuzz_total']
    row[:fuzz_value_cases] = de['fuzz_value_cases']
    row[:fuzz_abort_cases] = de['fuzz_abort_cases']
    row[:total_passed] = de['passed']
    row[:total] = de['total']
  end

  # ---------------------------------------------------------------------------
  # Case 8: Live Runtime Deterministic Scheduler Seed (HEY_SCHED_SEED + HEY_SCHED_TRACE)
  # ---------------------------------------------------------------------------
  run_case('runtime_deterministic_sched_seed_and_trace_replay', results) do |row|
    rt_obj = File.join(WORKTREE, 'build', 'hey_runtime.o')
    actors_c = File.join(WORKTREE, 'runtime', 'hey_rt_actors.c')
    if !File.file?(rt_obj) || File.mtime(rt_obj) < File.mtime(actors_c)
      _mo, me, mst = Open3.capture3('make', 'build/hey_runtime.o', chdir: WORKTREE)
      need(mst.success?, "make build/hey_runtime.o failed: #{me}")
    end
    need(File.file?(rt_obj), "missing worktree runtime object at #{rt_obj}")

    actor_src = <<~HEY
      actor worker(id, sink)
        state n = 0
        receive msg
        if msg == 'done'
          send sink, id + ':' + to_s(n)
          exit
        end
        set n = n + msg
      end

      actor coordinator
        state started = false
        state got = 0
        state log = []
        receive msg
        if !started
          set started = true
          let w1 = spawn worker('A', msg)
          let w2 = spawn worker('B', msg)
          let w3 = spawn worker('C', msg)
          let i = 1
          while i <= 5
            send w1, i
            send w2, i * 10
            send w3, i * 100
            set i = i + 1
          end
          send w1, 'done'
          send w2, 'done'
          send w3, 'done'
        else
          set log = push(log, msg)
          set got = got + 1
          if got >= 3
            says to_json(log)
            exit
          end
        end
      end

      program
        let c = spawn coordinator
        send c, c
        join c
      end
    HEY

    src_path = File.join(tmpdir, 'det_sched_actors.hey')
    ll_path = File.join(tmpdir, 'det_sched_actors.ll')
    bin_path = File.join(tmpdir, 'det_sched_actors')
    File.write(src_path, actor_src)

    _co, ce, cst = Open3.capture3(RUN_ENV, PIPELINE_BIN, 'compile-llvm', src_path, ll_path, chdir: WORKTREE)
    need(cst.success?, "compile-llvm failed: #{ce}")

    link_flags = if RUBY_PLATFORM.include?('darwin')
                   ['-pthread', '-framework', 'Network', '-framework', 'Security', '-framework', 'CoreFoundation']
                 else
                   ['-pthread', '-ldl', '-lm']
                 end
    _lo, le, lst = Open3.capture3('cc', '-O0', '-Wno-override-module', ll_path, rt_obj, *link_flags, '-o', bin_path)
    need(lst.success?, "cc link failed: #{le}")

    trace1 = File.join(tmpdir, 'sched_trace_1.jsonl')
    trace2 = File.join(tmpdir, 'sched_trace_2.jsonl')
    trace3 = File.join(tmpdir, 'sched_trace_3.jsonl')

    out1, err1, st1 = Open3.capture3({ 'HEY_SCHED_SEED' => '20261229', 'HEY_SCHED_TRACE' => trace1 }, bin_path)
    need(st1.success?, "seeded run 1 failed: #{err1}")
    out2, err2, st2 = Open3.capture3({ 'HEY_SCHED_SEED' => '20261229', 'HEY_SCHED_TRACE' => trace2 }, bin_path)
    need(st2.success?, "seeded run 2 failed: #{err2}")
    out3, err3, st3 = Open3.capture3({ 'HEY_SCHED_SEED' => '99999999', 'HEY_SCHED_TRACE' => trace3 }, bin_path)
    need(st3.success?, "alternate seed run failed: #{err3}")
    out_def, err_def, st_def = Open3.capture3({ 'HEY_SCHED_SEED' => nil, 'HEY_SCHED_TRACE' => nil }, bin_path)
    need(st_def.success?, "default unseeded run failed: #{err_def}")

    need(out1 == out2, "same-seed stdout diverged: #{out1.inspect} vs #{out2.inspect}")
    need(JSON.parse(out_def).sort == %w[A:15 B:150 C:1500], "unexpected unseeded actor results: #{out_def.inspect}")

    bytes1 = File.binread(trace1)
    bytes2 = File.binread(trace2)
    bytes3 = File.binread(trace3)
    need(!bytes1.empty?, 'HEY_SCHED_TRACE file is empty')
    need(bytes1 == bytes2, "HEY_SCHED_TRACE logs for identical seed 20261229 are NOT byte-identical!")

    recs1 = bytes1.lines.map { |l| JSON.parse(l) }
    recs3 = bytes3.lines.map { |l| JSON.parse(l) }
    need(recs1.length >= 20, "expected >= 20 traced actor turns, got #{recs1.length}")
    need(recs1.length == recs3.length, "expected same turn count across seeds: #{recs1.length} vs #{recs3.length}")
    recs1.each_with_index do |rec, idx|
      need(rec['seq'] == idx + 1, "non-monotonic seq at index #{idx}: #{rec.inspect}")
      need(rec['seed'] == 20261229, "unexpected seed in trace: #{rec.inspect}")
      need(rec['event'] == 'actor_turn', "unexpected event in trace: #{rec.inspect}")
      need(rec['actor_id'].is_a?(Integer) && rec['actor_id'] > 0, "invalid actor_id: #{rec.inspect}")
      need(rec['msg_count'].is_a?(Integer) && rec['msg_count'] >= 1, "invalid msg_count: #{rec.inspect}")
    end
    order1 = recs1.map { |r| r['actor_id'] }
    order3 = recs3.map { |r| r['actor_id'] }
    need(order1 != order3, "expected different seeds to yield distinct actor turn schedules, both got #{order1.inspect}")

    row[:seed] = 20261229
    row[:turns] = recs1.length
    row[:byte_identical] = (bytes1 == bytes2)
    row[:trace_sha256] = Digest::SHA256.hexdigest(bytes1)
    row[:alt_seed_distinct_order] = (order1 != order3)
  end

  # ---------------------------------------------------------------------------
  # Case 8b: Live Runtime HEY_SCHED_SEED Determinism When OS Main Thread Sends Directly (20x)
  # ---------------------------------------------------------------------------
  run_case('runtime_deterministic_sched_seed_main_thread_direct_20x', results) do |row|
    rt_obj = File.join(WORKTREE, 'build', 'hey_runtime.o')
    actors_c = File.join(WORKTREE, 'runtime', 'hey_rt_actors.c')
    if !File.file?(rt_obj) || File.mtime(rt_obj) < File.mtime(actors_c)
      _mo, me, mst = Open3.capture3('make', 'build/hey_runtime.o', chdir: WORKTREE)
      need(mst.success?, "make build/hey_runtime.o failed: #{me}")
    end
    need(File.file?(rt_obj), "missing worktree runtime object at #{rt_obj}")

    main_actor_src = <<~HEY
      actor worker(id, sink)
        state n = 0
        receive msg
        if msg == 'done'
          send sink, id + ':' + to_s(n)
          exit
        end
        set n = n + msg
      end

      actor collector
        state log = []
        state got = 0
        receive msg
        set log = push(log, msg)
        set got = got + 1
        if got >= 2
          says to_json(log)
          exit
        end
      end

      program
        let sink = spawn collector
        let a = spawn worker('A', sink)
        let b = spawn worker('B', sink)
        let i = 1
        while i <= 10
          send a, i
          send b, i * 10
          set i = i + 1
        end
        send a, 'done'
        send b, 'done'
        join sink
      end
    HEY

    src_path = File.join(tmpdir, 'det_sched_main_direct.hey')
    ll_path = File.join(tmpdir, 'det_sched_main_direct.ll')
    bin_path = File.join(tmpdir, 'det_sched_main_direct')
    File.write(src_path, main_actor_src)

    _co, ce, cst = Open3.capture3(RUN_ENV, PIPELINE_BIN, 'compile-llvm', src_path, ll_path, chdir: WORKTREE)
    need(cst.success?, "compile-llvm failed: #{ce}")

    link_flags = if RUBY_PLATFORM.include?('darwin')
                   ['-pthread', '-framework', 'Network', '-framework', 'Security', '-framework', 'CoreFoundation']
                 else
                   ['-pthread', '-ldl', '-lm']
                 end
    _lo, le, lst = Open3.capture3('cc', '-O0', '-Wno-override-module', ll_path, rt_obj, *link_flags, '-o', bin_path)
    need(lst.success?, "cc link failed: #{le}")

    outs = []
    trace_hashes = []
    20.times do |idx|
      tp = File.join(tmpdir, "main_direct_trace_#{idx}.jsonl")
      o, e, s = Open3.capture3({ 'HEY_SCHED_SEED' => '42', 'HEY_SCHED_TRACE' => tp }, bin_path)
      need(s.success?, "main-direct seeded run #{idx} failed: #{e}")
      tb = File.binread(tp)
      need(!tb.empty?, "empty trace on main-direct run #{idx}")
      outs << o
      trace_hashes << Digest::SHA256.hexdigest(tb)
    end
    need(outs.uniq.length == 1, "expected 20/20 identical stdout under HEY_SCHED_SEED=42, got #{outs.uniq.inspect}")
    need(trace_hashes.uniq.length == 1, "expected 20/20 identical trace SHA-256 under HEY_SCHED_SEED=42, got #{trace_hashes.uniq.length} distinct hashes")
    need(JSON.parse(outs.first).sort == %w[A:55 B:550], "unexpected actor totals: #{outs.first.inspect}")

    row[:runs] = 20
    row[:unique_outputs] = outs.uniq.length
    row[:unique_traces] = trace_hashes.uniq.length
    row[:trace_sha256] = trace_hashes.first
  end

  # ---------------------------------------------------------------------------
  # Case 9: --all combined run (with default --fuzz 200 + --validate-llvm) + canonical receipt
  # ---------------------------------------------------------------------------
  run_case('cli_all_combined_and_receipt', results) do |row|
    receipt_file = File.join(tmpdir, 'all_receipt.json')
    out, err, st = run_harden('--all', '--json', '--receipt', receipt_file)
    need(st.success?, "--all failed (exit #{st.exitstatus}): #{err}\n#{out}")
    doc = JSON.parse(out)
    need(doc['ok'] == true && doc['status'] == 'proved', "expected proved status on --all, got #{doc['status']}")
    need(doc['level'] == 'L4-certified' && doc['solver_trust'] == 'none', 'unexpected --all receipt level/trust')
    %w[check_certs export_lean spec_mutate diff_eval validate_llvm].each do |eng|
      need(doc.dig('engines', eng, 'ok') == true, "engine #{eng} did not pass in --all")
    end
    de = doc.dig('engines', 'diff_eval')
    need(de['fuzz_total'] == 200 && de['fuzz_passed'] == 200, "expected --all default --fuzz 200 pass, got #{de['fuzz_passed']}/#{de['fuzz_total']}")
    tv = doc.dig('engines', 'validate_llvm')
    need(tv['templates_verified'] >= 10 && tv['templates_verified'] == tv['templates_total'], "validate_llvm in --all incomplete: #{tv.inspect}")
    need(tv['neg_controls_killed'] == tv['total_neg_controls'] && tv['total_neg_controls'] >= 4, "validate_llvm neg controls failed in --all")
    need(File.file?(receipt_file), 'combined receipt file missing')
    row[:status] = doc['status']
    row[:engines] = doc['engines'].keys
    row[:default_fuzz] = "#{de['fuzz_passed']}/#{de['fuzz_total']}"
    row[:validate_llvm] = "#{tv['templates_verified']}/#{tv['templates_total']} (neg=#{tv['neg_controls_killed']}/#{tv['total_neg_controls']})"
  end

  # ---------------------------------------------------------------------------
  # Case 10: --validate-llvm (Alive2-style MIR -> LLVM IR translation validation + 4 neg controls)
  # ---------------------------------------------------------------------------
  run_case('cli_validate_llvm_alive2_qfbv_and_neg_controls', results) do |row|
    receipt_file = File.join(tmpdir, 'validate_llvm_receipt.json')
    out, err, st = run_harden('--validate-llvm', '--json', '--receipt', receipt_file)
    need(st.success?, "--validate-llvm failed (exit #{st.exitstatus}): #{err}\n#{out}")
    doc = JSON.parse(out)
    need(doc['ok'] == true && doc['status'] == 'proved', "expected proved on --validate-llvm, got #{doc.inspect}")
    tv = doc.dig('engines', 'validate_llvm')
    need(tv['ok'] == true, "validate_llvm engine failed: #{tv.inspect}")
    need(tv['logic'] == 'QF_BV', "expected QF_BV logic, got #{tv['logic']}")
    need(tv['rlimit'] == 4000000, "expected deterministic rlimit=4000000, got #{tv['rlimit']}")
    need(tv['solver_version'].to_s.include?('Z3'), "unexpected solver version: #{tv['solver_version'].inspect}")
    need(tv['parsed_llvm_functions'] >= 5 && tv['parsed_llvm_instructions'] >= 50, "expected real parsed LLVM IR, got funcs=#{tv['parsed_llvm_functions']} instrs=#{tv['parsed_llvm_instructions']}")
    need(tv['compiled_ll_sha256'].to_s.length == 64 && tv['compiled_mir_sha256'].to_s.length == 64, 'expected real compiled MIR/LL SHA-256 digests')
    need(tv['templates_verified'] == 10 && tv['templates_total'] == 10, "expected 10/10 templates verified, got #{tv['templates_verified']}/#{tv['templates_total']}")
    tv['templates'].each do |t|
      need(t['ok'] == true && t['status'] == 'proved', "template failed: #{t.inspect}")
      need(!t['llvm_ir'].to_s.empty?, "template #{t['id']} missing real parsed LLVM IR line")
    end
    need(tv['neg_controls_killed'] == 4 && tv['total_neg_controls'] == 4, "expected 4/4 neg controls killed, got #{tv['neg_controls_killed']}/#{tv['total_neg_controls']}")
    tv['negative_controls'].each do |nc|
      need(nc['killed'] == true && nc['status'] == 'falsified', "negative control #{nc['id']} was not falsified: #{nc.inspect}")
      need(nc['counterexample'].is_a?(Hash) && !nc['counterexample'].empty?, "negative control #{nc['id']} missing concrete 64-bit counterexample: #{nc.inspect}")
    end
    need(File.file?(receipt_file), 'validate_llvm receipt file missing')
    row[:solver_version] = tv['solver_version']
    row[:templates] = "#{tv['templates_verified']}/#{tv['templates_total']}"
    row[:neg_controls] = "#{tv['neg_controls_killed']}/#{tv['total_neg_controls']}"
    row[:parsed_llvm_instructions] = tv['parsed_llvm_instructions']
    row[:compiled_ll_sha256] = tv['compiled_ll_sha256']
  end

  # ---------------------------------------------------------------------------
  # Case 11: --ddc negative control rejecting two identical compilers
  # ---------------------------------------------------------------------------
  run_case('cli_ddc_rejects_identical_compilers', results) do |row|
    cc_path = File.executable?('/usr/bin/clang') ? '/usr/bin/clang' : 'cc'
    out, _err, st = run_harden('--ddc', '--cc-a', cc_path, '--cc-b', cc_path, '--json')
    need(!st.success?, "--ddc MUST reject identical compilers (#{cc_path} vs #{cc_path}), got exit 0: #{out}")
    doc = JSON.parse(out)
    ddc = doc.dig('engines', 'ddc')
    need(doc['ok'] == false && ddc['ok'] == false, "expected ok: false for identical compilers, got #{doc.inspect}")
    need(ddc['distinct_compilers'] == false, "expected distinct_compilers: false, got #{ddc.inspect}")
    need(ddc['status'] == 'rejected_identical_compilers', "expected rejected_identical_compilers, got #{ddc['status']}")
    row[:status] = ddc['status']
    row[:cc] = cc_path
  end

  # ---------------------------------------------------------------------------
  # Case 12: --ddc full Diverse Double-Compiling check across two distinct host C compilers
  # ---------------------------------------------------------------------------
  run_case('cli_ddc_diverse_double_compiling_byte_identical', results) do |row|
    receipt_file = File.join(tmpdir, 'ddc_receipt.json')
    out, err, st = run_harden('--ddc', '--json', '--receipt', receipt_file)
    need(st.success?, "--ddc failed (exit #{st.exitstatus}): #{err}\n#{out}")
    doc = JSON.parse(out)
    need(doc['ok'] == true, "expected ok: true on --ddc, got #{doc.inspect}")
    ddc = doc.dig('engines', 'ddc')
    need(ddc['ok'] == true, "ddc engine failed: #{ddc.inspect}")
    if ddc['status'] == 'skipped_single_cc'
      need(ddc['distinct_compilers'] == false, 'skipped_single_cc must set distinct_compilers: false')
      row[:status] = ddc['status']
      row[:cc_a] = ddc['cc_a']
    else
      need(ddc['status'] == 'verified', "expected status=verified, got #{ddc['status']}")
      need(ddc['distinct_compilers'] == true, 'expected distinct_compilers: true')
      need(ddc.dig('cc_a', 'version').to_s != ddc.dig('cc_b', 'version').to_s, 'CC_A and CC_B versions must differ')
      need(ddc['seed_binaries_distinct'] == true, 'expected distinct Stage-0 seed binaries from distinct C compilers')
      need(ddc['units_compared'] >= 3 && ddc['units_identical'] == ddc['units_compared'], "expected all DDC units identical: #{ddc.inspect}")
      need(ddc['byte_identical'] == true, 'expected byte_identical: true')
      ddc['units'].each do |u|
        need(u['identical'] == true && u['sha256_a'] == u['sha256_b'] && u['sha256_a'].to_s.length == 64, "unit diverged: #{u.inspect}")
        need(u['bytes_a'] > 0 && u['bytes_a'] == u['bytes_b'], "unit byte length mismatch: #{u.inspect}")
      end
      need(File.file?(receipt_file), 'ddc receipt file missing')
      row[:status] = ddc['status']
      row[:cc_a] = ddc['cc_a']
      row[:cc_b] = ddc['cc_b']
      row[:seed_sha256_a] = ddc['seed_compiler_sha256_a']
      row[:seed_sha256_b] = ddc['seed_compiler_sha256_b']
      row[:units] = ddc['units'].map { |u| { unit: u['unit'], sha256: u['sha256_a'], bytes: u['bytes_a'] } }
    end
  end
end

results.each do |r|
  if r[:passed]
    passed += 1
  else
    failed += 1
  end
end

puts "SUMMARY: passed=#{passed} failed=#{failed} total=#{results.length}"
exit(failed == 0 ? 0 : 1)
