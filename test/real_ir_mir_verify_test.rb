# Independent executable MIR verifier tests: real source fixtures, Track 4 ownership/region/reuse/cleanup_frame contracts,
# unlowered semantic MIR boundary refusal, and 8/8 mandatory negative-control graph mutations with distinct diagnostic codes.
require 'json'
require 'open3'
require 'digest'
require 'fileutils'

ROOT = File.expand_path('..', __dir__)
ENV['XDG_CACHE_HOME'] ||= File.join(ROOT, 'build', 'cache')
ENV['TMPDIR'] ||= '/private/tmp'
ENV['JYT_ROOT'] ||= ROOT
ENV['JYT_STDLIB_PATH'] ||= File.join(ROOT, 'stdlib')
FileUtils.mkdir_p(ENV['XDG_CACHE_HOME'])

require_relative 'support/real_ir_graph_fixture'

DRIVER = File.expand_path(ENV.fetch('VERIFY_PIPELINE', NativeHeyDriver.pipeline))
auto_out = !ENV.key?('OUT') || ENV['OUT'].to_s.empty?
OUT = if !auto_out
        out_dir = File.expand_path(ENV.fetch('OUT'))
        raise 'fresh output directory required' if File.exist?(out_dir)
        out_dir
      else
        default_dir = File.join(ROOT, 'build', 'evidence-out', "verify-test-#{Process.pid}")
        FileUtils.rm_rf(default_dir)
        default_dir
      end
FileUtils.mkdir_p(OUT)
at_exit { FileUtils.rm_rf(OUT) } if auto_out

def need(ok, message)
  raise message unless ok
end

def deep_copy(obj)
  JSON.parse(JSON.generate(obj))
end

def run_phase(phase, input_path, output_path)
  Open3.capture3(DRIVER, phase, input_path, output_path)
end

MIR_ENVELOPE = begin
  probe_hey = File.join(OUT, 'envelope_probe.jyt')
  probe_adm = File.join(OUT, 'envelope_probe.adm.json')
  probe_hir = File.join(OUT, 'envelope_probe.hir.json')
  File.write(probe_hey, "program\n  says 0\nend\n")
  _, e1, s1 = run_phase('resolve-source', probe_hey, probe_adm)
  raise "envelope resolve-source failed: #{e1}" unless s1.success?
  _, e2, s2 = run_phase('emit-hir', probe_adm, probe_hir)
  raise "envelope emit-hir failed: #{e2}" unless s2.success?
  hdr = JSON.parse(File.read(probe_hir))
  { format: 'hey-mir-artifact', version: 1, producer: hdr.fetch('producer'), source_identity: hdr.fetch('source_identity') }.freeze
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

def parse_error_message(stderr)
  line = stderr.lines.reverse.find { |l| l.include?(%q("kind":"result_summary")) }
  return nil unless line
  JSON.parse(line[line.index("{")..])["message"]
rescue JSON::ParserError
  nil
end

def base_scope_table
  [
    {
      kind_id: mir_kind_id('resolution_scope'),
      id: { kind_id: mir_kind_id('scope_ref'), unit_id: 0, scope_id: 0 },
      origin: { kind_id: mir_kind_id('node_ref'), unit_id: 0, node_id: 0 },
      parent: nil,
      kind: 1,
      span: nil
    },
    {
      kind_id: mir_kind_id('resolution_scope'),
      id: { kind_id: mir_kind_id('scope_ref'), unit_id: 0, scope_id: 1 },
      origin: { kind_id: mir_kind_id('node_ref'), unit_id: 0, node_id: 1 },
      parent: { kind_id: mir_kind_id('scope_ref'), unit_id: 0, scope_id: 0 },
      kind: 4,
      span: nil
    },
    {
      kind_id: mir_kind_id('resolution_scope'),
      id: { kind_id: mir_kind_id('scope_ref'), unit_id: 0, scope_id: 2 },
      origin: { kind_id: mir_kind_id('node_ref'), unit_id: 0, node_id: 2 },
      parent: { kind_id: mir_kind_id('scope_ref'), unit_id: 0, scope_id: 1 },
      kind: 7,
      span: nil
    }
  ]
end

FN_SCOPE = { kind_id: mir_kind_id('scope_ref'), unit_id: 0, scope_id: 1 }.freeze
SUB_SCOPE = { kind_id: mir_kind_id('scope_ref'), unit_id: 0, scope_id: 2 }.freeze

def slot(type, rep, ownership)
  { type: mir_type_id(type), representation: mir_rep_id(rep), ownership: mir_own_id(ownership) }
end

def abi_for(rep)
  id = mir_rep_id(rep)
  return 'JytValue*' if mir_box_rep?(id)
  case id
  when mir_rep_id('string16') then 'JytStr'
  when mir_rep_id('range_i64') then '{int64_t, int64_t}'
  when mir_rep_id('region_token') then 'void*'
  when mir_rep_id('f64') then 'double'
  when mir_rep_id('bool') then 'i1'
  when mir_rep_id('i64') then 'int64_t'
  when mir_rep_id('nil') then 'i8'
  else 'void'
  end
end

def managed_rep?(rep)
  mir_managed_rep?(rep)
end

def make_sig(params, res_slot, may_fail: true, allocates: true)
  {
    parameters: params,
    result: res_slot,
    abi: {
      convention: 'hey_internal',
      result: abi_for(res_slot[:representation])
    },
    effects: { may_fail: may_fail, allocates: allocates }
  }
end

def make_contract(opcode, op_reps, res_rep, op_own, res_own, runtime: nil, proof: nil, literal: nil, may_fail: false, allocates: false)
  reps = op_reps.map { |r| mir_rep_id(r) }
  r_rep = mir_rep_id(res_rep)
  norm_proof = if proof.is_a?(Hash) && proof.key?(:kind)
                 proof.merge(kind: mir_proof_id(proof[:kind]))
               else
                 proof
               end
  c = {
    pop_id: mir_pop_id(opcode),
    opcode: opcode,
    runtime: runtime,
    operand_representations: reps,
    result_representation: r_rep,
    abi: {
      arguments: reps.map { |r| abi_for(r) },
      result: abi_for(r_rep),
      platform_requirement: nil
    },
    effects: { may_fail: may_fail, allocates: allocates },
    ownership: { operands: op_own.map { |o| mir_own_id(o) }, result: mir_own_id(res_own) },
    proof: norm_proof
  }
  c[:literal] = literal unless literal.nil?
  c
end

def val_rec(id, type, rep, owner: nil, cleanup_slot: nil, borrow_owner_phi: false)
  rec = { id: id, type: mir_type_id(type), representation: mir_rep_id(rep), owner: owner, origin: nil }
  rec[:cleanup_slot] = cleanup_slot unless cleanup_slot.nil?
  rec[:borrow_owner_phi] = true if borrow_owner_phi
  rec
end

def op_rec(kind, result, operands, physical, extra_attrs = {})
  attrs = extra_attrs.dup
  attrs[:operator] = mir_binop_id(attrs[:operator]) if attrs.key?(:operator) && !attrs[:operator].nil?
  {
    op: mir_op_id(kind),
    result: result,
    operands: operands,
    attributes: attrs.merge(physical: physical),
    edges: [],
    origin: nil
  }
end

def ret_term(operands, sig)
  res_rep = sig[:result][:representation]
  op_reps = operands.empty? ? [] : [res_rep]
  op_own = operands.empty? ? [] : [managed_rep?(res_rep) ? 'consume' : 'none']
  {
    op: MIR_OP['return'],
    result: nil,
    operands: operands,
    attributes: {
      signature: sig,
      physical: make_contract('return', op_reps, 'void', op_own, 'none')
    },
    edges: [],
    origin: nil
  }
end

def plan_and_own(name, graphs, targets: nil)
  links = targets || graphs.map { |g| { target: g.fn[:target], signature: nil, symbol: "hey_fn_u#{g.fn[:target][:unit]}_f#{g.fn[:target][:id]}" } }
  raw = MIR_ENVELOPE.merge(scopes: Graph.module_scopes(graphs), functions: graphs.map(&:fn), targets: links, entry: nil)
  raw_path = File.join(OUT, "#{name}.raw.mir.json")
  phys_path = File.join(OUT, "#{name}.phys.mir.json")
  own_path = File.join(OUT, "#{name}.own.mir.json")
  File.write(raw_path, JSON.generate(raw))
  _, err1, st1 = run_phase('plan-mir', raw_path, phys_path)
  need(st1.success?, "plan-mir failed for #{name}: #{err1}")
  _, err2, st2 = run_phase('own-mir', phys_path, own_path)
  need(st2.success?, "own-mir failed for #{name}: #{err2}")
  JSON.parse(File.read(own_path))
end

# Synthetic module 1: String16 constants (empty, inline, static), borrow_slice, length, to_owned_str, end_borrow, drop_str
def build_string16_borrow_escape_module(consuming_callee: false)
  res_sig = make_sig([], slot('String', 'string16', 'owned'))
  values = [
    val_rec(0, 'String', 'string16'),             # 16-byte string16_static_constant
    val_rec(1, 'Int', 'i64'),                     # start = 2
    val_rec(2, 'Int', 'i64'),                     # len = 13
    val_rec(3, 'String', 'string16', owner: 0),   # borrowed slice view
    val_rec(4, 'Int', 'i64'),                     # str_len(view)
    val_rec(5, 'String', 'string16'),             # to_owned_str(view, owner)
    val_rec(6, 'String', 'string16'),             # string16_empty_constant
    val_rec(7, 'String', 'string16'),             # string16_inline_constant
    val_rec(8, 'String', 'string16')              # string16_static_constant (>12 bytes)
  ]
  ops = [
    op_rec('constant', 0, [], make_contract('string16_static_constant', [], 'string16', [], 'owned', literal: { bytes: '0123456789abcdef'.bytes }), value: '0123456789abcdef'),
    op_rec('constant', 1, [], make_contract('i64_constant', [], 'i64', [], 'none'), value: 2),
    op_rec('constant', 2, [], make_contract('i64_constant', [], 'i64', [], 'none'), value: 13),
    op_rec('borrow_slice', 3, [0, 1, 2], make_contract('borrow_slice', %w[string16 i64 i64], 'string16', %w[borrow none none], 'borrowed')),
    op_rec('length', 4, [3], make_contract('str_len', ['string16'], 'i64', ['borrow'], 'none')),
    op_rec('to_owned', 5, [3, 0], make_contract('to_owned_str', %w[string16 string16], 'string16', %w[borrow borrow], 'owned', allocates: true)),
    op_rec('end_borrow', nil, [3, 0], make_contract('end_borrow', %w[string16 string16], 'void', %w[end_borrow_view borrow], 'none')),
    op_rec('drop', nil, [0], make_contract('drop_str', ['string16'], 'void', ['consume'], 'none')),
    op_rec('constant', 6, [], make_contract('string16_empty_constant', [], 'string16', [], 'owned')),
    op_rec('drop', nil, [6], make_contract('drop_str', ['string16'], 'void', ['consume'], 'none')),
    op_rec('constant', 7, [], make_contract('string16_inline_constant', [], 'string16', [], 'owned', literal: { bytes: 'hello'.bytes })),
    op_rec('drop', nil, [7], make_contract('drop_str', ['string16'], 'void', ['consume'], 'none')),
    op_rec('constant', 8, [], make_contract('string16_static_constant', [], 'string16', [], 'owned', literal: { bytes: 'static-immortal-hey-string'.bytes })),
    op_rec('drop', nil, [8], make_contract('drop_str', ['string16'], 'void', ['consume'], 'none'))
  ]
  targets = [{ target: { unit: 0, id: 0 }, symbol: 'hey_fn_str_escape', linkage: mir_link_id('external'), signature: res_sig }]
  if consuming_callee
    sink_sig = make_sig([slot('String', 'string16', 'consume')], slot('Int', 'i64', 'none'))
    targets << { target: { unit: 9, id: 1 }, symbol: 'hey_ext_consume_str', linkage: mir_link_id('external'), signature: sink_sig }
  end
  MIR_ENVELOPE.merge(
    scopes: base_scope_table,
    functions: [
      {
        scope: FN_SCOPE,
        target: { unit: 0, id: 0 },
        linkage: mir_link_id('external'),
        parameters: [],
        result_type: mir_type_id('String'),
        signature: res_sig,
        values: values,
        blocks: [
          { id: 0, scope: FN_SCOPE, parameters: [], operations: ops, terminator: ret_term([5], res_sig) }
        ],
        entry: 0
      }
    ],
    targets: targets,
    entry: nil
  )
end

# Synthetic module 2: Track 4 co-joined borrow_view + borrow_owner, end_borrow, Perceus reuse, and linkonce_odr musttail worker
def build_record_reuse_and_musttail_module
  fn0_sig = make_sig([slot('Bool', 'bool', 'none')], slot('Object', 'object', 'owned'))
  worker_sig = make_sig([slot('Int', 'i64', 'none'), slot('Int', 'i64', 'none')], slot('Int', 'i64', 'none'), may_fail: false, allocates: false)

  fn0_vals = [
    val_rec(0, 'Bool', 'bool'),                   # param cond
    val_rec(1, 'Int', 'i64'),                     # cap = 1
    val_rec(2, 'Object', 'object'),               # rec = seed(1)
    val_rec(3, 'Int', 'i64'),                     # field_init = 40
    val_rec(4, 'Object', 'object'),               # rec1 = put_key_i64_owned(rec, "x", 40)
    val_rec(5, 'Value', 'dynamic', owner: 4),     # v_left = borrow_field(rec1, "x")
    val_rec(6, 'Value', 'dynamic', owner: 4),     # v_right = borrow_field(rec1, "x")
    val_rec(7, 'Value', 'dynamic', owner: 8),     # v_join = phi(v_left, v_right) with co-joined borrow_owner 8
    val_rec(8, 'Object', 'object', borrow_owner_phi: true), # o_join = borrow_owner phi(rec1, rec1)
    val_rec(9, 'Int', 'i64'),                     # new_val = 42
    val_rec(10, 'Object', 'object'),              # opened = obj_open_take(rec1)
    val_rec(11, 'Object', 'object')               # reused = json_put_key_i64_owned(opened, 42)
  ]
  b0_ops = [
    op_rec('constant', 1, [], make_contract('i64_constant', [], 'i64', [], 'none'), value: 1),
    op_rec('object_seed', 2, [1], make_contract('obj_seed', ['i64'], 'object', ['none'], 'owned', may_fail: true, allocates: true)),
    op_rec('constant', 3, [], make_contract('i64_constant', [], 'i64', [], 'none'), value: 40),
    op_rec('container_put', 4, [2, 3], make_contract('json_put_key_i64_owned', %w[object i64], 'object', %w[consume none], 'owned', may_fail: true, allocates: true), key: 'x')
  ]
  b0_term = {
    op: MIR_OP['conditional_branch'],
    result: nil,
    operands: [0],
    attributes: { physical: make_contract('conditional_branch', ['bool'], 'void', ['none'], 'none') },
    edges: [
      { target: 1, arguments: [], representations: [], ownership: [] },
      { target: 2, arguments: [], representations: [], ownership: [] }
    ],
    origin: nil
  }
  b1_ops = [
    op_rec('borrow_field', 5, [4], make_contract('borrow_field', ['object'], 'dynamic', ['borrow'], 'borrowed'), key: 'x')
  ]
  b1_term = {
    op: MIR_OP['branch'],
    result: nil,
    operands: [],
    attributes: { physical: make_contract('branch', [], 'void', [], 'none') },
    edges: [{ target: 3, arguments: [5, 4], representations: [mir_rep_id('dynamic'), mir_rep_id('object')], ownership: [mir_own_id('borrow_view'), mir_own_id('borrow_owner')] }],
    origin: nil
  }
  b2_ops = [
    op_rec('borrow_field', 6, [4], make_contract('borrow_field', ['object'], 'dynamic', ['borrow'], 'borrowed'), key: 'x')
  ]
  b2_term = {
    op: MIR_OP['branch'],
    result: nil,
    operands: [],
    attributes: { physical: make_contract('branch', [], 'void', [], 'none') },
    edges: [{ target: 3, arguments: [6, 4], representations: [mir_rep_id('dynamic'), mir_rep_id('object')], ownership: [mir_own_id('borrow_view'), mir_own_id('borrow_owner')] }],
    origin: nil
  }
  b3_ops = [
    op_rec('end_borrow', nil, [7, 8], make_contract('end_borrow', %w[dynamic object], 'void', %w[end_borrow_view borrow], 'none')),
    op_rec('constant', 9, [], make_contract('i64_constant', [], 'i64', [], 'none'), value: 42),
    op_rec('reuse', 10, [4], make_contract('obj_open_take', ['object'], 'object', ['consume'], 'owned', proof: { kind: 'perceus_unique_dead_zero_loans' }, may_fail: true, allocates: true), entry_count: 1),
    op_rec('container_put', 11, [10, 9], make_contract('json_put_key_i64_owned', %w[object i64], 'object', %w[consume none], 'owned', may_fail: true, allocates: true), key: 'x')
  ]

  fn1_vals = [
    val_rec(0, 'Int', 'i64'),
    val_rec(1, 'Int', 'i64'),
    val_rec(2, 'Int', 'i64'),
    val_rec(3, 'Bool', 'bool'),
    val_rec(4, 'Int', 'i64')
  ]
  w_b0_ops = [
    op_rec('constant', 2, [], make_contract('i64_constant', [], 'i64', [], 'none'), value: 0),
    op_rec('binary', 3, [0, 2], make_contract('i64_less_equal', %w[i64 i64], 'bool', %w[none none], 'none'), operator: 'less_equal')
  ]
  w_b0_term = {
    op: MIR_OP['conditional_branch'],
    result: nil,
    operands: [3],
    attributes: { physical: make_contract('conditional_branch', ['bool'], 'void', ['none'], 'none') },
    edges: [
      { target: 1, arguments: [], representations: [], ownership: [] },
      { target: 2, arguments: [], representations: [], ownership: [] }
    ],
    origin: nil
  }
  w_b2_ops = [
    op_rec('call', 4, [2, 1], make_contract('call', %w[i64 i64], 'i64', %w[none none], 'none'), target: { unit: 0, id: 1 }, signature: worker_sig, tail: 'musttail')
  ]

  MIR_ENVELOPE.merge(
    scopes: base_scope_table,
    functions: [
      {
        scope: FN_SCOPE,
        target: { unit: 0, id: 0 },
        linkage: mir_link_id('external'),
        parameters: [0],
        result_type: mir_type_id('Object'),
        signature: fn0_sig,
        values: fn0_vals,
        blocks: [
          { id: 0, scope: FN_SCOPE, parameters: [], operations: b0_ops, terminator: b0_term },
          { id: 1, scope: SUB_SCOPE, parameters: [], operations: b1_ops, terminator: b1_term },
          { id: 2, scope: SUB_SCOPE, parameters: [], operations: b2_ops, terminator: b2_term },
          { id: 3, scope: FN_SCOPE, parameters: [7, 8], operations: b3_ops, terminator: ret_term([11], fn0_sig) }
        ],
        entry: 0
      },
      {
        scope: FN_SCOPE,
        target: { unit: 0, id: 1 },
        linkage: mir_link_id('linkonce_odr'),
        parameters: [0, 1],
        result_type: mir_type_id('Int'),
        signature: worker_sig,
        values: fn1_vals,
        blocks: [
          { id: 0, scope: FN_SCOPE, parameters: [], operations: w_b0_ops, terminator: w_b0_term },
          { id: 1, scope: SUB_SCOPE, parameters: [], operations: [], terminator: ret_term([1], worker_sig) },
          { id: 2, scope: SUB_SCOPE, parameters: [], operations: w_b2_ops, terminator: ret_term([4], worker_sig) }
        ],
        entry: 0
      }
    ],
    targets: [
      { target: { unit: 0, id: 0 }, symbol: 'hey_fn_reuse_join', linkage: mir_link_id('external'), signature: fn0_sig },
      { target: { unit: 0, id: 1 }, symbol: 'hey_fn_tail_worker', linkage: mir_link_id('linkonce_odr'), signature: worker_sig }
    ],
    entry: nil
  )
end

# Synthetic module 3: Nested LIFO RegionToken scopes with region-local drop before region_exit
def build_nested_regions_module
  sig = make_sig([], slot('Int', 'i64', 'none'))
  values = [
    val_rec(0, 'RegionToken', 'region_token'),
    val_rec(1, 'RegionToken', 'region_token'),
    val_rec(2, 'Int', 'i64'),
    val_rec(3, 'Value', 'dynamic'),
    val_rec(4, 'Int', 'i64')
  ]
  ops = [
    op_rec('region_enter', 0, [], make_contract('region_enter', [], 'region_token', [], 'region_token')),
    op_rec('region_enter', 1, [0], make_contract('region_enter', ['region_token'], 'region_token', ['borrow'], 'region_token')),
    op_rec('constant', 2, [], make_contract('i64_constant', [], 'i64', [], 'none'), value: 99),
    op_rec('convert', 3, [2, 1], make_contract('box_i64', %w[i64 region_token], 'dynamic', %w[none none], 'owned', allocates: true)),
    op_rec('drop', nil, [3], make_contract('drop_box', ['dynamic'], 'void', ['consume'], 'none')),
    op_rec('region_exit', nil, [1], make_contract('region_exit', ['region_token'], 'void', ['consume_region'], 'none')),
    op_rec('region_exit', nil, [0], make_contract('region_exit', ['region_token'], 'void', ['consume_region'], 'none')),
    op_rec('constant', 4, [], make_contract('i64_constant', [], 'i64', [], 'none'), value: 7)
  ]
  MIR_ENVELOPE.merge(
    scopes: base_scope_table,
    functions: [
      {
        scope: FN_SCOPE,
        target: { unit: 0, id: 0 },
        linkage: mir_link_id('external'),
        parameters: [],
        result_type: mir_type_id('Int'),
        signature: sig,
        values: values,
        blocks: [
          { id: 0, scope: FN_SCOPE, parameters: [], operations: ops, terminator: ret_term([4], sig) }
        ],
        entry: 0
      }
    ],
    targets: [{ target: { unit: 0, id: 0 }, symbol: 'hey_fn_nested_regions', linkage: mir_link_id('external'), signature: sig }],
    entry: nil
  )
end

# Synthetic module 4: Track 4 cleanup_frame (`v` + `S` unwind-shadow slots) + range_i64 + i64_modulo + fail exit
def build_cleanup_frame_range_modulo_module
  sig = make_sig([slot('Bool', 'bool', 'none')], slot('Int', 'i64', 'none'))
  values = [
    val_rec(0, 'Bool', 'bool'),
    val_rec(1, 'String', 'string16', cleanup_slot: 0),
    val_rec(2, 'Value', 'dynamic', cleanup_slot: 1),
    val_rec(3, 'Int', 'i64'),
    val_rec(4, 'Int', 'i64'),
    val_rec(5, 'Range', 'range_i64'),
    val_rec(6, 'Int', 'i64'),
    val_rec(7, 'Int', 'i64'),
    val_rec(8, 'Int', 'i64')
  ]
  b0_ops = [
    op_rec('constant', 1, [], make_contract('string16_static_constant', [], 'string16', [], 'owned', literal: { bytes: 'unwind-guarded-string-value'.bytes }), value: 'unwind-guarded-string-value'),
    op_rec('convert', 2, [1], make_contract('str_box', ['string16'], 'dynamic', ['borrow'], 'owned', allocates: true)),
    op_rec('constant', 3, [], make_contract('i64_constant', [], 'i64', [], 'none'), value: 10),
    op_rec('constant', 4, [], make_contract('i64_constant', [], 'i64', [], 'none'), value: 17),
    op_rec('binary', 5, [3, 4], make_contract('range_closed_i64', %w[i64 i64], 'range_i64', %w[none none], 'none', proof: { kind: 'counted_range_i64' }), operator: 'range_closed'),
    op_rec('length', 6, [5], make_contract('range_length_i64', ['range_i64'], 'i64', ['none'], 'none')),
    op_rec('constant', 7, [], make_contract('i64_constant', [], 'i64', [], 'none'), value: 5),
    op_rec('binary', 8, [4, 7], make_contract('i64_modulo', %w[i64 i64], 'i64', %w[none none], 'none', proof: { kind: 'int_modulo_safe', result: { empty: false, min: 0, max: 4 } }), operator: 'modulo')
  ]
  b0_term = {
    op: MIR_OP['conditional_branch'],
    result: nil,
    operands: [0],
    attributes: { physical: make_contract('conditional_branch', ['bool'], 'void', ['none'], 'none') },
    edges: [
      { target: 1, arguments: [], representations: [], ownership: [] },
      { target: 2, arguments: [], representations: [], ownership: [] }
    ],
    origin: nil
  }
  b1_ops = [
    op_rec('drop', nil, [2], make_contract('drop_box', ['dynamic'], 'void', ['consume'], 'none')),
    op_rec('drop', nil, [1], make_contract('drop_str', ['string16'], 'void', ['consume'], 'none'))
  ]
  b2_term = {
    op: MIR_OP['fail'],
    result: nil,
    operands: [2],
    attributes: { physical: make_contract('fail_borrowed', ['dynamic'], 'void', ['borrow'], 'none', may_fail: true) },
    edges: [],
    origin: nil
  }
  cleanup_frame = {
    enabled: true,
    count: 2,
    kinds: 'Sv',
    slots: [
      { slot_id: 0, tag: 'S', representation: mir_rep_id('string16') },
      { slot_id: 1, tag: 'v', representation: mir_rep_id('dynamic') }
    ]
  }
  MIR_ENVELOPE.merge(
    scopes: base_scope_table,
    functions: [
      {
        scope: FN_SCOPE,
        target: { unit: 0, id: 0 },
        linkage: mir_link_id('external'),
        parameters: [0],
        result_type: mir_type_id('Int'),
        signature: sig,
        cleanup_frame: cleanup_frame,
        values: values,
        blocks: [
          { id: 0, scope: FN_SCOPE, parameters: [], operations: b0_ops, terminator: b0_term },
          { id: 1, scope: SUB_SCOPE, parameters: [], operations: b1_ops, terminator: ret_term([8], sig) },
          { id: 2, scope: SUB_SCOPE, parameters: [], operations: [], terminator: b2_term }
        ],
        entry: 0
      }
    ],
    targets: [{ target: { unit: 0, id: 0 }, symbol: 'hey_fn_cf_range_mod', linkage: mir_link_id('external'), signature: sig }],
    entry: nil
  )
end

rows = []
record_case = lambda do |name, kind, &blk|
  row = { name: name, kind: kind, passed: false }
  begin
    blk.call(row)
    row[:passed] = true
  rescue => e
    row[:failure] = e.message
  end
  puts JSON.generate(row)
  rows << row
end

# --- Real Source Fixtures Through resolve-source -> emit-hir -> lower-mir -> plan-mir -> own-mir -> verify-mir ---
SOURCE_FIXTURES = %w[
  local_chain local_bool local_snapshot arithmetic boolean float
  dynamic_parameter branch_merge while_sum branch_early_return
  branch_nested_local_call short_circuit dynamic_comparison
  intermediate_overflow huge_exact_integer negate_minimum
].freeze

SOURCE_FIXTURES.each do |fname|
  record_case.call("source_fixture_#{fname}", 'positive_source') do |row|
    src = File.join(ROOT, 'test/fixtures/compiler/real_ir_correction', "#{fname}.jyt")
    adm = File.join(OUT, "src_#{fname}.admitted.json")
    hir = File.join(OUT, "src_#{fname}.hir.json")
    mir = File.join(OUT, "src_#{fname}.mir.json")
    phy = File.join(OUT, "src_#{fname}.phys.json")
    own = File.join(OUT, "src_#{fname}.own.json")
    ver = File.join(OUT, "src_#{fname}.verified.json")

    [
      ['resolve-source', src, adm],
      ['emit-hir', adm, hir],
      ['lower-mir', hir, mir],
      ['plan-mir', mir, phy],
      ['own-mir', phy, own],
      ['verify-mir', own, ver]
    ].each do |phase, inp, outp|
      _, err, st = run_phase(phase, inp, outp)
      need(st.success?, "#{fname} failed at #{phase}: #{err}")
    end
    verified = JSON.parse(File.read(ver))
    need(verified['executable_verified'] == true, "verified #{fname} must publish executable_verified: true")
    row[:functions] = verified['functions'].length
  end
end

# --- Verifier failures name the function and the source location of the rejected operation ---
record_case.call("verifier_rejection_names_function_and_source_line", "location") do |row|
  own = JSON.parse(File.read(File.join(OUT, "src_arithmetic.own.json")))
  fn = own["functions"].find { |f| f["blocks"].any? { |b| b["operations"].any? { |o| o.dig("attributes", "physical", "pop_id") == mir_pop_id("i64_add") } } }
  need(!fn.nil?, "arithmetic fixture must lower one raw i64_add")
  add_op = fn["blocks"].flat_map { |b| b["operations"] }.find { |o| o.dig("attributes", "physical", "pop_id") == mir_pop_id("i64_add") }
  add_op["attributes"]["physical"]["proof"]["result"] = { "empty" => false, "min" => 0, "max" => 0 }
  symbol = own["targets"].find { |t| t["target"] == fn["target"] }["symbol"]
  in_path = File.join(OUT, "located_forged_add.json")
  File.write(in_path, JSON.generate(own))
  _, err, st = run_phase("verify-mir", in_path, File.join(OUT, "located_forged_add.verified.json"))
  message = parse_error_message(err).to_s
  row[:message] = message
  need(!st.success? && parse_error_code(err) == "verify_unproved_i64_arithmetic", "forged i64_add proof must be refused: #{err}")
  need(message.include?(symbol), "rejection must name function #{symbol}: #{message.inspect}")
  need(message.include?("binary"), "rejection must name the rejected operation: #{message.inspect}")
  need(message.include?("arithmetic.jyt:2"), "rejection must name the source line arithmetic.jyt:2: #{message.inspect}") # NOT-A-CITATION: expected verifier diagnostic substring
end

# --- Counted-loop array element bound read through a checked dynamic->Int conversion ---
record_case.call("counted_loop_array_element_bound_recomputed", "positive_source") do |row|
  src = File.join(ROOT, "test/fixtures/compiler/counted_loop_array_tally.jyt")
  paths = %w[adm hir mir phys own ver].to_h { |k| [k, File.join(OUT, "tally.#{k}.json")] }
  [
    ["resolve-source", src, paths["adm"]], ["emit-hir", paths["adm"], paths["hir"]], ["lower-mir", paths["hir"], paths["mir"]],
    ["plan-mir", paths["mir"], paths["phys"]], ["own-mir", paths["phys"], paths["own"]], ["verify-mir", paths["own"], paths["ver"]]
  ].each do |phase, inp, outp|
    _, err, st = run_phase(phase, inp, outp)
    need(st.success?, "counted_loop_array_tally failed at #{phase}: #{err}")
  end
  # Negative control: widen the specialized worker trip-count seed to all of i64. The stale
  # physical proof still claims [1, 2^31]; the verifier must recompute and refuse it.
  own = JSON.parse(File.read(paths["own"]))
  widened = 0
  own["functions"].each do |fn|
    next unless fn["worker_of"]
    raw_add = fn["blocks"].any? { |b| b["operations"].any? { |o| o.dig("attributes", "physical", "pop_id") == mir_pop_id("i64_add") && o.dig("attributes", "physical", "proof", "result", "max") == 2_147_483_648 } }
    next unless raw_add
    fn["parameters"].each do |pid|
      v = fn["values"][pid]
      next unless v["seed_range"] && v["seed_range"]["max"] == 2_147_483_647
      v["seed_range"] = { "empty" => false, "min" => -(1 << 63), "max" => (1 << 63) - 1 }
      widened += 1
    end
  end
  need(widened.positive?, "expected an i32-seeded worker proving its element add raw")
  bad = File.join(OUT, "tally.widened.json")
  File.write(bad, JSON.generate(own))
  _, err, st = run_phase("verify-mir", bad, File.join(OUT, "tally.widened.ver.json"))
  need(!st.success? && parse_error_code(err) == "verify_unproved_i64_arithmetic", "widened seed must refute the counted bound: #{err}")
  row[:widened_seeds] = widened
end

# --- Positive Baseline Modules ---
g_scalar = Graph.new
a = g_scalar.int(20)
b = g_scalar.int(22)
sum = g_scalar.binary('add', a, b)
g_scalar.ret(sum)
scalar_mod = plan_and_own('pos_scalar', [g_scalar])

g_ovf = Graph.new
max64 = g_ovf.int((1 << 63) - 1)
one = g_ovf.int(1)
big = g_ovf.binary('add', max64, one)
back = g_ovf.binary('subtract', big, one)
g_ovf.ret(back)
ovf_mod = plan_and_own('pos_overflow', [g_ovf])

g_loop = Graph.new
cond = g_loop.parameter('Bool')
init = g_loop.int(0)
hdr = g_loop.block
body = g_loop.block
ext = g_loop.block
phi = g_loop.phi(hdr)
step = g_loop.int(1, body)
nxt = g_loop.binary('add', phi, step, body)
g_loop.edge(0, hdr, [init])
g_loop.branch(hdr, cond, body, ext)
g_loop.edge(body, hdr, [nxt])
g_loop.ret(phi, ext)
loop_mod = plan_and_own('pos_loop', [g_loop])

str_mod = build_string16_borrow_escape_module(consuming_callee: true)
reuse_mod = build_record_reuse_and_musttail_module
region_mod = build_nested_regions_module
cf_mod = build_cleanup_frame_range_modulo_module

[
  ['positive_scalar_arithmetic', scalar_mod],
  ['positive_overflow_extract', ovf_mod],
  ['positive_loop_ownership', loop_mod],
  ['positive_string16_borrow_escape', str_mod],
  ['positive_record_reuse_and_musttail', reuse_mod],
  ['positive_nested_regions', region_mod],
  ['positive_cleanup_frame_range_modulo', cf_mod]
].each do |name, mod|
  record_case.call(name, 'positive') do |row|
    in_path = File.join(OUT, "#{name}.in.json")
    out_path = File.join(OUT, "#{name}.verified.json")
    File.write(in_path, JSON.generate(mod))
    _, stderr, st = run_phase('verify-mir', in_path, out_path)
    need(st.success? && File.exist?(out_path), "expected positive verify-mir pass: #{stderr}")
    verified = JSON.parse(File.read(out_path))
    need(verified['executable_verified'] == true, 'verified module must publish executable_verified: true')
    row[:exit] = st.exitstatus
  end
end

# --- Unlowered Semantic MIR Refusal on BOTH verify-mir AND emit-llvm ---
record_case.call('reject_unlowered_semantic_mir_in_verify_and_emit_llvm', 'boundary') do |row|
  g_unlowered = Graph.new
  x = g_unlowered.int(10)
  y = g_unlowered.int(32)
  z = g_unlowered.binary('add', x, y)
  g_unlowered.ret(z)
  semantic_mir = MIR_ENVELOPE.merge(
    scopes: Graph.module_scopes([g_unlowered]),
    functions: [g_unlowered.fn],
    targets: [{ target: g_unlowered.fn[:target], signature: nil, symbol: 'hey_fn_u0_f0' }],
    entry: nil
  )
  sem_path = File.join(OUT, 'semantic_unlowered.mir.json')
  ver_out = File.join(OUT, 'semantic_unlowered.verified.json')
  ll_out = File.join(OUT, 'semantic_unlowered.ll')
  File.write(sem_path, JSON.generate(semantic_mir))

  _, err_v, st_v = run_phase('verify-mir', sem_path, ver_out)
  need([1, 70].include?(st_v.exitstatus) && !File.exist?(ver_out), "verify-mir must exit non-zero with no output on semantic MIR: #{err_v}")

  _, err_l, st_l = run_phase('emit-llvm', sem_path, ll_out)
  need([1, 70].include?(st_l.exitstatus) && !File.exist?(ll_out), "emit-llvm must exit non-zero with no output on semantic MIR: #{err_l}")
  row[:verify_code] = parse_error_code(err_v)
  row[:emit_code] = parse_error_code(err_l)
  need(!row[:emit_code].nil?, 'emit-llvm must report structured JytMirVerify error code')
end

# --- Cleanup-Slot & borrow_owner_phi Flavor Soundness Refusals ---
record_case.call('reject_forged_cleanup_slot_and_borrow_owner_phi_flavors', 'negative_control_extra') do |row|
  assert_refused = lambda do |label, mod, expected_code|
    in_p = File.join(OUT, "cf_flavor_#{label}.in.json")
    ver_p = File.join(OUT, "cf_flavor_#{label}.verified.json")
    ll_p = File.join(OUT, "cf_flavor_#{label}.ll")
    File.write(in_p, JSON.generate(mod))
    _, err_v, st_v = run_phase('verify-mir', in_p, ver_p)
    need([1, 70].include?(st_v.exitstatus) && !File.exist?(ver_p), "verify-mir must reject #{label}: #{err_v}")
    need(parse_error_code(err_v) == expected_code, "expected #{expected_code} on #{label}, got #{parse_error_code(err_v).inspect} (#{err_v.strip})")
    _, err_l, st_l = run_phase('emit-llvm', in_p, ll_p)
    need([1, 70].include?(st_l.exitstatus) && !File.exist?(ll_p) && parse_error_code(err_l) == expected_code, "emit-llvm must reject #{label}: #{err_l}")
  end

  # 1. Forged cleanup_slot: 0 on borrow_owner_phi block parameter
  m_owner_phi = deep_copy(reuse_mod)
  fn_op = m_owner_phi['functions'][0]
  fn_op['cleanup_frame'] = {
    enabled: true, count: 1, kinds: 'v',
    slots: [{ slot_id: 0, tag: 'v', representation: mir_rep_id('object') }]
  }
  fn_op['values'][8]['borrow_owner_phi'] = true
  fn_op['values'][8]['cleanup_slot'] = 0
  assert_refused.call('owner_phi_cslot', m_owner_phi, 'verify_representation_mismatch')

  # 2. Forged cleanup_slot: 0 on borrowed view value
  m_view = deep_copy(str_mod)
  fn_vw = m_view['functions'][0]
  fn_vw['cleanup_frame'] = {
    enabled: true, count: 1, kinds: 'S',
    slots: [{ slot_id: 0, tag: 'S', representation: mir_rep_id('string16') }]
  }
  fn_vw['values'][3]['cleanup_slot'] = 0
  assert_refused.call('view_cslot', m_view, 'verify_representation_mismatch')

  # 3. Forged cleanup_slot: 0 when cleanup_frame is disabled
  m_dis = deep_copy(cf_mod)
  m_dis['functions'][0]['cleanup_frame'] = { enabled: false, count: 0, kinds: '', slots: [] }
  assert_refused.call('disabled_frame_cslot', m_dis, 'verify_representation_mismatch')

  # 4. Forged cleanup_slot: 0 when cleanup_frame is absent
  m_abs = deep_copy(str_mod)
  m_abs['functions'][0]['values'][0]['cleanup_slot'] = 0
  assert_refused.call('absent_frame_cslot', m_abs, 'verify_representation_mismatch')

  # 5. Forged borrow_owner_phi: true on an owned root value
  m_bop = deep_copy(cf_mod)
  m_bop['functions'][0]['values'][1]['borrow_owner_phi'] = true
  assert_refused.call('owned_marked_borrow_owner_phi', m_bop, 'verify_representation_mismatch')

  row[:checked] = 5
end

# --- POP_STR_SLICE Result Ownership & OP_REUSE Closed Borrowed-Tail Refusals ---
record_case.call('reject_forged_str_slice_owned_and_reuse_closed_borrowed_tail', 'negative_control_extra') do |row|
  res_sig = make_sig([], slot('String', 'string16', 'owned'))
  targets = [{ target: { unit: 0, id: 0 }, symbol: 'hey_fn_slice_reuse_guard', linkage: mir_link_id('external'), signature: res_sig }]

  # 1. Forged POP_STR_SLICE claiming OWN_OWNED result
  forged_slice = MIR_ENVELOPE.merge(
    scopes: base_scope_table,
    functions: [
      {
        scope: FN_SCOPE, target: { unit: 0, id: 0 }, linkage: mir_link_id('external'),
        parameters: [], result_type: mir_type_id('String'), signature: res_sig,
        values: [
          val_rec(0, 'String', 'string16'),
          val_rec(1, 'Int', 'i64'),
          val_rec(2, 'Int', 'i64'),
          val_rec(3, 'String', 'string16')
        ],
        blocks: [
          {
            id: 0, scope: FN_SCOPE, parameters: [],
            operations: [
              op_rec('constant', 0, [], make_contract('string16_static_constant', [], 'string16', [], 'owned', literal: { bytes: '0123456789abcdef'.bytes }), value: '0123456789abcdef'),
              op_rec('constant', 1, [], make_contract('i64_constant', [], 'i64', [], 'none'), value: 1),
              op_rec('constant', 2, [], make_contract('i64_constant', [], 'i64', [], 'none'), value: 4),
              op_rec('slice', 3, [0, 1, 2], make_contract('str_slice', %w[string16 i64 i64], 'string16', %w[borrow none none], 'owned', may_fail: true)),
              op_rec('drop', nil, [0], make_contract('drop_str', ['string16'], 'void', ['consume'], 'none'))
            ],
            terminator: ret_term([3], res_sig)
          }
        ],
        entry: 0
      }
    ],
    targets: targets, entry: nil
  )
  s_in = File.join(OUT, 'forged_str_slice_owned.in.json')
  s_ver = File.join(OUT, 'forged_str_slice_owned.ver.json')
  s_ll = File.join(OUT, 'forged_str_slice_owned.ll')
  File.write(s_in, JSON.generate(forged_slice))
  _, err_sv, st_sv = run_phase('verify-mir', s_in, s_ver)
  need([1, 70].include?(st_sv.exitstatus) && !File.exist?(s_ver) && parse_error_code(err_sv) == 'verify_representation_mismatch',
       "forged POP_STR_SLICE with OWN_OWNED must be refused: #{err_sv}")
  _, err_sl, st_sl = run_phase('emit-llvm', s_in, s_ll)
  need([1, 70].include?(st_sl.exitstatus) && !File.exist?(s_ll) && parse_error_code(err_sl) == 'verify_representation_mismatch',
       "emit-llvm must refuse forged POP_STR_SLICE with OWN_OWNED: #{err_sl}")

  # 2. Differential positive + negative control for OP_REUSE borrowing a closed view tail operand
  build_reuse_tail_mod = lambda do |close_before_reuse|
    eb_op = op_rec('end_borrow', nil, [4, 1], make_contract('end_borrow', %w[string16 string16], 'void', %w[end_borrow_view borrow], 'none'))
    ru_op = op_rec('reuse', 5, [0, 4], make_contract('str_append_owned', %w[string16 string16], 'string16', %w[consume borrow], 'owned', proof: { kind: 'perceus_unique_dead_zero_loans' }, may_fail: true, allocates: true), operator: 'add')
    tail_seq = close_before_reuse ? [eb_op, ru_op] : [ru_op, eb_op]
    MIR_ENVELOPE.merge(
      scopes: base_scope_table,
      functions: [
        {
          scope: FN_SCOPE, target: { unit: 0, id: 0 }, linkage: mir_link_id('external'),
          parameters: [], result_type: mir_type_id('String'), signature: res_sig,
          values: [
            val_rec(0, 'String', 'string16'),
            val_rec(1, 'String', 'string16'),
            val_rec(2, 'Int', 'i64'),
            val_rec(3, 'Int', 'i64'),
            val_rec(4, 'String', 'string16', owner: 1),
            val_rec(5, 'String', 'string16')
          ],
          blocks: [
            {
              id: 0, scope: FN_SCOPE, parameters: [],
              operations: [
                op_rec('constant', 0, [], make_contract('string16_inline_constant', [], 'string16', [], 'owned', literal: { bytes: 'head-'.bytes })),
                op_rec('constant', 1, [], make_contract('string16_static_constant', [], 'string16', [], 'owned', literal: { bytes: '0123456789abcdef'.bytes }), value: '0123456789abcdef'),
                op_rec('constant', 2, [], make_contract('i64_constant', [], 'i64', [], 'none'), value: 2),
                op_rec('constant', 3, [], make_contract('i64_constant', [], 'i64', [], 'none'), value: 5),
                op_rec('borrow_slice', 4, [1, 2, 3], make_contract('borrow_slice', %w[string16 i64 i64], 'string16', %w[borrow none none], 'borrowed')),
                *tail_seq,
                op_rec('drop', nil, [1], make_contract('drop_str', ['string16'], 'void', ['consume'], 'none'))
              ],
              terminator: ret_term([5], res_sig)
            }
          ],
          entry: 0
        }
      ],
      targets: targets, entry: nil
    )
  end

  ok_in = File.join(OUT, 'reuse_open_tail.in.json')
  ok_ver = File.join(OUT, 'reuse_open_tail.ver.json')
  File.write(ok_in, JSON.generate(build_reuse_tail_mod.call(false)))
  _, err_ok, st_ok = run_phase('verify-mir', ok_in, ok_ver)
  need(st_ok.success? && File.exist?(ok_ver), "positive OP_REUSE with open borrowed view tail must pass: #{err_ok}")

  bad_in = File.join(OUT, 'reuse_closed_tail.in.json')
  bad_ver = File.join(OUT, 'reuse_closed_tail.ver.json')
  bad_ll = File.join(OUT, 'reuse_closed_tail.ll')
  File.write(bad_in, JSON.generate(build_reuse_tail_mod.call(true)))
  _, err_bv, st_bv = run_phase('verify-mir', bad_in, bad_ver)
  need([1, 70].include?(st_bv.exitstatus) && !File.exist?(bad_ver) && parse_error_code(err_bv) == 'verify_loan_outlives_owner',
       "OP_REUSE with closed borrowed-view tail operand must be refused: #{err_bv}")
  _, err_bl, st_bl = run_phase('emit-llvm', bad_in, bad_ll)
  need([1, 70].include?(st_bl.exitstatus) && !File.exist?(bad_ll) && parse_error_code(err_bl) == 'verify_loan_outlives_owner',
       "emit-llvm must refuse OP_REUSE with closed borrowed-view tail operand: #{err_bl}")

  row[:checked] = 3
end

# --- Pass 8B Findings 5.1-5.4 Verifier Soundness Negative Controls ---
record_case.call('reject_p8b_borrow_owner_phi_subview_allocates_provenance_and_cslot_forgeries', 'negative_control_extra') do |row|
  assert_p8b_refused = lambda do |label, mod, expected_code|
    in_p = File.join(OUT, "p8b_#{label}.in.json")
    ver_p = File.join(OUT, "p8b_#{label}.verified.json")
    ll_p = File.join(OUT, "p8b_#{label}.ll")
    File.write(in_p, JSON.generate(mod))
    _, err_v, st_v = run_phase('verify-mir', in_p, ver_p)
    need([1, 70].include?(st_v.exitstatus) && !File.exist?(ver_p), "verify-mir must reject #{label}: #{err_v}")
    need(parse_error_code(err_v) == expected_code, "expected #{expected_code} on #{label}, got #{parse_error_code(err_v).inspect} (#{err_v.strip})")
    _, err_l, st_l = run_phase('emit-llvm', in_p, ll_p)
    need([1, 70].include?(st_l.exitstatus) && !File.exist?(ll_p) && parse_error_code(err_l) == expected_code, "emit-llvm must reject #{label}: #{err_l}")
  end

  # 5.1a: Missing borrow_owner_phi: true on an OWN_BORROW_OWNER block parameter
  m_51a = deep_copy(reuse_mod)
  m_51a['functions'][0]['values'][8].delete('borrow_owner_phi')
  assert_p8b_refused.call('missing_borrow_owner_phi_tag', m_51a, 'verify_representation_mismatch')

  # 5.1b: Dropping backing root v4 while vfl_borrowed_owner_phi v8 remains live for a subsequent borrow_field
  m_51b = deep_copy(reuse_mod)
  fn_51b = m_51b['functions'][0]
  fn_51b['values'][10] = val_rec(10, 'Value', 'dynamic', owner: 8)
  fn_51b['values'][11] = val_rec(11, 'Object', 'object')
  fn_51b['blocks'][3]['operations'] = [
    op_rec('end_borrow', nil, [7, 8], make_contract('end_borrow', %w[dynamic object], 'void', %w[end_borrow_view borrow], 'none')),
    op_rec('drop', nil, [4], make_contract('drop_box', ['object'], 'void', ['consume'], 'none')),
    op_rec('borrow_field', 10, [8], make_contract('borrow_field', ['object'], 'dynamic', ['borrow'], 'borrowed'), key: 'x'),
    op_rec('end_borrow', nil, [10, 8], make_contract('end_borrow', %w[dynamic object], 'void', %w[end_borrow_view borrow], 'none')),
    op_rec('constant', 9, [], make_contract('i64_constant', [], 'i64', [], 'none'), value: 1),
    op_rec('object_seed', 11, [9], make_contract('obj_seed', ['i64'], 'object', ['none'], 'owned', may_fail: true, allocates: true))
  ]
  fn_51b['blocks'][3]['terminator'] = ret_term([11], make_sig([slot('Bool', 'bool', 'none')], slot('Object', 'object', 'owned')))
  assert_p8b_refused.call('drop_backing_root_while_owner_phi_live', m_51b, 'verify_loan_outlives_owner')

  # 5.1c: Sub-view borrowed from parent view where root owner is dropped while sub-view remains open
  s_sig = make_sig([], slot('Int', 'i64', 'none'))
  s_targets = [{ target: { unit: 0, id: 0 }, symbol: 'hey_fn_p8b_subview', linkage: mir_link_id('external'), signature: s_sig }]
  m_51c = MIR_ENVELOPE.merge(
    scopes: base_scope_table,
    functions: [
      {
        scope: FN_SCOPE, target: { unit: 0, id: 0 }, linkage: mir_link_id('external'),
        parameters: [], result_type: mir_type_id('Int'), signature: s_sig,
        values: [
          val_rec(0, 'String', 'string16'),
          val_rec(1, 'Int', 'i64'),
          val_rec(2, 'Int', 'i64'),
          val_rec(3, 'String', 'string16', owner: 0),
          val_rec(4, 'String', 'string16', owner: 3),
          val_rec(5, 'Int', 'i64')
        ],
        blocks: [
          {
            id: 0, scope: FN_SCOPE, parameters: [],
            operations: [
              op_rec('constant', 0, [], make_contract('string16_static_constant', [], 'string16', [], 'owned', literal: { bytes: '0123456789abcdef'.bytes }), value: '0123456789abcdef'),
              op_rec('constant', 1, [], make_contract('i64_constant', [], 'i64', [], 'none'), value: 1),
              op_rec('constant', 2, [], make_contract('i64_constant', [], 'i64', [], 'none'), value: 4),
              op_rec('borrow_slice', 3, [0, 1, 2], make_contract('borrow_slice', %w[string16 i64 i64], 'string16', %w[borrow none none], 'borrowed')),
              op_rec('borrow_slice', 4, [3, 1, 1], make_contract('borrow_slice', %w[string16 i64 i64], 'string16', %w[borrow none none], 'borrowed')),
              op_rec('drop', nil, [0], make_contract('drop_str', ['string16'], 'void', ['consume'], 'none')),
              op_rec('length', 5, [4], make_contract('str_len', ['string16'], 'i64', ['borrow'], 'none')),
              op_rec('end_borrow', nil, [4, 3], make_contract('end_borrow', %w[string16 string16], 'void', %w[end_borrow_view borrow], 'none')),
              op_rec('end_borrow', nil, [3, 0], make_contract('end_borrow', %w[string16 string16], 'void', %w[end_borrow_view borrow], 'none'))
            ],
            terminator: ret_term([5], s_sig)
          }
        ],
        entry: 0
      }
    ],
    targets: s_targets, entry: nil
  )
  assert_p8b_refused.call('subview_backing_root_dropped', m_51c, 'verify_loan_outlives_owner')

  # 5.1d: region_exit while borrow_owner_phi backed by region-born owner remains live
  m_51d = MIR_ENVELOPE.merge(
    scopes: base_scope_table,
    functions: [
      {
        scope: FN_SCOPE, target: { unit: 0, id: 0 }, linkage: mir_link_id('external'),
        parameters: [], result_type: mir_type_id('Int'), signature: s_sig,
        values: [
          val_rec(0, 'RegionToken', 'region_token'),
          val_rec(1, 'Int', 'i64'),
          val_rec(2, 'Object', 'object'),
          val_rec(3, 'Object', 'object', borrow_owner_phi: true),
          val_rec(4, 'Value', 'dynamic', owner: 3)
        ],
        blocks: [
          {
            id: 0, scope: FN_SCOPE, parameters: [],
            operations: [
              op_rec('region_enter', 0, [], make_contract('region_enter', [], 'region_token', [], 'region_token')),
              op_rec('constant', 1, [], make_contract('i64_constant', [], 'i64', [], 'none'), value: 1),
              op_rec('object_seed', 2, [1], make_contract('obj_seed', ['i64'], 'object', ['none'], 'owned', may_fail: true, allocates: true))
            ],
            terminator: {
              op: MIR_OP['branch'], result: nil, operands: [],
              attributes: { physical: make_contract('branch', [], 'void', [], 'none') },
              edges: [{ target: 1, arguments: [2], representations: [mir_rep_id('object')], ownership: [mir_own_id('borrow_owner')] }],
              origin: nil
            }
          },
          {
            id: 1, scope: SUB_SCOPE, parameters: [3],
            operations: [
              op_rec('drop', nil, [2], make_contract('drop_box', ['object'], 'void', ['consume'], 'none')),
              op_rec('region_exit', nil, [0], make_contract('region_exit', ['region_token'], 'void', ['consume_region'], 'none')),
              op_rec('borrow_field', 4, [3], make_contract('borrow_field', ['object'], 'dynamic', ['borrow'], 'borrowed'), key: 'x'),
              op_rec('end_borrow', nil, [4, 3], make_contract('end_borrow', %w[dynamic object], 'void', %w[end_borrow_view borrow], 'none'))
            ],
            terminator: ret_term([1], s_sig)
          }
        ],
        entry: 0
      }
    ],
    targets: s_targets, entry: nil
  )
  assert_p8b_refused.call('region_exit_while_owner_phi_live', m_51d, 'verify_loan_outlives_owner')

  # 5.2a: Forged allocates: false on OP_TO_OWNED
  m_52a = deep_copy(str_mod)
  to_owned_op = m_52a['functions'][0]['blocks'][0]['operations'].find { |op| op['op'] == MIR_OP['to_owned'] }
  to_owned_op['attributes']['physical']['effects']['allocates'] = false
  assert_p8b_refused.call('forged_to_owned_allocates_false', m_52a, 'verify_representation_mismatch')

  # 5.2b: Forged allocates: false on group-3 allocating helper (str_box)
  m_52b = deep_copy(cf_mod)
  box_op = m_52b['functions'][0]['blocks'][0]['operations'].find { |op| op['op'] == MIR_OP['convert'] }
  box_op['attributes']['physical']['effects']['allocates'] = false
  assert_p8b_refused.call('forged_str_box_allocates_false', m_52b, 'verify_representation_mismatch')

  # 5.2c: Forged allocates: false on OP_REUSE
  m_52c = deep_copy(reuse_mod)
  ru_op = m_52c['functions'][0]['blocks'][3]['operations'].find { |op| op['op'] == MIR_OP['reuse'] }
  ru_op['attributes']['physical']['effects']['allocates'] = false
  assert_p8b_refused.call('forged_reuse_allocates_false', m_52c, 'verify_representation_mismatch')

  # 5.3a: Unfused OP_SLICE (POP_STR_SLICE with OWN_BORROWED) where owner is dropped before end_borrow
  m_53a = MIR_ENVELOPE.merge(
    scopes: base_scope_table,
    functions: [
      {
        scope: FN_SCOPE, target: { unit: 0, id: 0 }, linkage: mir_link_id('external'),
        parameters: [], result_type: mir_type_id('Int'), signature: s_sig,
        values: [
          val_rec(0, 'String', 'string16'),
          val_rec(1, 'Int', 'i64'),
          val_rec(2, 'Int', 'i64'),
          val_rec(3, 'String', 'string16', owner: 0),
          val_rec(4, 'Int', 'i64')
        ],
        blocks: [
          {
            id: 0, scope: FN_SCOPE, parameters: [],
            operations: [
              op_rec('constant', 0, [], make_contract('string16_static_constant', [], 'string16', [], 'owned', literal: { bytes: '0123456789abcdef'.bytes }), value: '0123456789abcdef'),
              op_rec('constant', 1, [], make_contract('i64_constant', [], 'i64', [], 'none'), value: 1),
              op_rec('constant', 2, [], make_contract('i64_constant', [], 'i64', [], 'none'), value: 4),
              op_rec('slice', 3, [0, 1, 2], make_contract('str_slice', %w[string16 i64 i64], 'string16', %w[borrow none none], 'borrowed', may_fail: true)),
              op_rec('drop', nil, [0], make_contract('drop_str', ['string16'], 'void', ['consume'], 'none')),
              op_rec('length', 4, [3], make_contract('str_len', ['string16'], 'i64', ['borrow'], 'none')),
              op_rec('end_borrow', nil, [3, 0], make_contract('end_borrow', %w[string16 string16], 'void', %w[end_borrow_view borrow], 'none'))
            ],
            terminator: ret_term([4], s_sig)
          }
        ],
        entry: 0
      }
    ],
    targets: s_targets, entry: nil
  )
  assert_p8b_refused.call('str_slice_owner_dropped_early', m_53a, 'verify_loan_outlives_owner')

  # 5.3b: Forged val.owner on an owned root value
  m_53b = deep_copy(cf_mod)
  m_53b['functions'][0]['values'][2]['owner'] = 1
  assert_p8b_refused.call('forged_owner_on_owned_root', m_53b, 'verify_loan_outlives_owner')

  # 5.4a: Direct OWN_CONSUME of a vfl_alias (OP_CONVERT with OWN_ALIAS)
  m_54a = MIR_ENVELOPE.merge(
    scopes: base_scope_table,
    functions: [
      {
        scope: FN_SCOPE, target: { unit: 0, id: 0 }, linkage: mir_link_id('external'),
        parameters: [], result_type: mir_type_id('Int'), signature: s_sig,
        values: [
          val_rec(0, 'Int', 'i64'),
          val_rec(1, 'Object', 'object'),
          val_rec(2, 'Value', 'dynamic')
        ],
        blocks: [
          {
            id: 0, scope: FN_SCOPE, parameters: [],
            operations: [
              op_rec('constant', 0, [], make_contract('i64_constant', [], 'i64', [], 'none'), value: 1),
              op_rec('object_seed', 1, [0], make_contract('obj_seed', ['i64'], 'object', ['none'], 'owned', may_fail: true, allocates: true)),
              op_rec('convert', 2, [1], make_contract('object_as_dynamic', ['object'], 'dynamic', ['borrow'], 'alias')),
              op_rec('drop', nil, [2], make_contract('drop_box', ['dynamic'], 'void', ['consume'], 'none'))
            ],
            terminator: ret_term([0], s_sig)
          }
        ],
        entry: 0
      }
    ],
    targets: s_targets, entry: nil
  )
  assert_p8b_refused.call('direct_consume_of_alias', m_54a, 'verify_borrowed_consume')

  # 5.4b: Direct OWN_TRANSFER of a vfl_alias across CFG edge
  m_54b = MIR_ENVELOPE.merge(
    scopes: base_scope_table,
    functions: [
      {
        scope: FN_SCOPE, target: { unit: 0, id: 0 }, linkage: mir_link_id('external'),
        parameters: [], result_type: mir_type_id('Int'), signature: s_sig,
        values: [
          val_rec(0, 'Int', 'i64'),
          val_rec(1, 'Object', 'object'),
          val_rec(2, 'Value', 'dynamic'),
          val_rec(3, 'Value', 'dynamic')
        ],
        blocks: [
          {
            id: 0, scope: FN_SCOPE, parameters: [],
            operations: [
              op_rec('constant', 0, [], make_contract('i64_constant', [], 'i64', [], 'none'), value: 1),
              op_rec('object_seed', 1, [0], make_contract('obj_seed', ['i64'], 'object', ['none'], 'owned', may_fail: true, allocates: true)),
              op_rec('convert', 2, [1], make_contract('object_as_dynamic', ['object'], 'dynamic', ['borrow'], 'alias'))
            ],
            terminator: {
              op: MIR_OP['branch'], result: nil, operands: [],
              attributes: { physical: make_contract('branch', [], 'void', [], 'none') },
              edges: [{ target: 1, arguments: [2], representations: [mir_rep_id('dynamic')], ownership: [mir_own_id('transfer')] }],
              origin: nil
            }
          },
          {
            id: 1, scope: SUB_SCOPE, parameters: [3],
            operations: [
              op_rec('drop', nil, [3], make_contract('drop_box', ['dynamic'], 'void', ['consume'], 'none'))
            ],
            terminator: ret_term([0], s_sig)
          }
        ],
        entry: 0
      }
    ],
    targets: s_targets, entry: nil
  )
  assert_p8b_refused.call('direct_transfer_of_alias', m_54b, 'verify_borrowed_consume')

  # 5.4c: cleanup_frame enabled with live heap-owning credit lacking cleanup_slot across may_fail op
  m_54c = deep_copy(cf_mod)
  fn_54c = m_54c['functions'][0]
  fn_54c['values'][2].delete('cleanup_slot')
  fn_54c['values'] << val_rec(9, 'Int', 'i64')
  fn_54c['blocks'][0]['operations'] << op_rec('length', 9, [2], make_contract('json_len', ['dynamic'], 'i64', ['borrow'], 'none', may_fail: true))
  fn_54c['blocks'][2]['operations'] = [
    op_rec('drop', nil, [2], make_contract('drop_box', ['dynamic'], 'void', ['consume'], 'none')),
    op_rec('drop', nil, [1], make_contract('drop_str', ['string16'], 'void', ['consume'], 'none'))
  ]
  fn_54c['blocks'][2]['terminator'] = ret_term([9], make_sig([slot('Bool', 'bool', 'none')], slot('Int', 'i64', 'none')))
  assert_p8b_refused.call('missing_unwind_cslot_across_may_fail', m_54c, 'verify_leaked_credit')

  row[:checked] = 12
end

# --- All 8 Mandatory Negative-Control Graph Mutations ---
negative_mutations = []

# 1. Undominated use: value defined in left branch arm referenced directly in join block
negative_mutations << [
  'neg1_undominated_use',
  'verify_undominated_use',
  lambda do
    g = Graph.new
    c = g.parameter('Bool')
    left = g.block
    right = g.block
    join = g.block
    v_left = g.int(11, left)
    _v_right = g.int(22, right)
    g.branch(0, c, left, right)
    g.edge(left, join)
    g.edge(right, join)
    one_j = g.int(1, join)
    res_j = g.binary('add', one_j, one_j, join)
    g.ret(res_j, join)
    valid = plan_and_own('neg1_base', [g])
    mut = deep_copy(valid)
    mut['executable_verified'] = true
    add_op = mut['functions'][0]['blocks'][join]['operations'].find { |op| op['op'] == MIR_OP['binary'] }
    add_op['operands'][0] = v_left
    mut
  end
]

# 2. Raw i64 add without valid range proof (forged fake range proof on overflowing INT64_MAX + 1)
negative_mutations << [
  'neg2_unproved_i64_add',
  'verify_unproved_i64_arithmetic',
  lambda do
    mut = deep_copy(ovf_mod)
    mut['executable_verified'] = true
    fn = mut['functions'][0]
    sig = make_sig([], slot('Int', 'i64', 'none'), may_fail: false, allocates: false)
    fn['signature'] = sig
    mut['targets'][0]['signature'] = sig
    fn['values'] = [
      val_rec(0, 'Int', 'i64'),
      val_rec(1, 'Int', 'i64'),
      val_rec(2, 'Int', 'i64')
    ]
    forged_proof = {
      kind: mir_proof_id('int_op_range'),
      operands: [{ empty: false, min: 0, max: 1 }, { empty: false, min: 0, max: 1 }],
      result: { empty: false, min: 0, max: 2 }
    }
    fn['blocks'] = [
      {
        id: 0,
        scope: fn['blocks'][0]['scope'],
        parameters: [],
        operations: [
          op_rec('constant', 0, [], make_contract('i64_constant', [], 'i64', [], 'none'), value: (1 << 63) - 1),
          op_rec('constant', 1, [], make_contract('i64_constant', [], 'i64', [], 'none'), value: 1),
          op_rec('binary', 2, [0, 1], make_contract('i64_add', %w[i64 i64], 'i64', %w[none none], 'none', proof: forged_proof), operator: 'add')
        ],
        terminator: ret_term([2], sig)
      }
    ]
    mut
  end
]

# 3. Leaked owned credit: remove drop(owner) so initialized string16 credit leaks on return
negative_mutations << [
  'neg3_leaked_owned_credit',
  'verify_leaked_credit',
  lambda do
    mut = deep_copy(str_mod)
    mut['ownership_planned'] = true
    mut['executable_verified'] = true
    ops = mut['functions'][0]['blocks'][0]['operations']
    ops.reject! { |op| op['op'] == MIR_OP['drop'] && op['operands'] == [0] }
    mut
  end
]

# 4. Double drop: duplicate drop(owner) after owner was already dropped
negative_mutations << [
  'neg4_double_drop',
  'verify_double_drop',
  lambda do
    mut = deep_copy(str_mod)
    ops = mut['functions'][0]['blocks'][0]['operations']
    drop_op = deep_copy(ops.find { |op| op['op'] == MIR_OP['drop'] && op['operands'] == [0] })
    ops << drop_op
    mut
  end
]

# 5. Owner dropped before end_borrow: swap drop(owner) ahead of end_borrow(view, owner)
negative_mutations << [
  'neg5_owner_dropped_before_end_borrow',
  'verify_loan_outlives_owner',
  lambda do
    mut = deep_copy(str_mod)
    ops = mut['functions'][0]['blocks'][0]['operations']
    eb_idx = ops.index { |op| op['op'] == MIR_OP['end_borrow'] }
    dr_idx = ops.index { |op| op['op'] == MIR_OP['drop'] && op['operands'] == [0] }
    ops[eb_idx], ops[dr_idx] = ops[dr_idx], ops[eb_idx]
    mut
  end
]

# 6. Borrowed view passed to consuming call without to_owned
negative_mutations << [
  'neg6_borrowed_view_consumed_without_to_owned',
  'verify_borrowed_consume',
  lambda do
    mut = deep_copy(str_mod)
    fn = mut['functions'][0]
    ops = fn['blocks'][0]['operations']
    sink_sig = mut['targets'].find { |t| t['symbol'] == 'hey_ext_consume_str' }['signature']
    call_res_id = fn['values'].length
    fn['values'] << val_rec(call_res_id, 'Int', 'i64')
    bad_call = op_rec(
      'call',
      call_res_id,
      [3],
      make_contract('call', ['string16'], 'i64', ['consume'], 'none', may_fail: true, allocates: true),
      target: { unit: 9, id: 1 },
      signature: sink_sig
    )
    eb_idx = ops.index { |op| op['op'] == MIR_OP['end_borrow'] }
    ops.insert(eb_idx, bad_call)
    mut
  end
]

# 7. Forged Perceus reuse while derived loan on owner is still open
negative_mutations << [
  'neg7_forged_reuse_with_live_loan',
  'verify_invalid_reuse',
  lambda do
    mut = deep_copy(reuse_mod)
    b3_ops = mut['functions'][0]['blocks'][3]['operations']
    b3_ops.reject! { |op| op['op'] == MIR_OP['end_borrow'] }
    mut
  end
]

# 8. Unbalanced region_exit: omit outer region_exit before function return
negative_mutations << [
  'neg8_unbalanced_region_exit',
  'verify_unbalanced_region',
  lambda do
    mut = deep_copy(region_mod)
    ops = mut['functions'][0]['blocks'][0]['operations']
    ops.reject! { |op| op['op'] == MIR_OP['region_exit'] && op['operands'] == [0] }
    mut
  end
]

observed_negative_codes = []

negative_mutations.each do |name, expected_code, builder|
  record_case.call(name, 'negative_control') do |row|
    mutated = builder.call
    in_path = File.join(OUT, "#{name}.mutated.json")
    ver_out = File.join(OUT, "#{name}.verified.json")
    ll_out = File.join(OUT, "#{name}.ll")
    File.write(in_path, JSON.generate(mutated))

    _, stderr_v, st_v = run_phase('verify-mir', in_path, ver_out)
    actual_code = parse_error_code(stderr_v)
    row[:exit] = st_v.exitstatus
    row[:code] = actual_code
    row[:expected_code] = expected_code

    need([1, 70].include?(st_v.exitstatus), "expected exit 1/70 on #{name}, got #{st_v.exitstatus}: #{stderr_v}")
    need(!File.exist?(ver_out), "rejected MIR must not write verified output for #{name}")
    need(actual_code == expected_code, "expected diagnostic code #{expected_code} for #{name}, got #{actual_code.inspect} (#{stderr_v.strip})")

    _, stderr_l, st_l = run_phase('emit-llvm', in_path, ll_out)
    need([1, 70].include?(st_l.exitstatus) && !File.exist?(ll_out), "emit-llvm must also reject #{name} with zero output")
    need(parse_error_code(stderr_l) == expected_code, "emit-llvm must propagate JytMirVerify diagnostic code #{expected_code}")

if name == "neg2_unproved_i64_add"
  message = parse_error_message(stderr_v).to_s
  need(message.include?(mutated["targets"][0]["symbol"]) && message.include?("binary"), "synthetic rejection must name its function and operation: #{message.inspect}")
end
observed_negative_codes << actual_code
  end
end

record_case.call('all_8_negative_controls_have_distinct_codes', 'summary') do |row|
  row[:codes] = observed_negative_codes
  need(observed_negative_codes.length == 8, "expected 8 negative control codes, got #{observed_negative_codes.length}")
  need(observed_negative_codes.uniq.length == 8, "expected 8 distinct diagnostic codes, got #{observed_negative_codes.inspect}")
end

summary = {
  binary_sha256: Digest::SHA256.file(DRIVER).hexdigest,
  scope: 'Independent executable MIR verification: 16 real source fixtures, 7 positive MIR plans, unlowered boundary refusal, and 8/8 distinct negative-control rejections',
  distinct_negative_codes: observed_negative_codes,
  cases: rows
}
File.write(File.join(OUT, 'results.json'), JSON.pretty_generate(summary) + "\n")
exit(rows.all? { |r| r[:passed] } ? 0 : 1)
