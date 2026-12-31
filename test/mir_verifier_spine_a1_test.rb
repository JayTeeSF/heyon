# frozen_string_literal: true

# Verifier spine A1 (Findings 12, 38, 39):
#   - Finding 12: physical opcode, unary/binary runtime helper, and closed/half-open range must match
#     attributes.operator; array-accumulator range proofs never accept attributes.name == 'put'.
#   - Finding 38: OP_REUSE accepts only the canonical perceus_unique_dead_zero_loans proof (never
#     legacy unique_dead flags/kinds or live-loan claims).
#   - Finding 39: zero-operand TERM_FAIL must name a declared zero-operand failure runtime descriptor
#     with exact void() ABI and may_fail effect; both LLVM and C execute valid failure terminators.
require_relative 'support/runtime_descriptor_harness'
require_relative 'support/real_ir_graph_fixture'

H = RuntimeDescriptorHarness
FIXTURE = File.join(H::ROOT, 'test', 'fixtures', 'compiler', 'mir_verifier_spine_a1.hey')
TALLY_FIXTURE = File.join(H::ROOT, 'test', 'fixtures', 'compiler', 'counted_loop_array_tally.hey')
EXPECTED = <<~OUT
  true:4:-9223372036854775815
  [13,7,-10,true]
  15:10
  true:true
  6:5
  42
OUT

FAIL_FLOAT_NOT_FINITE_ID = H.fnv('__fail_float_not_finite')
FAIL_FLOAT_ZERO_DIVISOR_ID = H.fnv('__fail_float_zero_divisor')

t = H::Run.new('mir_verifier_spine_a1')
owned, owned_path = t.owned(FIXTURE, 'spine_a1')
MIR_ENVELOPE = {
  format: owned.fetch('format'),
  version: owned.fetch('version'),
  producer: owned.fetch('producer'),
  source_identity: owned.fetch('source_identity')
}.freeze
ok, log = t.phase('verify-mir', owned_path, File.join(t.out, 'spine_a1.verified.json'))
t.check(ok, "verify-mir accepts baseline spine_a1 fixture#{ok ? '' : ": #{log[0, 300]}"}")

any = /"code":"verify_[a-z0-9_]+"/
desc = /"code":"verify_runtime_descriptor_[a-z]+"/
reuse_err = /"code":"verify_invalid_reuse"/

r_i64 = mir_rep_id('i64')
r_mi = mir_rep_id('managed_int')
r_bl = mir_rep_id('bool')
r_s16 = mir_rep_id('string16')
r_dyn = mir_rep_id('dynamic')
r_rng = mir_rep_id('range')
r_rng64 = mir_rep_id('range_i64')
cmp_ops = %w[equal not_equal less less_equal greater greater_equal].map { |n| mir_binop_id(n) }

mutants = {
  # Finding 12: i64 comparison, bool_not, unary/binary contracts, closed vs half-open ranges
  'i64_cmp_operator_mismatch' => [
    t.mutate(owned, ->(op) { op['op'] == MIR_OP['binary'] && H::Run.physical(op)['operand_representations'] == [r_i64, r_i64] && H::Run.physical(op)['result_representation'] == r_bl && cmp_ops.include?(op['attributes']['operator']) }) do |_, op|
      op['attributes']['operator'] = 'negate'
    end,
    any
  ],
  'bool_not_operator_mismatch' => [
    t.mutate(owned, ->(op) { op['op'] == MIR_OP['unary'] && H::Run.physical(op)['operand_representations'] == [r_bl] && H::Run.physical(op)['result_representation'] == r_bl }) { |_, op| op['attributes']['operator'] = mir_binop_id('negate') },
    any
  ],
  'unary_mi_neg_operator_mismatch' => [
    t.mutate(owned, ->(op) { op['op'] == MIR_OP['unary'] && H::Run.physical(op)['result_representation'] == r_mi }) { |_, op| op['attributes']['operator'] = mir_binop_id('logical_not') },
    any
  ],
  'unary_box_neg_operator_mismatch' => [
    t.mutate(owned, ->(op) { op['op'] == MIR_OP['unary'] && H::Run.physical(op)['result_representation'] == r_dyn }) { |_, op| op['attributes']['operator'] = mir_binop_id('logical_not') },
    any
  ],
  'binary_mi_sub_as_add' => [
    t.mutate(owned, ->(op) { op['op'] == MIR_OP['binary'] && H::Run.physical(op)['operand_representations']&.take(2) == [r_mi, r_mi] && H::Run.physical(op)['result_representation'] == r_mi }) { |_, op| op['attributes']['operator'] = mir_binop_id('less') },
    any
  ],
  'binary_mi_cmp_mismatch' => [
    t.mutate(owned, ->(op) { op['op'] == MIR_OP['binary'] && H::Run.physical(op)['operand_representations']&.take(2) == [r_mi, r_mi] && H::Run.physical(op)['result_representation'] == r_bl }) { |_, op| op['attributes']['operator'] = mir_binop_id('add') },
    any
  ],
  'binary_box_add_as_sub' => [
    t.mutate(owned, ->(op) { op['op'] == MIR_OP['binary'] && H::Run.physical(op)['operand_representations']&.take(2) == [r_dyn, r_dyn] && H::Run.physical(op)['result_representation'] == r_dyn }) { |_, op| op['attributes']['operator'] = mir_binop_id('less') },
    any
  ],
  'binary_box_cmp_mismatch' => [
    t.mutate(owned, ->(op) { op['op'] == MIR_OP['binary'] && H::Run.physical(op)['operand_representations']&.take(2) == [r_dyn, r_dyn] && H::Run.physical(op)['result_representation'] == r_bl }) { |_, op| op['attributes']['operator'] = mir_binop_id('add') },
    any
  ],
  'binary_str_cmp_mismatch' => [
    t.mutate(owned, ->(op) { op['op'] == MIR_OP['binary'] && H::Run.physical(op)['operand_representations']&.take(2) == [r_s16, r_s16] && H::Run.physical(op)['result_representation'] == r_bl }) { |_, op| op['attributes']['operator'] = mir_binop_id('subtract') },
    any
  ],
  'range_closed_opcode_as_half_open' => [
    t.mutate(owned, ->(op) { op['op'] == MIR_OP['binary'] && H::Run.physical(op)['operand_representations'] == [r_i64, r_i64] && H::Run.physical(op)['result_representation'] == r_rng && op['attributes']['operator'] == mir_binop_id('range_closed') }) { |_, op| op['attributes']['operator'] = mir_binop_id('add') },
    any
  ],
  'range_half_open_opcode_as_closed' => [
    t.mutate(owned, ->(op) { op['op'] == MIR_OP['binary'] && H::Run.physical(op)['result_representation'] == r_rng64 && op['attributes']['operator'] == mir_binop_id('range_half_open') }) { |_, op| op['attributes']['operator'] = mir_binop_id('add') },
    any
  ],
  'range_closed_runtime_as_half_open' => [
    t.mutate(owned, ->(op) { op['op'] == MIR_OP['binary'] && H::Run.physical(op)['result_representation'] == r_rng && op['attributes']['operator'] == mir_binop_id('range_closed') }) { |_, op| op['attributes']['operator'] = mir_binop_id('add') },
    any
  ],
  'range_until_runtime_as_closed_op' => [
    t.mutate(owned, ->(op) { op['op'] == MIR_OP['binary'] && H::Run.physical(op)['result_representation'] == r_rng && op['attributes']['operator'] == mir_binop_id('range_closed') }) do |c, op|
      c['operand_representations'] = [r_i64, r_i64]
      op['attributes']['operator'] = mir_binop_id('range_closed')
    end,
    any
  ],

  # Finding 38: legacy unique_dead attribute / proof kind rejected
  'reuse_legacy_attr_unique_dead' => [
    t.mutate(owned, ->(op) { op['op'] == MIR_OP['reuse'] && H::Run.physical(op)['result_representation'] != r_s16 && op['attributes']['operator'] != mir_binop_id('add') }) do |c, op|
      c['proof'] = nil
      op['attributes']['unique_dead'] = true
    end,
    reuse_err
  ],
  'reuse_legacy_proof_kind_unique_dead' => [
    t.mutate(owned, ->(op) { op['op'] == MIR_OP['reuse'] && H::Run.physical(op)['result_representation'] != r_s16 && op['attributes']['operator'] != mir_binop_id('add') }) do |c, _|
      c['proof'] = { 'kind' => 'unique_dead' }
    end,
    reuse_err
  ]
}
t.refuse_all(mutants)

# Finding 12b: attributes.name == 'put' must NEVER authorize an array-accumulator element-delta range proof
tally_owned, = t.owned(TALLY_FIXTURE, 'tally_a1')
forged_tally = Marshal.load(Marshal.dump(tally_owned))
replaced_put = false
forged_tally.fetch('functions').each do |fn|
  next unless fn['worker_of'] == { 'unit' => 0, 'id' => 0 }
  fn.fetch('blocks').each do |blk|
    ops = blk.fetch('operations')
    idx = ops.index { |o| o['op'] == MIR_OP['reuse'] && o['operands'].length == 3 && fn['values'][o['result']]['type'] == mir_type_id('IntArray') }
    next unless idx && !replaced_put
    op = ops[idx]
    arr_id = op['operands'][0]
    reps = op['operands'].map { |oid| fn['values'][oid]['representation'] }
    borrowed_owns = [mir_own_id('borrow'), *op['attributes']['physical']['ownership']['operands'].drop(1)]
    forged_target = { 'unit' => 99, 'id' => 1 }
    p_reps = [mir_rep_id('dynamic'), *reps.drop(1).map { |r| r == mir_rep_id('i64') ? mir_rep_id('i64') : mir_rep_id('dynamic') }]
    p_types = [mir_type_id('Value'), *reps.drop(1).map { |r| r == mir_rep_id('i64') ? mir_type_id('Int') : mir_type_id('Value') }]
    p_owns = [mir_own_id('borrow'), *reps.drop(1).map { |r| r == mir_rep_id('i64') ? mir_own_id('none') : mir_own_id('borrow') }]
    p_clong = [false, *reps.drop(1).map { |r| r == mir_rep_id('i64') }]
    forged_tally['targets'] << {
      'target' => forged_target,
      'symbol' => 'hey_forged_non_put_ext',
      'linkage' => mir_link_id('external'),
      'extern' => true,
      'extern_abi' => {
        'unlowered' => false, 'c_symbol' => 'hey_forged_non_put_ext',
        'param_reps' => p_reps, 'param_types' => p_types, 'param_owns' => p_owns,
        'param_sds' => [false, false, false], 'param_c_long' => p_clong,
        'result_rep' => mir_rep_id('dynamic'), 'result_type' => mir_type_id('Value'),
        'result_own' => mir_own_id('owned'), 'result_sds' => false, 'result_c_long' => false,
        'has_range' => false, 'range_min' => 0, 'range_max' => 0,
        'intrinsic_op' => 0, 'fkind' => 0, 'nullable_type' => 0, 'warn_kind' => 0, 'seeds_actors' => false
      }
    }
    # Replace in-place array set with a non-put extern_call forged with name: 'put',
    # plus drop_box(arr_id) so credits stay balanced and ONLY name-based range proof is tested!
    op['op'] = MIR_OP['runtime_call']
    op['attributes'] = {
      'name' => 'put',
      'target' => forged_target,
      'physical' => {
        'runtime' => 'hey_forged_non_put_ext',
        'operand_representations' => reps,
        'result_representation' => mir_rep_id('array'),
        'effects' => { 'may_fail' => true, 'allocates' => true },
        'ownership' => { 'operands' => borrowed_owns, 'result' => mir_own_id('owned') },
        'proof' => nil
      }
    }
    drop_arr = {
      'op' => MIR_OP['drop'],
      'result' => nil,
      'operands' => [arr_id],
      'attributes' => {
        'physical' => {
          'runtime' => nil,
          'operand_representations' => [mir_rep_id('array')],
          'result_representation' => mir_rep_id('void'),
          'effects' => { 'may_fail' => false, 'allocates' => false },
          'ownership' => { 'operands' => [mir_own_id('consume')], 'result' => mir_own_id('none') },
          'proof' => nil
        }
      },
      'edges' => [],
      'origin' => nil
    }
    ops.insert(idx + 1, drop_arr)
    replaced_put = true
  end
end
t.check(replaced_put, 'located counted-tally IntArray accumulator update to forge name: put')
t.refuse_all('forged_name_put_accumulator_proof' => [forged_tally, /"code":"verify_unproved_i64_arithmetic"/])

# Finding 39: zero-operand TERM_FAIL descriptor verification + positive LLVM/C execution
def zero_fail_module(contract)
  sig = {
    parameters: [],
    result: { type: mir_type_id('Int'), representation: mir_rep_id('i64'), ownership: mir_own_id('none') },
    abi: { convention: 'hey_internal', result: 'int64_t' },
    effects: { may_fail: true, allocates: false }
  }
  scopes = [
    { kind_id: mir_kind_id('resolution_scope'), id: { kind_id: mir_kind_id('scope_ref'), unit_id: 0, scope_id: 0 }, origin: { kind_id: mir_kind_id('node_ref'), unit_id: 0, node_id: 0 }, parent: nil, kind: 1, span: nil },
    { kind_id: mir_kind_id('resolution_scope'), id: { kind_id: mir_kind_id('scope_ref'), unit_id: 0, scope_id: 1 }, origin: { kind_id: mir_kind_id('node_ref'), unit_id: 0, node_id: 1 }, parent: { kind_id: mir_kind_id('scope_ref'), unit_id: 0, scope_id: 0 }, kind: 4, span: nil }
  ]
  fn_scope = { kind_id: mir_kind_id('scope_ref'), unit_id: 0, scope_id: 1 }
  entry_sig = {
    parameters: [],
    result: { type: mir_type_id('Void'), representation: mir_rep_id('void'), ownership: mir_own_id('none') },
    abi: { convention: 'hey_internal', result: 'void' },
    effects: { may_fail: true, allocates: false }
  }
  MIR_ENVELOPE.merge(
    scopes: scopes,
    functions: [
      {
        scope: fn_scope,
        target: { unit: 0, id: 0 },
        linkage: mir_link_id('private'),
        parameters: [],
        result_type: mir_type_id('Int'),
        signature: sig,
        values: [],
        blocks: [
          {
            id: 0,
            scope: fn_scope,
            parameters: [],
            operations: [],
            terminator: { op: MIR_OP['fail'], result: nil, operands: [], attributes: { physical: contract }, edges: [], origin: nil }
          }
        ],
        entry: 0
      },
      {
        scope: fn_scope,
        target: { unit: 0, id: 1 },
        linkage: mir_link_id('private'),
        parameters: [],
        result_type: mir_type_id('Void'),
        signature: entry_sig,
        values: [{ id: 0, type: mir_type_id('Int'), representation: mir_rep_id('i64'), owner: nil, borrow_region: nil, origin: nil, span: nil }],
        blocks: [
          {
            id: 0,
            scope: fn_scope,
            parameters: [],
            operations: [
              {
                op: MIR_OP['call'],
                result: 0,
                operands: [],
                attributes: {
                  target: { unit: 0, id: 0 },
                  signature: sig,
                  physical: {
                    runtime: nil, operand_representations: [], result_representation: mir_rep_id('i64'),
                    effects: { may_fail: true, allocates: false },
                    ownership: { operands: [], result: mir_own_id('none') }, proof: nil
                  }
                },
                edges: [],
                origin: nil
              }
            ],
            terminator: {
              op: MIR_OP['return'], result: nil, operands: [],
              attributes: {
                signature: entry_sig,
                physical: {
                  runtime: nil, operand_representations: [], result_representation: mir_rep_id('void'),
                  effects: { may_fail: false, allocates: false },
                  ownership: { operands: [], result: mir_own_id('none') }, proof: nil
                }
              },
              edges: [], origin: nil
            }
          }
        ],
        entry: 0
      }
    ],
    targets: [
      { target: { unit: 0, id: 0 }, symbol: 'hey_fn_zero_fail', linkage: mir_link_id('private'), signature: sig },
      { target: { unit: 0, id: 1 }, symbol: 'hey_fn_u0_entry0', linkage: mir_link_id('private'), signature: entry_sig }
    ],
    entry: { unit: 0, id: 1 }
  )
end

valid_zero_fail_contract = {
  'fail_kind' => 2,
  'runtime' => nil,
  'operand_representations' => [],
  'result_representation' => mir_rep_id('void'),
  'result_type' => mir_type_id('Void'),
  'effects' => { 'may_fail' => true, 'allocates' => false },
  'ownership' => { 'operands' => [], 'result' => mir_own_id('none') },
  'proof' => nil
}

fail_mutants = {
  'zero_fail_legacy_descriptor' => [
    zero_fail_module(valid_zero_fail_contract.merge('descriptor' => 99_999)),
    any
  ],
  'zero_fail_arbitrary_symbol' => [
    zero_fail_module(valid_zero_fail_contract.merge('runtime' => 'hey_llvm_fail_borrowed_value')),
    any
  ],
  'zero_fail_unknown_opcode' => [
    zero_fail_module(valid_zero_fail_contract.merge('pop_id' => 999_999, 'opcode' => 'fail_unknown')),
    any
  ],
  'zero_fail_non_fail_opcode' => [
    zero_fail_module(valid_zero_fail_contract.merge('fail_kind' => 99)),
    any
  ],
  'zero_fail_abi_lie' => [
    zero_fail_module(valid_zero_fail_contract.merge('ownership' => { 'operands' => [mir_own_id('borrow')], 'result' => mir_own_id('none') })),
    any
  ],
  'zero_fail_cannot_fail_lie' => [
    zero_fail_module(valid_zero_fail_contract.merge('effects' => { 'may_fail' => false, 'allocates' => false })),
    any
  ]
}
t.refuse_all(fail_mutants)

# Valid zero-operand fail terminator verifies and executes cleanly through both LLVM and C
zf_in = File.join(t.out, 'valid_zero_fail.json')
zf_ver = File.join(t.out, 'valid_zero_fail.ver.json')
zf_ll = File.join(t.out, 'valid_zero_fail.ll')
zf_c = File.join(t.out, 'valid_zero_fail.c')
File.write(zf_in, JSON.generate(zero_fail_module(valid_zero_fail_contract)))
ok_v, log_v = t.phase('verify-mir', zf_in, zf_ver)
t.check(ok_v, "verify-mir accepts valid zero-operand fail closed opcode#{ok_v ? '' : ": #{log_v[0, 200]}"}")
ok_ll, log_ll = t.phase('emit-llvm', zf_ver, zf_ll)
t.check(ok_ll, "emit-llvm emits valid zero-operand fail#{ok_ll ? '' : ": #{log_ll[0, 200]}"}")
ok_c, log_c = t.phase('emit-c', zf_ver, zf_c)
t.check(ok_c, "emit-c emits valid zero-operand fail#{ok_c ? '' : ": #{log_c[0, 200]}"}")

t.native(FIXTURE, EXPECTED)
t.single_authority(/hey_llvm_fail_float_(?:not_finite|zero_divisor)|hey_llvm_int_(?:equal|not_equal|less|less_equal|greater|greater_equal)/, 'zero-fail / dead-int-cmp')
t.finish
