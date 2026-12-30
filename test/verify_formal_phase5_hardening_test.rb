# Phase 5 Formal Verification Assurance Hardening integration & negative-control test suite:
#   1. Small zero-dependency self-hosted Proof Certificate Checker (`stdlib/HeyCertCheck.hey`, < 350 LOC, solver_trust: 'none')
#   2. Lean 4 L5 Escape-Hatch Exporter (`stdlib/HeyLeanExport.hey`, zero sorry / zero custom axiom + SHA-256 manifest)
#   3. MutDafny-style Spec Mutation Testing & IronSpec-style Spec Sanity Checks (`--spec-mutate`)
#   4. Pure-Core Reference Evaluator Differential Oracle vs Compiled Native Heyon (`--diff-eval`, 60+ cases)
#   5. External negative controls (tampered Farkas certs, forged interval matrices, weak-spec surviving mutants)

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

RUN_ENV = {
  'HEY_ROOT' => HEY_ROOT,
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
  # Case 7: --all combined run + canonical receipt
  # ---------------------------------------------------------------------------
  run_case('cli_all_combined_and_receipt', results) do |row|
    receipt_file = File.join(tmpdir, 'all_receipt.json')
    out, err, st = run_harden('--all', '--json', '--receipt', receipt_file)
    need(st.success?, "--all failed (exit #{st.exitstatus}): #{err}\n#{out}")
    doc = JSON.parse(out)
    need(doc['ok'] == true && doc['status'] == 'proved', "expected proved status on --all, got #{doc['status']}")
    need(doc['level'] == 'L4-certified' && doc['solver_trust'] == 'none', 'unexpected --all receipt level/trust')
    %w[check_certs export_lean spec_mutate diff_eval].each do |eng|
      need(doc.dig('engines', eng, 'ok') == true, "engine #{eng} did not pass in --all")
    end
    need(File.file?(receipt_file), 'combined receipt file missing')
    row[:status] = doc['status']
    row[:engines] = doc['engines'].keys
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
