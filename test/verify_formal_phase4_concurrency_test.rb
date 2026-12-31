#!/usr/bin/env ruby
require 'minitest/autorun'
require 'open3'
require 'json'
require 'tmpdir'
require 'fileutils'

class VerifyFormalPhase4ConcurrencyTest < Minitest::Test
  WORKTREE = File.expand_path('..', __dir__)
  DEFAULT_HEY_ROOT =
    if File.file?(File.join(WORKTREE, 'build/hey-full'))
      WORKTREE
    elsif File.file?(File.join(File.expand_path('../..', WORKTREE), 'build/hey-full'))
      File.expand_path('../..', WORKTREE)
    elsif File.file?(File.expand_path('~/.heyon/libexec/hey/hey-full'))
      File.expand_path('~/.heyon')
    else
      WORKTREE
    end

  HEY_ROOT = ENV.fetch('HEY_ROOT', DEFAULT_HEY_ROOT)
  HEY_STDLIB_PATH = ENV.fetch('HEY_STDLIB_PATH', File.join(WORKTREE, 'stdlib'))
  DEFAULT_PIPELINE_BIN = [
    File.join(HEY_ROOT, 'build/hey-selfc-pipeline-product'),
    File.expand_path('~/.heyon/libexec/hey/hey-selfc-pipeline')
  ].find { |p| File.file?(p) } || File.join(HEY_ROOT, 'build/hey-selfc-pipeline-product')
  DEFAULT_RUN_FULL = [
    File.join(HEY_ROOT, 'build/hey-full'),
    File.expand_path('~/.heyon/libexec/hey/hey-full')
  ].find { |p| File.file?(p) } || File.join(HEY_ROOT, 'build/hey-full')
  HEY_PIPELINE_BIN = ENV.fetch('HEY_PIPELINE_BIN', DEFAULT_PIPELINE_BIN)
  HEY_RUN_FULL = ENV.fetch('HEY_RUN_FULL', DEFAULT_RUN_FULL)
  TOOL_PATH = File.join(WORKTREE, 'tools/hey_protocol_check.hey')

  REQUIRED_PROPERTIES = %w[
    idempotent_retry_single_effect
    no_lost_receipt
    dead_letter_terminal
    supervision_preserves_invariant
  ].freeze

  REQUIRED_FAULTS = %w[
    delay
    reorder
    duplicate_delivery
    worker_crash
    retry
    clock_advance
  ].freeze

  def run_protocol_check(*cli_args)
    env = {
      'HEY_ROOT' => HEY_ROOT,
      'HEY_STDLIB_PATH' => HEY_STDLIB_PATH,
      'HEY_PIPELINE_BIN' => HEY_PIPELINE_BIN,
      'HEY_RUN_FULL' => HEY_RUN_FULL
    }
    Open3.capture3(env, HEY_RUN_FULL, TOOL_PATH, *cli_args, chdir: WORKTREE)
  end

  def test_jobs_bounded_model_check_and_receipt
    Dir.mktmpdir('hey-l4-mc-') do |dir|
      receipt_file = File.join(dir, 'l4_jobs_receipt.json')
      stdout, stderr, status = run_protocol_check('--jobs', '--json', '--receipt', receipt_file)
      assert_equal 0, status.exitstatus, "expected exit 0, stderr=#{stderr}\nstdout=#{stdout}"

      doc = JSON.parse(stdout)
      assert_equal 'heyon-verify-receipt-v1', doc['schema']
      assert_equal 'L4-concurrency', doc['level']
      assert_equal 'checked_bounded', doc['status']
      assert_equal REQUIRED_PROPERTIES, doc['properties']

      mc = doc.fetch('model_check')
      assert_equal 'checked_bounded', mc['status']
      assert_equal true, mc['exhausted'], 'bounded Jobs state space should be exhaustively checked'
      assert_operator mc['states_explored'], :>=, 100
      assert_operator mc['transitions_explored'], :>=, 200
      assert_operator mc['max_depth_reached'], :>=, 6
      assert_operator mc['terminal_states_reached'], :>, 0
      REQUIRED_PROPERTIES.each do |prop|
        assert_includes mc['invariants_checked'], prop
      end

      assert File.file?(receipt_file), 'receipt file should be written'
      file_doc = JSON.parse(File.read(receipt_file))
      assert_equal doc['schema'], file_doc['schema']
      assert_equal doc['level'], file_doc['level']
      assert_equal doc['model_check']['states_explored'], file_doc['model_check']['states_explored']
    end
  end

  def test_seeded_simulation_fault_injection_and_identical_replay
    out1, err1, st1 = run_protocol_check('--simulate', '--seed', '20261229', '--steps', '200', '--json')
    assert_equal 0, st1.exitstatus, "run 1 failed: #{err1}\n#{out1}"

    out2, err2, st2 = run_protocol_check('--simulate', '--seed', '20261229', '--steps', '200', '--json')
    assert_equal 0, st2.exitstatus, "run 2 failed: #{err2}\n#{out2}"

    d1 = JSON.parse(out1)
    d2 = JSON.parse(out2)

    assert_equal 'heyon-verify-receipt-v1', d1['schema']
    assert_equal 'L4-concurrency', d1['level']
    assert_equal 'passed', d1['status']

    sim1 = d1.fetch('simulation')
    sim2 = d2.fetch('simulation')
    assert_equal 'passed', sim1['status']
    assert_equal 20261229, sim1['seed']
    assert_equal 200, sim1['steps_executed']

    # Bit-identical deterministic replay across independent runs with the same seed
    assert_match(/\A[0-9a-f]{64}\z/, sim1['trace_sha256'])
    assert_equal sim1['trace_sha256'], sim2['trace_sha256'], 'identical seed must produce identical trace hash'
    assert_equal sim1['trace'], sim2['trace'], 'identical seed must produce identical trace'
    assert_equal sim1['faults_injected'], sim2['faults_injected']

    # All 6 fault categories genuinely exercised
    faults = sim1.fetch('faults_injected')
    REQUIRED_FAULTS.each do |kind|
      assert_operator faults.fetch(kind, 0), :>, 0, "expected fault #{kind} to be injected; got #{faults.inspect}"
    end

    # Simulated trace passes protocol trace validation
    tv = d1.fetch('trace_validation')
    assert_equal true, tv['valid']
    assert_equal 'valid', tv['status']
    assert_equal 200, tv['steps_validated']
    assert_equal sim1['trace_sha256'], tv['trace_sha256']

    # Different seed produces a different valid trace
    out3, err3, st3 = run_protocol_check('--simulate', '--seed', '999991', '--steps', '200', '--json')
    assert_equal 0, st3.exitstatus, "different-seed run failed: #{err3}\n#{out3}"
    d3 = JSON.parse(out3)
    assert_equal 'passed', d3['simulation']['status']
    refute_equal sim1['trace_sha256'], d3['simulation']['trace_sha256'], 'distinct seeds should diverge'
  end

  def test_validate_trace_accepts_valid_trace_and_rejects_tampered_traces
    Dir.mktmpdir('hey-l4-trace-') do |dir|
      good_trace_file = File.join(dir, 'good_trace.json')
      out_s, err_s, st_s = run_protocol_check(
        '--simulate', '--seed', '20261229', '--steps', '200',
        '--save-trace', good_trace_file, '--json'
      )
      assert_equal 0, st_s.exitstatus, "simulate failed: #{err_s}\n#{out_s}"
      assert File.file?(good_trace_file)

      # 1. Valid trace passes --validate-trace
      out_v, err_v, st_v = run_protocol_check('--validate-trace', good_trace_file, '--json')
      assert_equal 0, st_v.exitstatus, "validate good trace failed: #{err_v}\n#{out_v}"
      dv = JSON.parse(out_v)
      assert_equal true, dv.dig('trace_validation', 'valid')
      assert_equal 200, dv.dig('trace_validation', 'steps_validated')

      # 2. Tampered trace illegally resurrecting a dead_letter job MUST be rejected
      trace = JSON.parse(File.read(good_trace_file))
      dl_idx = trace.index { |entry| entry.dig('state', 'status') == 'dead_letter' }
      refute_nil dl_idx, 'simulated trace should reach dead_letter at least once'
      tampered_dl = trace[0..dl_idx].map { |e| Marshal.load(Marshal.dump(e)) }
      resurrected = Marshal.load(Marshal.dump(tampered_dl.last['state']))
      resurrected['status'] = 'queued'
      resurrected['queue'] = ['retry']
      tampered_dl << { 'action' => 'enqueue', 'state' => resurrected }

      tampered_dl_file = File.join(dir, 'tampered_dead_letter.json')
      File.write(tampered_dl_file, JSON.generate(tampered_dl))

      out_bad, _err_bad, st_bad = run_protocol_check('--validate-trace', tampered_dl_file, '--json')
      assert_equal 1, st_bad.exitstatus, 'tampered dead_letter resurrection trace must fail closed'
      dbad = JSON.parse(out_bad)
      assert_equal 'failed', dbad['status']
      assert_equal false, dbad.dig('trace_validation', 'valid')
      assert_equal 'invalid', dbad.dig('trace_validation', 'status')
      assert_equal 'dead_letter_terminal', dbad.dig('trace_validation', 'violated_invariant')
      assert_includes dbad.dig('trace_validation', 'reason'), 'illegal_transition'
    end
  end

  def test_negative_control_falsifies_broken_protocol_replays_and_rejects_tampering
    Dir.mktmpdir('hey-l4-nc-') do |dir|
      receipt_file = File.join(dir, 'nc_receipt.json')
      stdout, stderr, status = run_protocol_check(
        '--negative-control', '--seed', '20261229', '--json', '--receipt', receipt_file
      )
      assert_equal 0, status.exitstatus, "negative control failed: #{stderr}\n#{stdout}"

      doc = JSON.parse(stdout)
      assert_equal 'heyon-verify-receipt-v1', doc['schema']
      assert_equal 'L4-concurrency', doc['level']
      assert_equal 'passed', doc['status']

      nc = doc.fetch('negative_control')
      assert_equal true, nc['all_detected']
      assert_equal 'passed', nc['status']

      # 1. Model checker finds shortest counterexample violating idempotent_retry_single_effect
      mc_b = nc.fetch('broken_model_check')
      assert_equal true, mc_b['detected']
      assert_equal 'falsified', mc_b['status']
      assert_equal 'idempotent_retry_single_effect', mc_b['violated_invariant']
      assert_operator mc_b['counterexample_depth'], :>, 0
      assert_operator mc_b['counterexample_depth'], :<=, 6
      assert_equal 2, mc_b['trace'].last.dig('state', 'applied_count')

      # 2. Seeded fault-injection simulator reproduces failing trace identically from seed
      sim_b = nc.fetch('broken_simulation_replay')
      assert_equal true, sim_b['detected']
      assert_equal 'falsified', sim_b['status']
      assert_equal 'idempotent_retry_single_effect', sim_b['violated_invariant']
      assert_equal true, sim_b['replay_identical']
      assert_match(/\A[0-9a-f]{64}\z/, sim_b['trace_sha256'])

      # 3. Trace validator rejects tampered dead_letter resurrection trace
      tv_b = nc.fetch('tampered_trace_rejection')
      assert_equal true, tv_b['detected']
      assert_equal false, tv_b['valid']
      assert_equal 'invalid', tv_b['status']
      assert_equal 'dead_letter_terminal', tv_b['violated_invariant']

      # 4. Two-resource inverted lock-order protocol falsifies no_deadlock with minimal witness length 2
      lo_b = nc.fetch('broken_lock_order_deadlock')
      assert_equal true, lo_b['detected']
      assert_equal 'falsified', lo_b['status']
      assert_equal 'no_deadlock', lo_b['violated_invariant']
      assert_equal 2, lo_b['counterexample_depth']
      assert_equal 2, lo_b['trace'].length - 1
      assert_equal %w[INIT w1_acquire_a w2_acquire_b], lo_b['trace'].map { |e| e['action'] }
      assert_match(/\A[0-9a-f]{64}\z/, lo_b['trace_sha256'])

      assert File.file?(receipt_file)
    end
  end

  def test_lock_order_exhaustive_deadlock_free_model_check
    Dir.mktmpdir('hey-l4-lock-order-') do |dir|
      receipt_file = File.join(dir, 'l4_lock_order_receipt.json')
      stdout, stderr, status = run_protocol_check('--lock-order', '--json', '--receipt', receipt_file)
      assert_equal 0, status.exitstatus, "lock-order model check failed: #{stderr}\n#{stdout}"

      doc = JSON.parse(stdout)
      assert_equal 'heyon-verify-receipt-v1', doc['schema']
      assert_equal 'L4-concurrency', doc['level']
      assert_equal 'checked_bounded', doc['status']
      assert_equal 'two-resource-lock-order-v1', doc['protocol']
      assert_equal %w[mutual_exclusion no_deadlock], doc['properties']

      lo = doc.fetch('lock_order')
      assert_equal 'checked_bounded', lo['status']
      assert_equal true, lo['exhaustive'], 'two-resource lock-order state space must be exhaustively explored'
      assert_equal true, lo['exhausted']
      assert_equal 0, lo['deadlocks']
      assert_operator lo['states_explored'], :>=, 10
      assert_operator lo['transitions_explored'], :>=, 10
      assert_operator lo['terminal_states_reached'], :>, 0
      assert_includes lo['invariants_checked'], 'mutual_exclusion'
      assert_includes lo['invariants_checked'], 'no_deadlock'

      assert File.file?(receipt_file), 'lock-order receipt file should be written'
      file_doc = JSON.parse(File.read(receipt_file))
      assert_equal doc['lock_order']['states_explored'], file_doc['lock_order']['states_explored']

      # Human-readable summary
      out_h, err_h, st_h = run_protocol_check('--lock-order')
      assert_equal 0, st_h.exitstatus, "lock-order human output failed: #{err_h}\n#{out_h}"
      assert_includes out_h, 'heyon verify protocol (L4-concurrency): checked_bounded'
      assert_includes out_h, 'LOCK ORDER: checked_bounded (exhaustive=true, deadlocks=0'
    end
  end

  def test_combined_jobs_and_simulate_human_output
    stdout, stderr, status = run_protocol_check('--jobs', '--simulate')
    assert_equal 0, status.exitstatus, "combined run failed: #{stderr}\n#{stdout}"
    assert_includes stdout, 'heyon verify protocol (L4-concurrency): checked_bounded'
    assert_includes stdout, 'MODEL CHECK: checked_bounded'
    assert_includes stdout, 'SIMULATE: passed'
    assert_includes stdout, 'TRACE VALIDATE: valid'
  end
end
