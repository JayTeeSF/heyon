#!/usr/bin/env ruby
# frozen_string_literal: true

# Phase 1 Formal Verification negative-control & integration test suite.
# Proves RED-to-GREEN behavior for L1 blame, L2 falsification/shrinking/vacuity,
# Verify.assume ledger downgrade, spec-lock tamper detection, and L3 no-abort ratchets,
# plus live verification of the 3 stdlib sidecar contract suites.
#
# Usage: ruby test/verify_formal_phase1_test.rb

require 'fileutils'
require 'json'
require 'open3'
require 'tmpdir'

WORKTREE_ROOT = File.expand_path('..', __dir__)

def resolve_hey_root
  return ENV['HEY_ROOT'] if ENV['HEY_ROOT'] && !ENV['HEY_ROOT'].empty?
  return WORKTREE_ROOT if File.exist?(File.join(WORKTREE_ROOT, 'build', 'hey-full'))

  parent_candidate = File.expand_path('../..', WORKTREE_ROOT)
  return parent_candidate if File.exist?(File.join(parent_candidate, 'build', 'hey-full'))

  WORKTREE_ROOT
end

HEY_ROOT = resolve_hey_root
HEY_STDLIB_PATH = ENV['HEY_STDLIB_PATH'] && !ENV['HEY_STDLIB_PATH'].empty? ? ENV['HEY_STDLIB_PATH'] : File.join(WORKTREE_ROOT, 'stdlib')
HEY_RUN_FULL = ENV['HEY_RUN_FULL'] && !ENV['HEY_RUN_FULL'].empty? ? ENV['HEY_RUN_FULL'] : File.join(HEY_ROOT, 'build', 'hey-full')
HEY_PIPELINE_BIN = if ENV['HEY_PIPELINE_BIN'] && !ENV['HEY_PIPELINE_BIN'].empty?
                     ENV['HEY_PIPELINE_BIN']
                   else
                     %w[hey-selfc-pipeline-product hey-selfc-pipeline hey-selfc-pipeline-stage1]
                       .map { |name| File.join(HEY_ROOT, 'build', name) }
                       .find { |p| File.exist?(p) } || File.join(HEY_ROOT, 'build', 'hey-selfc-pipeline-product')
                   end
VERIFY_TOOL = File.join(WORKTREE_ROOT, 'tools', 'hey_verify.hey')

def need(ok, msg)
  raise "ASSERTION FAILED: #{msg}" unless ok
end

def verify_env
  {
    'HEY_ROOT' => HEY_ROOT,
    'HEY_STDLIB_PATH' => HEY_STDLIB_PATH,
    'HEYON_STDLIB_PATH' => HEY_STDLIB_PATH,
    'HEY_PIPELINE_BIN' => HEY_PIPELINE_BIN,
    'HEY_RUN_FULL' => HEY_RUN_FULL
  }
end

def run_verify(*args)
  stdout, stderr, status = Open3.capture3(verify_env, HEY_RUN_FULL, VERIFY_TOOL, *args, chdir: WORKTREE_ROOT)
  [stdout, stderr, status.exitstatus]
end

def parse_json_stdout(stdout, context)
  JSON.parse(stdout)
rescue JSON::ParserError => e
  raise "Expected valid JSON stdout for #{context}, got error #{e.message}\nSTDOUT:\n#{stdout}"
end

$tests_passed = 0

def run_case(name)
  yield
  $tests_passed += 1
  puts "PASS #{name}"
end

need(File.exist?(HEY_RUN_FULL), "missing hey-full binary at #{HEY_RUN_FULL}")
need(File.exist?(HEY_PIPELINE_BIN), "missing pipeline binary at #{HEY_PIPELINE_BIN}")
need(File.exist?(VERIFY_TOOL), "missing verify CLI at #{VERIFY_TOOL}")
need(File.exist?(File.join(HEY_STDLIB_PATH, 'Verify.hey')), "missing Verify.hey under #{HEY_STDLIB_PATH}")

# (a) L1 caller blame: bad given shape AND failing requires -> RED (exit 1, blame=caller) -> GREEN (exit 0)
run_case('(a) L1 caller blame (given shape & requires) RED->GREEN') do
  Dir.mktmpdir('hey-fv-caller-') do |dir|
    bad_shape = File.join(dir, 'caller_shape_contracts.hey')
    File.write(bad_shape, <<~HEY)
      import 'stdlib:Verify'
      program
        Verify.run_suite('neg-caller-shape', [
          Verify.contract({
            name: 'inc requires int',
            given: [Verify.t_int()],
            target: fn(a) return a[0] + 1 end,
            returns: Verify.t_int(),
            cases: [['not-an-int']]
          })
        ])
      end
    HEY

    out_h, err_h, rc_h = run_verify('contracts', bad_shape)
    need(rc_h == 1, "expected exit 1 on bad given shape, got #{rc_h}\nOUT:\n#{out_h}\nERR:\n#{err_h}")
    need(out_h.include?('blame=caller'), "expected blame=caller in human output:\n#{out_h}")

    out_j, err_j, rc_j = run_verify('contracts', bad_shape, '--json')
    need(rc_j == 1, "expected exit 1 (json) on bad given shape, got #{rc_j}\nERR:\n#{err_j}")
    rec = parse_json_stdout(out_j, 'caller shape')
    need(rec['status'] == 'failed', "expected failed status, got #{rec['status']}")
    item = rec['suites'][0]['items'][0]
    need(item['level'] == 'L1' && item['blame'] == 'caller', "expected L1 caller blame, got #{item.inspect}")
    need(item['message'].include?('given shape violation'), "unexpected message: #{item['message']}")

    bad_req = File.join(dir, 'caller_requires_contracts.hey')
    File.write(bad_req, <<~HEY)
      import 'stdlib:Verify'
      program
        Verify.run_suite('neg-caller-requires', [
          Verify.contract({
            name: 'positive_only',
            given: [Verify.t_int()],
            requires: fn(a) return a[0] > 0 end,
            target: fn(a) return a[0] * 2 end,
            returns: Verify.t_int(),
            cases: [[-5]]
          })
        ])
      end
    HEY

    out_r, err_r, rc_r = run_verify('contracts', bad_req)
    need(rc_r == 1, "expected exit 1 on failed requires, got #{rc_r}\nOUT:\n#{out_r}\nERR:\n#{err_r}")
    need(out_r.include?('blame=caller'), "expected blame=caller on failed requires:\n#{out_r}")
    need(out_r.include?('requires precondition failed'), "expected requires failure detail:\n#{out_r}")

    # GREEN control: satisfy given shape & requires
    File.write(bad_req, <<~HEY)
      import 'stdlib:Verify'
      program
        Verify.run_suite('pos-caller-requires', [
          Verify.contract({
            name: 'positive_only',
            given: [Verify.t_int()],
            requires: fn(a) return a[0] > 0 end,
            target: fn(a) return a[0] * 2 end,
            returns: Verify.t_int(),
            cases: [[5]]
          })
        ])
      end
    HEY
    out_g, err_g, rc_g = run_verify('contracts', bad_req, '--json')
    need(rc_g == 0, "expected exit 0 on green caller control, got #{rc_g}\nOUT:\n#{out_g}\nERR:\n#{err_g}")
    need(parse_json_stdout(out_g, 'green caller')['status'] == 'checked', 'expected checked status')
  end
end

# (b) L1 callee blame: broken returns shape AND broken ensures -> RED (exit 1, blame=callee) -> GREEN (exit 0)
run_case('(b) L1 callee blame (returns shape & ensures) RED->GREEN') do
  Dir.mktmpdir('hey-fv-callee-') do |dir|
    bad_ret = File.join(dir, 'callee_returns_contracts.hey')
    File.write(bad_ret, <<~HEY)
      import 'stdlib:Verify'
      program
        Verify.run_suite('neg-callee-returns', [
          Verify.contract({
            name: 'broken_return_type',
            given: [Verify.t_int()],
            target: fn(a) return 'wrong-type' end,
            returns: Verify.t_int(),
            cases: [[7]]
          })
        ])
      end
    HEY

    out_h, err_h, rc_h = run_verify('contracts', bad_ret)
    need(rc_h == 1, "expected exit 1 on bad returns shape, got #{rc_h}\nOUT:\n#{out_h}\nERR:\n#{err_h}")
    need(out_h.include?('blame=callee'), "expected blame=callee in human output:\n#{out_h}")
    need(out_h.include?('returns shape violation'), "expected returns shape violation:\n#{out_h}")

    bad_ens = File.join(dir, 'callee_ensures_contracts.hey')
    File.write(bad_ens, <<~HEY)
      import 'stdlib:Verify'
      program
        Verify.run_suite('neg-callee-ensures', [
          Verify.contract({
            name: 'broken_postcondition',
            given: [Verify.t_int()],
            target: fn(a) return a[0] + 2 end,
            returns: Verify.t_int(),
            ensures: fn(a, r) return r == a[0] + 1 end,
            cases: [[10]]
          })
        ])
      end
    HEY

    out_e, err_e, rc_e = run_verify('contracts', bad_ens, '--json')
    need(rc_e == 1, "expected exit 1 on broken ensures, got #{rc_e}\nERR:\n#{err_e}")
    rec_e = parse_json_stdout(out_e, 'callee ensures')
    item_e = rec_e['suites'][0]['items'][0]
    need(item_e['level'] == 'L1' && item_e['blame'] == 'callee', "expected L1 callee blame, got #{item_e.inspect}")
    need(item_e['message'].include?('ensures postcondition failed'), "unexpected message: #{item_e['message']}")

    # GREEN control: fix implementation
    File.write(bad_ens, <<~HEY)
      import 'stdlib:Verify'
      program
        Verify.run_suite('pos-callee-ensures', [
          Verify.contract({
            name: 'fixed_postcondition',
            given: [Verify.t_int()],
            target: fn(a) return a[0] + 1 end,
            returns: Verify.t_int(),
            ensures: fn(a, r) return r == a[0] + 1 end,
            cases: [[10]]
          })
        ])
      end
    HEY
    out_g, err_g, rc_g = run_verify('contracts', bad_ens, '--json')
    need(rc_g == 0, "expected exit 0 on green callee control, got #{rc_g}\nOUT:\n#{out_g}\nERR:\n#{err_g}")
    need(parse_json_stdout(out_g, 'green callee')['status'] == 'checked', 'expected checked status')
  end
end

# (c) L2 law falsification + deterministic seed + shrinking -> RED -> GREEN
run_case('(c) L2 law falsification, deterministic --seed, and shrinking RED->GREEN') do
  Dir.mktmpdir('hey-fv-law-') do |dir|
    broken_law = File.join(dir, 'law_shrink_contracts.hey')
    File.write(broken_law, <<~HEY)
      import 'stdlib:Verify'
      program
        Verify.run_suite('neg-law-shrink', [
          Verify.law({
            name: 'bounded_below_50',
            given: [Verify.t_int_range(0, 200)],
            expect: fn(a) return a[0] < 50 end
          })
        ])
      end
    HEY

    out1, err1, rc1 = run_verify('contracts', broken_law, '--seed', '4242', '--trials', '100', '--json')
    need(rc1 == 1, "expected exit 1 on falsified law, got #{rc1}\nERR:\n#{err1}")
    rec1 = parse_json_stdout(out1, 'law shrink run 1')
    it1 = rec1['suites'][0]['items'][0]
    need(it1['level'] == 'L2' && it1['status'] == 'failed', "expected L2 failed item: #{it1.inspect}")
    need(it1['message'].include?('--seed 4242'), "expected replayable --seed 4242 in message: #{it1['message']}")
    need(it1['shrink_steps'].to_i > 0, "expected shrink_steps > 0, got #{it1.inspect}")

    orig_val = JSON.parse(it1['original_counterexample'])[0]
    min_val = JSON.parse(it1['minimal_counterexample'])[0]
    need(orig_val >= 50 && min_val >= 50, "counterexamples must falsify x < 50: orig=#{orig_val} min=#{min_val}")
    need(min_val < orig_val, "expected shrunk minimal counterexample #{min_val} < original #{orig_val}")

    # Deterministic replay with same --seed
    out2, err2, rc2 = run_verify('contracts', broken_law, '--seed', '4242', '--trials', '100', '--json')
    need(rc2 == 1, "expected exit 1 on replay, got #{rc2}\nERR:\n#{err2}")
    it2 = parse_json_stdout(out2, 'law shrink run 2')['suites'][0]['items'][0]
    need(it2['original_counterexample'] == it1['original_counterexample'], 'seed replay must reproduce original_counterexample')
    need(it2['minimal_counterexample'] == it1['minimal_counterexample'], 'seed replay must reproduce minimal_counterexample')
    need(it2['shrink_steps'] == it1['shrink_steps'], 'seed replay must reproduce shrink_steps')

    # GREEN control: fix the law
    File.write(broken_law, <<~HEY)
      import 'stdlib:Verify'
      program
        Verify.run_suite('pos-law-fixed', [
          Verify.law({
            name: 'bounded_at_200',
            given: [Verify.t_int_range(0, 200)],
            expect: fn(a) return a[0] <= 200 end
          })
        ])
      end
    HEY
    out_g, err_g, rc_g = run_verify('contracts', broken_law, '--seed', '4242', '--trials', '100', '--json')
    need(rc_g == 0, "expected exit 0 on green law control, got #{rc_g}\nOUT:\n#{out_g}\nERR:\n#{err_g}")
    need(parse_json_stdout(out_g, 'green law')['status'] == 'checked', 'expected checked status')
  end
end

# (d) L2 vacuity error: unsatisfiable where -> RED (exit 1, vacuity_error) -> GREEN (exit 0)
run_case('(d) L2 vacuity_error on unsatisfiable where RED->GREEN') do
  Dir.mktmpdir('hey-fv-vacuity-') do |dir|
    vac_file = File.join(dir, 'vacuity_contracts.hey')
    File.write(vac_file, <<~HEY)
      import 'stdlib:Verify'
      program
        Verify.run_suite('neg-vacuity', [
          Verify.law({
            name: 'impossible_precondition',
            given: [Verify.t_int_range(0, 10)],
            where: fn(a) return a[0] > 100 end,
            expect: fn(a) return true end
          })
        ])
      end
    HEY

    out_h, err_h, rc_h = run_verify('contracts', vac_file, '--trials', '20')
    need(rc_h == 1, "expected exit 1 on vacuity, got #{rc_h}\nOUT:\n#{out_h}\nERR:\n#{err_h}")
    need(out_h.include?('vacuity_error'), "expected vacuity_error in output:\n#{out_h}")
    need(out_h.include?('blame=spec'), "expected blame=spec in output:\n#{out_h}")

    # GREEN control: satisfiable where
    File.write(vac_file, <<~HEY)
      import 'stdlib:Verify'
      program
        Verify.run_suite('pos-non-vacuous', [
          Verify.law({
            name: 'satisfiable_precondition',
            given: [Verify.t_int_range(0, 10)],
            where: fn(a) return a[0] >= 5 end,
            expect: fn(a) return a[0] >= 5 and a[0] <= 10 end
          })
        ])
      end
    HEY
    out_g, err_g, rc_g = run_verify('contracts', vac_file, '--trials', '20', '--json')
    need(rc_g == 0, "expected exit 0 on non-vacuous law, got #{rc_g}\nOUT:\n#{out_g}\nERR:\n#{err_g}")
    need(parse_json_stdout(out_g, 'non-vacuous law')['status'] == 'checked', 'expected checked status')
  end
end

# (e) Verify.assume(...) ledger: downgrades receipt status to checked_with_assumptions & records JSON entry
run_case('(e) Verify.assume ledger downgrade and JSON recording') do
  Dir.mktmpdir('hey-fv-assume-') do |dir|
    assume_file = File.join(dir, 'assume_contracts.hey')
    receipt_file = File.join(dir, 'receipt.json')
    File.write(assume_file, <<~HEY)
      import 'stdlib:Verify'
      program
        Verify.run_suite('assume-ledger', [
          Verify.assume('monotonic_clock', 'Assumes host clock is monotonic', 'verify-team', true),
          Verify.contract({
            name: 'identity_int',
            given: [Verify.t_int()],
            target: fn(a) return a[0] end,
            returns: Verify.t_int(),
            cases: [[1], [2]]
          })
        ])
      end
    HEY

    out_j, err_j, rc_j = run_verify('contracts', assume_file, '--json', '--receipt', receipt_file)
    need(rc_j == 0, "expected exit 0 for valid assumption, got #{rc_j}\nOUT:\n#{out_j}\nERR:\n#{err_j}")
    rec = parse_json_stdout(out_j, 'assume receipt')
    need(rec['status'] == 'checked_with_assumptions', "expected checked_with_assumptions, got #{rec['status']}")
    need(rec['suites'][0]['status'] == 'checked_with_assumptions', "expected suite status checked_with_assumptions")
    need(rec['assumptions'].is_a?(Array) && rec['assumptions'].length == 1, "expected 1 assumption, got #{rec['assumptions'].inspect}")
    entry = rec['assumptions'][0]
    need(entry['name'] == 'monotonic_clock', "unexpected assumption name: #{entry.inspect}")
    need(entry['reason'] == 'Assumes host clock is monotonic', "unexpected assumption reason: #{entry.inspect}")
    need(entry['owner'] == 'verify-team', "unexpected assumption owner: #{entry.inspect}")
    need(entry['runtime_ok'] == true, "expected runtime_ok=true: #{entry.inspect}")

    need(File.exist?(receipt_file), 'expected receipt JSON file to be written')
    disk_rec = JSON.parse(File.read(receipt_file))
    need(disk_rec['status'] == 'checked_with_assumptions', 'disk receipt must record checked_with_assumptions')

    # RED check: false assumption predicate fails closed
    File.write(assume_file, <<~HEY)
      import 'stdlib:Verify'
      program
        Verify.run_suite('assume-false', [
          Verify.assume('broken_axiom', 'Failing runtime predicate', 'verify-team', false)
        ])
      end
    HEY
    _, _, rc_bad = run_verify('contracts', assume_file, '--json')
    need(rc_bad == 1, "expected exit 1 on false assumption predicate, got #{rc_bad}")
  end
end

# (f) Spec lock tamper detection in isolated tempdir (never writes repo root specs/contracts.lock.json)
run_case('(f) Spec lock tamper detection (lock --write, --check, 1-byte tamper -> spec_hash mismatch)') do
  Dir.mktmpdir('hey-fv-lock-') do |dir|
    spec_file = File.join(dir, 'sample_contracts.hey')
    lock_file = File.join(dir, 'contracts.lock.json')
    original_src = <<~HEY
      import 'stdlib:Verify'
      import 'stdlib:Text'
      program
        Verify.run_suite('lock-sample', [
          Verify.contract({
            name: 'trim_basic',
            given: [Verify.t_string()],
            target: fn(a) return Text.trim(a[0]) end,
            returns: Verify.t_string(),
            cases: [['  hi  ']]
          })
        ])
      end
    HEY
    File.write(spec_file, original_src)

    out_w, err_w, rc_w = run_verify('lock', dir, '--write', '--lock', lock_file)
    need(rc_w == 0, "expected lock --write exit 0, got #{rc_w}\nOUT:\n#{out_w}\nERR:\n#{err_w}")
    need(File.exist?(lock_file), "expected lock file at #{lock_file}")
    lock_doc = JSON.parse(File.read(lock_file))
    need(lock_doc['schema'] == 'heyon-contracts-lock-v1', "unexpected lock schema: #{lock_doc['schema']}")

    out_c, err_c, rc_c = run_verify('lock', dir, '--check', '--lock', lock_file)
    need(rc_c == 0, "expected lock --check exit 0, got #{rc_c}\nOUT:\n#{out_c}\nERR:\n#{err_c}")

    out_cc, err_cc, rc_cc = run_verify('contracts', dir, '--check-lock', '--lock', lock_file)
    need(rc_cc == 0, "expected contracts --check-lock exit 0, got #{rc_cc}\nOUT:\n#{out_cc}\nERR:\n#{err_cc}")

    # Tamper 1 byte in contract file
    File.write(spec_file, original_src + ' ')

    out_t, err_t, rc_t = run_verify('lock', dir, '--check', '--lock', lock_file)
    need(rc_t == 1, "expected lock --check exit 1 after 1-byte tamper, got #{rc_t}\nOUT:\n#{out_t}\nERR:\n#{err_t}")
    need(err_t.include?('spec_hash mismatch'), "expected spec_hash mismatch in stderr:\n#{err_t}")

    out_tc, err_tc, rc_tc = run_verify('contracts', dir, '--check-lock', '--lock', lock_file)
    need(rc_tc == 1, "expected contracts --check-lock exit 1 after tamper, got #{rc_tc}\nOUT:\n#{out_tc}\nERR:\n#{err_tc}")
    need(err_tc.include?('spec_hash mismatch'), "expected spec_hash mismatch on contracts --check-lock:\n#{err_tc}")

    # GREEN restore
    File.write(spec_file, original_src)
    _, err_r, rc_r = run_verify('lock', dir, '--check', '--lock', lock_file)
    need(rc_r == 0, "expected lock --check exit 0 after restore, got #{rc_r}\nERR:\n#{err_r}")
  end
end

# (g) L3 no-abort --ratchet: --write writes TSV, --check passes, lowering budget causes exit 1 + REGRESSION
run_case('(g) L3 no-abort --ratchet write, check, and REGRESSION detection') do
  Dir.mktmpdir('hey-fv-l3-') do |dir|
    prog_file = File.join(dir, 'div_sample.hey')
    ratchet_file = File.join(dir, 'no_abort_ratchet.tsv')
    File.write(prog_file, <<~HEY)
      import 'stdlib:Env'

      fn runtime_div(a, b)
        return a / b
      end

      program
        let xs = [10, 20, 30]
        let idx = 1
        let d = len(Env.default('HEY_DIV_TEST', 'xx'))
        says runtime_div(xs[idx], d)
      end
    HEY

    out_w, err_w, rc_w = run_verify('no-abort', prog_file, '--ratchet', ratchet_file, '--write', '--json')
    need(rc_w == 0, "expected no-abort --write exit 0, got #{rc_w}\nOUT:\n#{out_w}\nERR:\n#{err_w}")
    need(File.exist?(ratchet_file), "expected ratchet TSV at #{ratchet_file}")
    l3_rec = parse_json_stdout(out_w, 'L3 no-abort write')
    need(l3_rec['level'] == 'L3', "expected L3 receipt, got #{l3_rec['level']}")
    bounds_p = l3_rec.dig('modules', 0, 'breakdown', 'bounds_proved').to_i
    need(bounds_p >= 1, "expected fixed-array PROOF_BOUNDS_SAFE bounds_proved >= 1, got #{l3_rec.inspect}")
    unproved = l3_rec['unproved'].to_i
    need(unproved >= 1, "expected at least 1 unproved site in runtime_div fixture, got #{l3_rec.inspect}")

    out_c, err_c, rc_c = run_verify('no-abort', prog_file, '--ratchet', ratchet_file, '--check')
    need(rc_c == 0, "expected no-abort --check exit 0, got #{rc_c}\nOUT:\n#{out_c}\nERR:\n#{err_c}")

    # Lower max_unproved budget in TSV by 1
    orig_tsv = File.read(ratchet_file)
    tighter_lines = orig_tsv.lines.map do |ln|
      if ln.start_with?('#') || ln.strip.empty?
        ln
      else
        cols = ln.chomp.split("\t")
        cols[1] = (cols[1].to_i - 1).to_s
        "#{cols.join("\t")}\n"
      end
    end
    File.write(ratchet_file, tighter_lines.join)

    out_reg, err_reg, rc_reg = run_verify('no-abort', prog_file, '--ratchet', ratchet_file, '--check')
    need(rc_reg == 1, "expected exit 1 on ratchet regression, got #{rc_reg}\nOUT:\n#{out_reg}\nERR:\n#{err_reg}")
    need(out_reg.include?('REGRESSION'), "expected REGRESSION in output:\n#{out_reg}")

    # GREEN restore original TSV
    File.write(ratchet_file, orig_tsv)
    out_ok, err_ok, rc_ok = run_verify('no-abort', prog_file, '--ratchet', ratchet_file, '--check')
    need(rc_ok == 0, "expected exit 0 after restoring ratchet TSV, got #{rc_ok}\nOUT:\n#{out_ok}\nERR:\n#{err_ok}")
  end
end

# (h) Integration: all 3 Phase 1 stdlib sidecar contract suites pass cleanly
run_case('(h) Integration: 3 stdlib sidecar contract suites pass cleanly') do
  suites = %w[
    specs/contracts/text_collections_contracts.hey
    specs/contracts/crypto_path_contracts.hey
    specs/contracts/packages_contracts.hey
  ]
  out, err, rc = run_verify('contracts', *suites, '--json')
  need(rc == 0, "expected exit 0 for 3 stdlib contract suites, got #{rc}\nOUT:\n#{out}\nERR:\n#{err}")
  rec = parse_json_stdout(out, 'stdlib sidecar suites')
  need(rec['status'] == 'checked', "expected status=checked, got #{rec['status']}")
  need(rec['files_count'] == 3, "expected 3 files, got #{rec['files_count']}")
  need(rec['failed'] == 0, "expected 0 failures, got #{rec['failed']}")
  need(rec['assumptions'].empty?, "expected 0 assumptions, got #{rec['assumptions'].inspect}")
  need(rec['passed'] >= 30, "expected >=30 total checks across 3 suites, got #{rec['passed']}")
end

puts "ALL #{$tests_passed} PHASE 1 FORMAL VERIFICATION TESTS PASSED"
