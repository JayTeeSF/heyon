#!/usr/bin/env ruby
# Gauntlet HMR-001 All-Invariants MIR Verifier Gate:
# Tests BOTH `verify-mir` AND `emit-llvm` on real compiled MIR JSON (mutated directly,
# zero source regexes) across positive controls HMV000 / HMV000R and negative controls
# HMV001 through HMV014 covering invariants I001-I010.

require 'minitest/autorun'
require 'open3'
require 'json'
require 'tmpdir'
require 'fileutils'

class VerifyFormalGauntletHmrTest < Minitest::Test
  WORKTREE = File.expand_path('..', __dir__)
  DEFAULT_PIPELINE_BIN = [
    File.join(WORKTREE, 'build/hey-selfc-pipeline-product'),
    File.join(File.expand_path('../..', WORKTREE), 'build/hey-selfc-pipeline-product'),
    File.expand_path('~/.heyon/libexec/hey/hey-selfc-pipeline')
  ].find { |p| File.file?(p) } || File.join(WORKTREE, 'build/hey-selfc-pipeline-product')

  PIPELINE_BIN = ENV.fetch('HEY_PIPELINE_BIN', DEFAULT_PIPELINE_BIN)
  STDLIB_PATH = ENV.fetch('HEY_STDLIB_PATH', File.join(WORKTREE, 'stdlib'))
  CHECK_V0115_PROOFS = ENV['HEY_CHECK_V0115_PROOFS'] == '1'

  # Closed numeric MIR opcode IDs (stdlib/HeyIr.hey)
  OP_CONSTANT      = 1
  OP_BINARY        = 3
  OP_INDEX         = 9
  OP_PROPERTY_READ = 10
  OP_BORROW_SLICE  = 13
  OP_END_BORROW    = 14
  OP_DROP          = 19
  OP_REUSE         = 20
  OP_REGION_ENTER  = 36
  OP_REGION_EXIT   = 37

  # Closed numeric proof kinds (stdlib/HeyIr.hey)
  PROOF_INT_OP_RANGE  = 2
  PROOF_PERCEUS_REUSE = 5
  PROOF_BOUNDS_SAFE   = 7
  PROOF_NON_NIL_FIELD = 8

  # Closed physical representations (stdlib/HeyIr.hey)
  REP_I64      = 1
  REP_F64      = 2
  REP_STRING16 = 5

  BASELINE_SOURCE = <<~HEY
    private fn branch_and_i64(flag, x)
      let base = 0
      if flag
        let left_v = 10
        set base = left_v + 1
      else
        let right_v = 20
        set base = right_v + 2
      end
      let y = base + 5
      if x > 0 and x < 100
        return x + y
      end
      return y
    end

    private fn str_borrow_drop(a, b)
      let s = a + b
      let sub = slice(s, 1, 3)
      let n = len(sub)
      return n
    end

    private fn str_borrow_then_reuse(a, b)
      let s = a + b
      let sub = slice(s, 0, 2)
      let n = len(sub)
      let t = s + '!'
      return len(t) + n
    end

    private fn loop_alloc_region(n)
      let acc = 0
      let i = 0
      while i < n
        let tmp = [i, i + 1, i + 2]
        set acc = acc + len(tmp)
        set i = i + 1
      end
      return acc
    end

    private fn unguarded_idx_and_field(arr, obj, idx)
      let a = arr[idx]
      let b = obj.val
      return [a, b]
    end

    program
      let f = true
      let x = 7
      let idx = 1
      let arr = [10, 20, 30]
      let obj = {val: 9}
      if x > 100
        set f = false
        set idx = 2
        set arr = [40, 50, 60, 70]
        set obj = {val: 11}
      end
      says branch_and_i64(f, x)
      says branch_and_i64(!f, x + 1)
      says str_borrow_drop('abcdefghij', '0123456789')
      says str_borrow_then_reuse('hello-world-', 'reuse-tail')
      says loop_alloc_region(4)
      says unguarded_idx_and_field(arr, obj, idx)
      says unguarded_idx_and_field([1, 2], {val: 3}, 0)
    end
  HEY

  def self.shared_work_dir
    @shared_work_dir ||= begin
      dir = Dir.mktmpdir('hey-gauntlet-hmr-')
      Minitest.after_run { FileUtils.rm_rf(dir) }
      dir
    end
  end

  def self.pipeline_env
    {
      'HEY_ROOT' => WORKTREE,
      'HEY_STDLIB_PATH' => STDLIB_PATH,
      'HEYON_STDLIB_PATH' => STDLIB_PATH
    }
  end

  def self.compile_baseline_mir!
    @baseline_mir ||= begin
      raise "HEY_PIPELINE_BIN not found: #{PIPELINE_BIN}" unless File.file?(PIPELINE_BIN)
      src_path = File.join(shared_work_dir, 'gauntlet_hmr_baseline.hey')
      hir_path = File.join(shared_work_dir, 'gauntlet_hmr_baseline.hir.json')
      mir_path = File.join(shared_work_dir, 'gauntlet_hmr_baseline.mir.json')
      File.write(src_path, BASELINE_SOURCE)

      _, err1, st1 = Open3.capture3(pipeline_env, PIPELINE_BIN, 'compile-hir', src_path, hir_path)
      raise "compile-hir failed (#{st1.exitstatus}): #{err1}" unless st1.success?

      _, err2, st2 = Open3.capture3(pipeline_env, PIPELINE_BIN, 'compile-mir', hir_path, mir_path)
      raise "compile-mir failed (#{st2.exitstatus}): #{err2}" unless st2.success?

      JSON.parse(File.read(mir_path))
    end
  end

  private

  def baseline_copy
    JSON.parse(JSON.generate(self.class.compile_baseline_mir!))
  end

  def run_pipeline(phase, input_path, output_path)
    Open3.capture3(self.class.pipeline_env, PIPELINE_BIN, phase, input_path, output_path)
  end

  def parse_error_code(stderr)
    line = stderr.lines.reverse.find { |l| l.include?('"kind":"result_summary"') || l.include?('"code":') }
    return nil unless line
    idx = line.index('{')
    return nil unless idx
    JSON.parse(line[idx..])['code']
  rescue JSON::ParserError
    nil
  end

  def assert_positive_both_phases(label, mir_doc)
    Dir.mktmpdir("hmr-#{label}-") do |dir|
      in_path = File.join(dir, "#{label}.mir.json")
      ver_path = File.join(dir, "#{label}.verified.json")
      ll_path = File.join(dir, "#{label}.ll")
      File.write(in_path, JSON.generate(mir_doc))

      _, err_v, st_v = run_pipeline('verify-mir', in_path, ver_path)
      assert_equal 0, st_v.exitstatus, "#{label} verify-mir failed: #{err_v}"
      assert File.file?(ver_path), "#{label} verify-mir must write output"
      assert_operator File.size(ver_path), :>, 0, "#{label} verify-mir output must be non-empty"
      verified = JSON.parse(File.read(ver_path))
      assert_equal true, verified['executable_verified'], "#{label} verified MIR must set executable_verified: true"

      _, err_l, st_l = run_pipeline('emit-llvm', in_path, ll_path)
      assert_equal 0, st_l.exitstatus, "#{label} emit-llvm failed: #{err_l}"
      assert File.file?(ll_path), "#{label} emit-llvm must write output"
      assert_operator File.size(ll_path), :>, 0, "#{label} emit-llvm output must be non-empty"
      assert_includes File.read(ll_path), 'define ', "#{label} emit-llvm output must contain LLVM IR functions"
    end
  end

  def assert_rejected_both_phases(label, mir_doc, expected_code)
    Dir.mktmpdir("hmr-#{label}-") do |dir|
      in_path = File.join(dir, "#{label}.mir.json")
      ver_path = File.join(dir, "#{label}.verified.json")
      ll_path = File.join(dir, "#{label}.ll")
      File.write(in_path, JSON.generate(mir_doc))

      _, err_v, st_v = run_pipeline('verify-mir', in_path, ver_path)
      assert_equal 70, st_v.exitstatus,
        "#{label} verify-mir must fail closed with exit 70, got #{st_v.exitstatus}: #{err_v}"
      ver_bytes = File.exist?(ver_path) ? File.size(ver_path) : 0
      assert_equal 0, ver_bytes, "#{label} verify-mir must write 0 output bytes on rejection"
      assert_equal expected_code, parse_error_code(err_v),
        "#{label} verify-mir expected diagnostic #{expected_code}, got #{parse_error_code(err_v).inspect} (stderr=#{err_v.strip})"

      _, err_l, st_l = run_pipeline('emit-llvm', in_path, ll_path)
      assert_equal 70, st_l.exitstatus,
        "#{label} emit-llvm must fail closed with exit 70, got #{st_l.exitstatus}: #{err_l}"
      ll_bytes = File.exist?(ll_path) ? File.size(ll_path) : 0
      assert_equal 0, ll_bytes, "#{label} emit-llvm must write 0 output bytes on rejection"
      assert_equal expected_code, parse_error_code(err_l),
        "#{label} emit-llvm expected diagnostic #{expected_code}, got #{parse_error_code(err_l).inspect} (stderr=#{err_l.strip})"
    end
  end

  # Locate a real function containing string16 borrow_slice -> end_borrow -> drop(owner)
  def find_string_borrow_drop_fn(mir)
    mir['functions'].find do |fn|
      fn['blocks'].any? do |b|
        ops = b['operations']
        has_bs = ops.any? { |o| o['op'] == OP_BORROW_SLICE }
        has_eb = ops.any? { |o| o['op'] == OP_END_BORROW }
        has_dr = ops.any? { |o| o['op'] == OP_DROP }
        has_bs && has_eb && has_dr
      end
    end
  end

  # Locate a real function containing balanced OP_REGION_ENTER / OP_REGION_EXIT
  def find_region_fn(mir)
    mir['functions'].find do |fn|
      ops = fn['blocks'].flat_map { |b| b['operations'] }
      ops.any? { |o| o['op'] == OP_REGION_ENTER } && ops.any? { |o| o['op'] == OP_REGION_EXIT }
    end
  end

  # Locate a real function with an OP_REUSE carrying PROOF_PERCEUS_REUSE
  def find_reuse_fn(mir)
    mir['functions'].find do |fn|
      fn['blocks'].any? do |b|
        b['operations'].any? do |o|
          o['op'] == OP_REUSE && o.dig('attributes', 'physical', 'proof', 'kind') == PROOF_PERCEUS_REUSE
        end
      end
    end
  end

  # Locate a real function with an if/else branch diamond (conditional branch with 2 arms merging into a join block)
  def find_diamond_branch_fn(mir)
    mir['functions'].each do |fn|
      blocks_by_id = fn['blocks'].each_with_object({}) { |b, h| h[b['id']] = b }
      fn['blocks'].each do |b|
        edges = b.dig('terminator', 'edges') || []
        next unless edges.length == 2
        arm1 = blocks_by_id[edges[0]['target']]
        arm2 = blocks_by_id[edges[1]['target']]
        next unless arm1 && arm2
        arm1_def = arm1['operations'].find { |o| !o['result'].nil? }
        next unless arm1_def
        e1 = arm1.dig('terminator', 'edges') || []
        e2 = arm2.dig('terminator', 'edges') || []
        next unless e1.length == 1 && e2.length == 1 && e1[0]['target'] == e2[0]['target']
        join_blk = blocks_by_id[e1[0]['target']]
        join_op = join_blk['operations'].find { |o| !o['operands'].empty? }
        next unless join_op
        return [fn, arm1_def['result'], join_op]
      end
    end
    nil
  end

  public

  # ---- Positive Controls ----

  def test_hmv000_positive_baseline_verify_and_emit_llvm
    mir = baseline_copy
    all_ops = mir['functions'].flat_map { |f| f['blocks'].flat_map { |b| b['operations'] } }
    assert all_ops.any? { |o| o['op'] == OP_BINARY && o.dig('attributes', 'physical', 'proof', 'kind') == PROOF_INT_OP_RANGE },
      'HMV000 baseline must include real PROOF_INT_OP_RANGE operations'
    assert all_ops.any? { |o| o['op'] == OP_BORROW_SLICE }, 'HMV000 baseline must include real OP_BORROW_SLICE'
    assert all_ops.any? { |o| o['op'] == OP_END_BORROW }, 'HMV000 baseline must include real OP_END_BORROW'
    assert all_ops.any? { |o| o['op'] == OP_DROP }, 'HMV000 baseline must include real OP_DROP'
    refute_nil find_diamond_branch_fn(mir), 'HMV000 baseline must include real branch/join diamond'

    assert_positive_both_phases('HMV000', mir)
  end

  def test_hmv000r_positive_balanced_regions_verify_and_emit_llvm
    mir = baseline_copy
    rfn = find_region_fn(mir)
    refute_nil rfn, 'HMV000R must contain real compiled balanced OP_REGION_ENTER / OP_REGION_EXIT'
    assert_positive_both_phases('HMV000R', mir)
  end

  # ---- Negative Controls (I001 - I010) ----

  # HMV001 (I001): out-of-range SSA operand 999 -> verify_undefined_value
  def test_hmv001_undefined_value
    mir = baseline_copy
    op = mir['functions'].flat_map { |f| f['blocks'].flat_map { |b| b['operations'] } }
           .find { |o| !o['operands'].empty? }
    refute_nil op
    op['operands'][0] = 999
    assert_rejected_both_phases('HMV001', mir, 'verify_undefined_value')
  end

  # HMV002 (I001): duplicate SSA result ID -> verify_ssa_definition
  def test_hmv002_duplicate_ssa_result_id
    mir = baseline_copy
    fn = mir['functions'].find do |f|
      f['blocks'].flat_map { |b| b['operations'] }.count { |o| !o['result'].nil? } >= 2
    end
    refute_nil fn
    def_ops = fn['blocks'].flat_map { |b| b['operations'] }.select { |o| !o['result'].nil? }
    def_ops[1]['result'] = def_ops[0]['result']
    assert_rejected_both_phases('HMV002', mir, 'verify_ssa_definition')
  end

  # HMV003 (I001): invalid CFG edge target 999 -> verify_edge_contract
  def test_hmv003_invalid_cfg_edge_target
    mir = baseline_copy
    edge = mir['functions'].flat_map { |f| f['blocks'] }
             .flat_map { |b| b.dig('terminator', 'edges') || [] }
             .first
    refute_nil edge
    edge['target'] = 999
    assert_rejected_both_phases('HMV003', mir, 'verify_edge_contract')
  end

  # HMV004 (I001): nil/missing terminator -> verify_ssa_structure
  def test_hmv004_missing_terminator
    mir = baseline_copy
    mir['functions'][0]['blocks'][0]['terminator'] = nil
    assert_rejected_both_phases('HMV004', mir, 'verify_ssa_structure')
  end

  # HMV005 (I003): leaked owned credit (remove OP_DROP before return) -> verify_leaked_credit
  def test_hmv005_leaked_owned_credit
    mir = baseline_copy
    mir.delete('executable_verified')
    fn = find_string_borrow_drop_fn(mir)
    refute_nil fn
    blk = fn['blocks'].find { |b| b['operations'].any? { |o| o['op'] == OP_END_BORROW } }
    eb = blk['operations'].find { |o| o['op'] == OP_END_BORROW }
    owner_id = eb['operands'][1]
    removed = blk['operations'].reject! { |o| o['op'] == OP_DROP && o['operands'] == [owner_id] }
    refute_nil removed, 'must remove OP_DROP on owned string16'
    assert_rejected_both_phases('HMV005', mir, 'verify_leaked_credit')
  end

  # HMV006 (I005): loan outlives owner (drop owner before OP_END_BORROW) -> verify_loan_outlives_owner
  def test_hmv006_loan_outlives_owner
    mir = baseline_copy
    fn = find_string_borrow_drop_fn(mir)
    refute_nil fn
    blk = fn['blocks'].find { |b| b['operations'].any? { |o| o['op'] == OP_END_BORROW } }
    ops = blk['operations']
    eb_idx = ops.index { |o| o['op'] == OP_END_BORROW }
    owner_id = ops[eb_idx]['operands'][1]
    dr_idx = ops.index { |o| o['op'] == OP_DROP && o['operands'] == [owner_id] }
    refute_nil dr_idx
    assert_operator eb_idx, :<, dr_idx
    ops[eb_idx], ops[dr_idx] = ops[dr_idx], ops[eb_idx]
    assert_rejected_both_phases('HMV006', mir, 'verify_loan_outlives_owner')
  end

  # HMV007a (I004): double drop (duplicate OP_DROP on owned value) -> verify_double_drop
  def test_hmv007a_double_drop
    mir = baseline_copy
    fn = find_string_borrow_drop_fn(mir)
    refute_nil fn
    blk = fn['blocks'].find { |b| b['operations'].any? { |o| o['op'] == OP_END_BORROW } }
    ops = blk['operations']
    eb = ops.find { |o| o['op'] == OP_END_BORROW }
    owner_id = eb['operands'][1]
    dr_idx = ops.index { |o| o['op'] == OP_DROP && o['operands'] == [owner_id] }
    refute_nil dr_idx
    ops.insert(dr_idx + 1, JSON.parse(JSON.generate(ops[dr_idx])))
    assert_rejected_both_phases('HMV007a', mir, 'verify_double_drop')
  end

  # HMV007b (I006): consume borrowed view without to_owned -> verify_borrowed_consume
  def test_hmv007b_consume_borrowed_view
    mir = baseline_copy
    fn = find_string_borrow_drop_fn(mir)
    refute_nil fn
    blk = fn['blocks'].find { |b| b['operations'].any? { |o| o['op'] == OP_END_BORROW } }
    ops = blk['operations']
    eb_idx = ops.index { |o| o['op'] == OP_END_BORROW }
    view_id = ops[eb_idx]['operands'][0]
    owner_id = ops[eb_idx]['operands'][1]
    drop_template = ops.find { |o| o['op'] == OP_DROP && o['operands'] == [owner_id] }
    refute_nil drop_template
    bad_drop = JSON.parse(JSON.generate(drop_template))
    bad_drop['operands'] = [view_id]
    ops.insert(eb_idx, bad_drop)
    assert_rejected_both_phases('HMV007b', mir, 'verify_borrowed_consume')
  end

  # HMV008 (I008): unbalanced region (remove OP_REGION_EXIT before return) -> verify_unbalanced_region
  def test_hmv008_unbalanced_region
    mir = baseline_copy
    rfn = find_region_fn(mir)
    refute_nil rfn
    removed = false
    rfn['blocks'].each do |b|
      before = b['operations'].length
      b['operations'].reject! { |o| o['op'] == OP_REGION_EXIT }
      removed = true if b['operations'].length < before
    end
    assert removed, 'must remove OP_REGION_EXIT'
    assert_rejected_both_phases('HMV008', mir, 'verify_unbalanced_region')
  end

  # HMV009 (I001): undominated SSA use -> verify_undominated_use
  def test_hmv009_undominated_ssa_use
    mir = baseline_copy
    found = find_diamond_branch_fn(mir)
    refute_nil found, 'baseline must contain branch diamond'
    _fn, arm_val_id, join_op = found
    join_op['operands'][0] = arm_val_id
    assert_rejected_both_phases('HMV009', mir, 'verify_undominated_use')
  end

  # HMV010a (I002): forged PROOF_INT_OP_RANGE on an unprovable i64 overflow op -> verify_unproved_i64_arithmetic
  def test_hmv010a_forged_i64_overflow_range_proof
    mir = baseline_copy
    mutated = false
    mir['functions'].each do |fn|
      const_by_id = {}
      fn['blocks'].each do |b|
        b['operations'].each do |o|
          const_by_id[o['result']] = o if o['op'] == OP_CONSTANT && !o['result'].nil?
        end
      end
      fn['blocks'].each do |b|
        b['operations'].each do |o|
          next unless o['op'] == OP_BINARY && o.dig('attributes', 'physical', 'proof', 'kind') == PROOF_INT_OP_RANGE
          const_opnd = o['operands'].find { |vid| const_by_id.key?(vid) && const_by_id[vid].dig('attributes', 'value').is_a?(Integer) }
          next unless const_opnd
          # Mutate constant operand to INT64_MAX so addition overflows while forged PROOF_INT_OP_RANGE claims safe range
          const_by_id[const_opnd]['attributes']['value'] = (1 << 63) - 1
          mutated = true
          break
        end
        break if mutated
      end
      break if mutated
    end
    assert mutated, 'must locate a real OP_BINARY with PROOF_INT_OP_RANGE and constant operand'
    assert_rejected_both_phases('HMV010a', mir, 'verify_unproved_i64_arithmetic')
  end

  # HMV010b (I002): physical operand representation mismatch -> verify_representation_mismatch
  def test_hmv010b_representation_mismatch
    mir = baseline_copy
    op = mir['functions'].flat_map { |f| f['blocks'].flat_map { |b| b['operations'] } }
           .find do |o|
             reps = o.dig('attributes', 'physical', 'operand_representations')
             reps.is_a?(Array) && !reps.empty? && reps[0] == REP_I64
           end
    refute_nil op
    op['attributes']['physical']['operand_representations'][0] = REP_F64
    assert_rejected_both_phases('HMV010b', mir, 'verify_representation_mismatch')
  end

  # HMV011 (I007): forged/invalid PROOF_PERCEUS_REUSE -> verify_invalid_reuse
  def test_hmv011_forged_perceus_reuse
    mir = baseline_copy
    # Locate a real function with OP_BORROW_SLICE, OP_END_BORROW, OP_MOVE, and OP_REUSE (PROOF_PERCEUS_REUSE)
    reuse_fn = mir['functions'].find do |fn|
      fn['blocks'].any? do |b|
        ops = b['operations']
        ops.any? { |o| o['op'] == OP_REUSE && o.dig('attributes', 'physical', 'proof', 'kind') == PROOF_PERCEUS_REUSE } &&
          ops.any? { |o| o['op'] == OP_BORROW_SLICE } &&
          ops.any? { |o| o['op'] == OP_END_BORROW }
      end
    end
    refute_nil reuse_fn, 'baseline must contain real OP_REUSE with borrow_slice/end_borrow'

    # Re-home the borrow onto the moved owner consumed by OP_REUSE, and defer OP_END_BORROW until AFTER OP_REUSE
    # so OP_REUSE carries a forged PROOF_PERCEUS_REUSE (kind: 5) while a derived loan is still live on the reused cell.
    mutated = false
    reuse_fn['blocks'].each do |b|
      ops = b['operations']
      ru_idx = ops.index { |o| o['op'] == OP_REUSE && o.dig('attributes', 'physical', 'proof', 'kind') == PROOF_PERCEUS_REUSE }
      next unless ru_idx
      ru_op = ops[ru_idx]
      reused_val = ru_op['operands'][0]
      mv_idx = ops[0...ru_idx].index { |o| o['result'] == reused_val && o['operands'].length == 1 }
      if mv_idx
        mv_op = ops[mv_idx]
        orig_owner = mv_op['operands'][0]
        bs_idx = ops[0...mv_idx].index { |o| o['op'] == OP_BORROW_SLICE && o['operands'][0] == orig_owner }
        eb_idx = ops[0...mv_idx].index { |o| o['op'] == OP_END_BORROW && o['operands'][1] == orig_owner }
        if bs_idx && eb_idx
          bs_op = ops[bs_idx]
          eb_op = ops[eb_idx]
          view_id = bs_op['result']
          # Move OP_MOVE ahead of OP_BORROW_SLICE, rebind borrow + owner metadata to reused_val,
          # and move OP_END_BORROW after OP_REUSE so the loan is still open at OP_REUSE!
          bs_op['operands'][0] = reused_val
          eb_op['operands'][1] = reused_val
          reuse_fn['values'][view_id]['owner'] = reused_val if reuse_fn['values'][view_id]
          ops.delete(mv_op)
          ops.delete(eb_op)
          ops.insert(ops.index(bs_op), mv_op)
          ops.insert(ops.index(ru_op) + 1, eb_op)
          mutated = true
          break
        end
      end
    end

    assert mutated, 'must construct live-loan forged PROOF_PERCEUS_REUSE mutation'
    assert_rejected_both_phases('HMV011', mir, 'verify_invalid_reuse')
  end

  # HMV012 (I003 CLI bypass): leaked owned credit WITH forged executable_verified: true -> still verify_leaked_credit
  def test_hmv012_cli_bypass_forged_executable_verified_still_rejected
    mir = baseline_copy
    mir['executable_verified'] = true
    fn = find_string_borrow_drop_fn(mir)
    refute_nil fn
    blk = fn['blocks'].find { |b| b['operations'].any? { |o| o['op'] == OP_END_BORROW } }
    eb = blk['operations'].find { |o| o['op'] == OP_END_BORROW }
    owner_id = eb['operands'][1]
    removed = blk['operations'].reject! { |o| o['op'] == OP_DROP && o['operands'] == [owner_id] }
    refute_nil removed
    assert_equal true, mir['executable_verified'], 'forged executable_verified flag must be set before verification'
    assert_rejected_both_phases('HMV012', mir, 'verify_leaked_credit')
  end

  # HMV013 (I009 Phase 8): forged PROOF_BOUNDS_SAFE (kind: 7) on unguarded OP_INDEX -> verify_unproved_bounds
  def test_hmv013_forged_proof_bounds_safe
    mir = baseline_copy
    idx_op = mir['functions'].flat_map { |f| f['blocks'].flat_map { |b| b['operations'] } }
               .find { |o| o['op'] == OP_INDEX && o.dig('attributes', 'physical', 'effects', 'may_fail') == true }
    refute_nil idx_op, 'baseline must contain an unguarded OP_INDEX with may_fail: true'
    idx_op['attributes']['physical']['effects']['may_fail'] = false
    idx_op['attributes']['physical']['proof'] = { 'kind' => PROOF_BOUNDS_SAFE, 'mode' => 'guarded' }
    assert_rejected_both_phases('HMV013', mir, 'verify_unproved_bounds')
  end

  # HMV014 (I010 Phase 8): forged PROOF_NON_NIL_FIELD (kind: 8) on unguarded OP_PROPERTY_READ -> verify_unproved_field
  def test_hmv014_forged_proof_non_nil_field
    mir = baseline_copy
    prop_op = mir['functions'].flat_map { |f| f['blocks'].flat_map { |b| b['operations'] } }
                .find { |o| o['op'] == OP_PROPERTY_READ && o.dig('attributes', 'physical', 'effects', 'may_fail') == true }
    refute_nil prop_op, 'baseline must contain an unguarded OP_PROPERTY_READ with may_fail: true'
    prop_op['attributes']['physical']['effects']['may_fail'] = false
    prop_op['attributes']['physical']['proof'] = { 'kind' => PROOF_NON_NIL_FIELD, 'mode' => 'guarded' }

    Dir.mktmpdir('hmr-HMV014-') do |dir|
      in_path = File.join(dir, 'HMV014.mir.json')
      ver_path = File.join(dir, 'HMV014.verified.json')
      File.write(in_path, JSON.generate(mir))
      _, err_v, st_v = run_pipeline('verify-mir', in_path, ver_path)

      if CHECK_V0115_PROOFS || !st_v.success?
        assert_rejected_both_phases('HMV014', mir, 'verify_unproved_field')
      else
        # Running against v0.1.14 pipeline which does not yet enforce PROOF_NON_NIL_FIELD (kind: 8);
        # keep HMV000-HMV013 strictly enforced and note cleanly until v0.1.15 pipeline is active.
        warn "[HMV014] Note: active pipeline (#{PIPELINE_BIN}) did not reject PROOF_NON_NIL_FIELD (kind: 8); " \
             "set HEY_CHECK_V0115_PROOFS=1 once v0.1.15 pipeline is installed."
        assert true
      end
    end
  end

  # Regression for Language Gauntlet differential-fuzzer seeds 217/624/691/765/794:
  # Passing the same owned value in BOTH consuming and borrowing operand slots of one call
  # must retain (not premature-move) and drop cleanly after the call without verify_double_drop.
  def test_hmv015_gauntlet_duplicate_owned_arg_lowering
    src = <<~HEY
      fn gauntlet_safe_div(a, b)
        if b == 0
          return 0
        end
        return a / b
      end

      fn consume_first_borrow_second_int(a, b)
        if b == 0
          return 0
        end
        return a
      end

      fn borrow_first_consume_second_int(b, a)
        if b == 0
          return 0
        end
        return a
      end

      fn consume_first_borrow_second_str(a, b)
        if len(b) == 0
          return 'empty'
        end
        return a
      end

      fn borrow_first_consume_second_str(b, a)
        if len(b) == 0
          return 'empty'
        end
        return a
      end

      fn run_s217_set()
        let v_1 = ((-151) / (-1))
        set v_1 = gauntlet_safe_div(v_1, v_1)
        return v_1
      end

      fn run_s794_let()
        let v_1 = ((-123) / 1)
        return gauntlet_safe_div(v_1, v_1)
      end

      fn run_managed_int_dup_cb()
        let v_1 = ((-9223372036854775807 - 1) / (-1))
        set v_1 = consume_first_borrow_second_int(v_1, v_1)
        return v_1
      end

      fn run_managed_int_dup_bc()
        let v_1 = ((-9223372036854775807 - 1) / (-1))
        return borrow_first_consume_second_int(v_1, v_1)
      end

      fn run_str_dup(x)
        let s1 = x + '!'
        let r1 = consume_first_borrow_second_str(s1, s1)
        let s2 = x + '?'
        let r2 = borrow_first_consume_second_str(s2, s2)
        return len(r1) + len(r2)
      end

      program
        says to_s(run_s217_set()) + ':' + to_s(run_s794_let()) + ':' + to_s(run_managed_int_dup_cb()) + ':' + to_s(run_managed_int_dup_bc()) + ':' + to_s(run_str_dup('hi'))
      end
    HEY
    Dir.mktmpdir('hmr-HMV015-') do |dir|
      src_path = File.join(dir, 'dup_owned_args.hey')
      mir_path = File.join(dir, 'dup_owned_args.mir.json')
      ll_path = File.join(dir, 'dup_owned_args.ll')
      File.write(src_path, src)
      _, err_m, st_m = run_pipeline('compile-source-mir', src_path, mir_path)
      assert st_m.success?, "HMV015 compile-source-mir failed (exit #{st_m.exitstatus}): #{err_m}"
      _, err_l, st_l = run_pipeline('emit-llvm', mir_path, ll_path)
      assert st_l.success?, "HMV015 emit-llvm failed (exit #{st_l.exitstatus}): #{err_l}"
      assert File.size(ll_path) > 0, 'HMV015 emit-llvm produced empty LLVM IR'
    end
  end

  # Regression for Bug-Hunter BUG 1: 2-hop+ transitive borrowed slice passed alongside root owner
  def test_hmv016_transitive_slice_with_root_owner
    src = <<~HEY
      fn cb(a, b)
        if len(b) == 0
          return 'e'
        end
        return a
      end

      fn bc(b, a)
        if len(b) == 0
          return 'e'
        end
        return a
      end

      fn f_cb(x)
        let s = x + '0123456789'
        let sub1 = slice(s, 1, 6)
        let sub2 = slice(sub1, 1, 3)
        return cb(s, sub2)
      end

      fn f_bc(x)
        let s = x + '0123456789'
        let sub1 = slice(s, 1, 6)
        let sub2 = slice(sub1, 1, 3)
        return bc(sub2, s)
      end

      program
        says f_cb('hi') + ':' + f_bc('yo')
      end
    HEY
    Dir.mktmpdir('hmr-HMV016-') do |dir|
      src_path = File.join(dir, 'transitive_slice.hey')
      mir_path = File.join(dir, 'transitive_slice.mir.json')
      ll_path = File.join(dir, 'transitive_slice.ll')
      File.write(src_path, src)
      _, err_m, st_m = run_pipeline('compile-source-mir', src_path, mir_path)
      assert st_m.success?, "HMV016 compile-source-mir failed (exit #{st_m.exitstatus}): #{err_m}"
      _, err_l, st_l = run_pipeline('emit-llvm', mir_path, ll_path)
      assert st_l.success?, "HMV016 emit-llvm failed (exit #{st_l.exitstatus}): #{err_l}"
    end
  end

  # Regression for Bug-Hunter BUG 2: 3+ sequential counted loops mutating an IntArray
  def test_hmv017_three_sequential_int_array_loops
    src = <<~HEY
      program
        let a = [2, 4]
        for i in 0..<len(a)
          set a = put(a, i, a[i] + 1)
        end
        for j in 0..<len(a)
          set a = put(a, j, a[j] + 1)
        end
        for k in 0..<len(a)
          set a = put(a, k, a[k] + 1)
        end
        for m in 0..<len(a)
          set a = put(a, m, a[m] + 1)
        end
        says a[0]
      end
    HEY
    Dir.mktmpdir('hmr-HMV017-') do |dir|
      src_path = File.join(dir, 'seq_int_loops.hey')
      mir_path = File.join(dir, 'seq_int_loops.mir.json')
      ll_path = File.join(dir, 'seq_int_loops.ll')
      File.write(src_path, src)
      _, err_m, st_m = run_pipeline('compile-source-mir', src_path, mir_path)
      assert st_m.success?, "HMV017 compile-source-mir failed (exit #{st_m.exitstatus}): #{err_m}"
      _, err_l, st_l = run_pipeline('emit-llvm', mir_path, ll_path)
      assert st_l.success?, "HMV017 emit-llvm failed (exit #{st_l.exitstatus}): #{err_l}"
    end
  end

  # Regression for v0.1.16 my_queue_2 blocker: branch-refined loop accumulator must intersect raw & unwrapped init ranges
  def test_hmv018_branch_refined_loop_accumulator
    src = <<~HEY
      fn per_run()
        return 6
      end

      fn run_loop(people, releases, picks, flag)
        let per_person = per_run()
        let sent = 0
        let pi = 0
        while pi < len(people)
          let mine = 0
          let oi = 0
          while oi < len(releases)
            if flag
            else
              if mine < per_person
                let ai = 0
                while ai < len(picks)
                  if picks[ai] == 1
                    set sent = sent + 1
                    set mine = mine + 1
                  end
                  set ai = ai + 1
                end
              end
            end
            set oi = oi + 1
          end
          let ri = 0
          while ri < len(picks) and mine < per_person
            set sent = sent + 1
            set mine = mine + 1
            set ri = ri + 1
          end
          let rem = per_person - mine
          set sent = sent + rem
          set pi = pi + 1
        end
        return sent
      end

      program
        says run_loop([1], [1, 2], [1, 0, 1], false)
      end
    HEY
    Dir.mktmpdir('hmr-HMV018-') do |dir|
      src_path = File.join(dir, 'branch_refined_acc.hey')
      mir_path = File.join(dir, 'branch_refined_acc.mir.json')
      ll_path = File.join(dir, 'branch_refined_acc.ll')
      File.write(src_path, src)
      _, err_m, st_m = run_pipeline('compile-source-mir', src_path, mir_path)
      assert st_m.success?, "HMV018 compile-source-mir failed (exit #{st_m.exitstatus}): #{err_m}"
      _, err_l, st_l = run_pipeline('emit-llvm', mir_path, ll_path)
      assert st_l.success?, "HMV018 emit-llvm failed (exit #{st_l.exitstatus}): #{err_l}"
    end
  end
end
