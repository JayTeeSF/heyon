# frozen_string_literal: true

# Verifier spine A2 (Findings 32, 33, 35, 36, 37):
#   - Finding 32: closed canonical scope_ref schema (no scalar/2-key/fallback scopes) and one canonical
#     disposition per role ('borrowed', 'borrow_view', 'end_borrow_view', 'region_token', 'consume_region').
#   - Finding 33: workers live only in hir.workers; hir.declarations workers and duplicate worker targets fail.
#   - Finding 35: global_slot_count and actor slot layout (0..<arity vs arity..<arity+state_count) verified.
#   - Finding 36: canonical op.attributes.tail == 'musttail' on OP_CALL only (physical.tail forbidden),
#     plus OP_CONVERT semantic/physical representation agreement (no unchecked teleports).
#   - Finding 37: defined function and target linkage must agree (no silent priority/defaults), undefined
#     targets cannot claim local linkage, and block-parameter joins require consistent incoming ownership.
require_relative 'support/runtime_descriptor_harness'
require_relative 'support/real_ir_graph_fixture'

H = RuntimeDescriptorHarness
FIXTURE = File.join(H::ROOT, 'test', 'fixtures', 'compiler', 'mir_verifier_spine_a2.hey')
EXPECTED = <<~OUT
  20
  alpha:9
  omega:11
  17
OUT

t = H::Run.new('mir_verifier_spine_a2')

# Stage artifacts for HIR/MIR/owned mutations
adm_path = File.join(t.out, 'a2.admitted.json')
hir_path = File.join(t.out, 'a2.hir.json')
mir_path = File.join(t.out, 'a2.mir.json')
phys_path = File.join(t.out, 'a2.phys.json')
own_path = File.join(t.out, 'a2.own.json')
[['resolve-source', FIXTURE, adm_path], ['emit-hir', adm_path, hir_path],
 ['lower-mir', hir_path, mir_path], ['plan-mir', mir_path, phys_path],
 ['own-mir', phys_path, own_path]].each do |ph, i, o|
  ok, log = t.phase(ph, i, o)
  abort "mir_verifier_spine_a2: #{ph} failed:\n#{log}" unless ok
end

hir = JSON.parse(File.read(hir_path))
owned = JSON.parse(File.read(own_path))
MIR_ENVELOPE = {
  'format' => owned.fetch('format'),
  'version' => owned.fetch('version'),
  'producer' => owned.fetch('producer'),
  'source_identity' => owned.fetch('source_identity')
}.freeze
ver_path = File.join(t.out, 'a2.verified.json')
ok_base, log_base = t.phase('verify-mir', own_path, ver_path)
t.check(ok_base, "verify-mir accepts baseline spine_a2 fixture#{ok_base ? '' : ": #{log_base[0, 300]}"}")
ok_idem, log_idem = t.phase('verify-mir', ver_path, File.join(t.out, 'a2.verified2.json'))
t.check(ok_idem, "verify-mir output is idempotent on re-verification#{ok_idem ? '' : ": #{log_idem[0, 300]}"}")
ok_vll, log_vll = t.phase('emit-llvm', ver_path, File.join(t.out, 'a2.from_verified.ll'))
t.check(ok_vll, "emit-llvm accepts already-verified MIR#{ok_vll ? '' : ": #{log_vll[0, 300]}"}")
ok_vc, log_vc = t.phase('emit-c', ver_path, File.join(t.out, 'a2.from_verified.c'))
t.check(ok_vc, "emit-c accepts already-verified MIR#{ok_vc ? '' : ": #{log_vc[0, 300]}"}")

# Positive check for Finding 37: every worker_of function agrees with its module.targets link on linkonce_odr
target_by_id = owned.fetch('targets').to_h { |l| [l.fetch('target'), l] }
worker_of_fns = owned.fetch('functions').select { |f| f['worker_of'] }
t.check(!worker_of_fns.empty?, 'fixture produces specialized worker_of functions')
worker_of_fns.each do |wf|
  lnk = target_by_id.fetch(wf.fetch('target'))
  t.check(wf['linkage'] == mir_link_id('linkonce_odr') && lnk['linkage'] == mir_link_id('linkonce_odr'),
          "worker_of #{wf['target'].inspect} and target link both carry linkonce_odr (fn=#{wf['linkage'].inspect}, link=#{lnk['linkage'].inspect})")
end

any_err = /"code":"verify_[a-z0-9_]+"/
scope_err = /"code":"verify_scope"/
tail_err = /"code":"verify_invalid_musttail"/
link_err = /"code":"verify_linkage"/
edge_err = /"code":"verify_edge_contract"/

# Finding 33: HIR worker collection normalization & duplicate worker rejection
hir_decl_worker = Marshal.load(Marshal.dump(hir))
w0 = hir_decl_worker.fetch('workers').first
t.check(!w0.nil?, 'fixture HIR has canonical hir.workers entry')
hir_decl_worker['declarations'] = [w0]
hir_decl_worker.delete('workers')
hir_decl_in = File.join(t.out, 'hir_decl_worker.json')
File.write(hir_decl_in, JSON.generate(hir_decl_worker))
ok_dw, log_dw = t.phase('lower-mir', hir_decl_in, File.join(t.out, 'hir_decl_worker.mir.json'))
t.check(!ok_dw, "lower-mir refuses hir_worker inside hir.declarations#{ok_dw ? ' (accepted)' : ": #{log_dw.strip[0, 140]}"}")

hir_dup_worker = Marshal.load(Marshal.dump(hir))
hir_dup_worker['workers'] << Marshal.load(Marshal.dump(w0))
hir_dup_worker['targets'] << Marshal.load(Marshal.dump(hir_dup_worker['targets'].find { |tr| tr['target'] == w0['target'] }))
hir_dup_in = File.join(t.out, 'hir_dup_worker.json')
File.write(hir_dup_in, JSON.generate(hir_dup_worker))
ok_dupw, log_dupw = t.phase('lower-mir', hir_dup_in, File.join(t.out, 'hir_dup_worker.mir.json'))
t.check(!ok_dupw, "lower-mir refuses duplicate worker target#{ok_dupw ? ' (accepted)' : ": #{log_dupw.strip[0, 140]}"}")

# Helper to clone and mutate owned module
def clone_ir(ir)
  Marshal.load(Marshal.dump(ir))
end

mutants = {}

# Finding 32: Scope reference canonical schema
mutants['scope_integer_id'] = [
  clone_ir(owned).tap do |m|
    m['scopes'][0]['id'] = 0
    m['functions'][0]['scope'] = 0
  end,
  scope_err
]
mutants['scope_string_id'] = [
  clone_ir(owned).tap do |m|
    m['scopes'][0]['id'] = 'root_scope'
    m['functions'][0]['scope'] = 'root_scope'
  end,
  scope_err
]
mutants['scope_two_key_object'] = [
  clone_ir(owned).tap do |m|
    two_k = { 'unit_id' => 999, 'scope_id' => 0 }
    m['scopes'] << { 'kind_id' => mir_kind_id('resolution_scope'), 'id' => two_k, 'parent' => nil, 'kind' => 1 }
    m['functions'][0]['scope'] = two_k
  end,
  scope_err
]
mutants['scope_extra_key_object'] = [
  clone_ir(owned).tap do |m|
    extra_k = { 'kind_id' => mir_kind_id('scope_ref'), 'unit_id' => 999, 'scope_id' => 0, 'extra' => 1 }
    m['scopes'] << { 'kind_id' => mir_kind_id('resolution_scope'), 'id' => extra_k, 'parent' => nil, 'kind' => 1 }
    m['functions'][0]['scope'] = extra_k
  end,
  scope_err
]
mutants['scope_invalid_parent'] = [
  clone_ir(owned).tap do |m|
    m['scopes'][1]['parent'] = 'bad_parent'
  end,
  scope_err
]

# Finding 32: Canonical dispositions ('borrowed', 'borrow_view', 'end_borrow_view', 'region_token', 'consume_region')
mutants['view_result_legacy_spelling'] = [
  t.mutate(owned, ->(op) { [MIR_OP['borrow_field'], MIR_OP['borrow_slice']].include?(op['op']) }) do |c, _|
    c['ownership']['result'] = 'view'
  end,
  any_err
]

# Find a block parameter with incoming 'borrow_view' edge if present; otherwise construct a minimal valid view-join or mutate
borrow_view_id = mir_own_id('borrow_view')
has_edge_view = owned['functions'].any? do |f|
  f['blocks'].any? { |b| b['terminator']['edges'].any? { |e| (e['ownership'] || []).include?(borrow_view_id) } }
end
if has_edge_view
  mutants['edge_view_legacy_spelling'] = [
    clone_ir(owned).tap do |m|
      done = false
      m['functions'].each do |f|
        f['blocks'].each do |b|
          b['terminator']['edges'].each do |e|
            next unless !done && (idx = (e['ownership'] || []).index(borrow_view_id))
            e['ownership'][idx] = 'view'
            done = true
          end
        end
      end
    end,
    edge_err
  ]
end

mutants['end_borrow_legacy_borrow_ops'] = [
  t.mutate(owned, ->(op) { op['op'] == MIR_OP['end_borrow'] }) do |c, _|
    c['ownership']['operands'] = %w[borrow borrow]
  end,
  any_err
]

def make_region_module(enter_res_own: mir_own_id('region_token'), exit_op_own: mir_own_id('consume_region'))
  sig = {
    'parameters' => [],
    'result' => { 'type' => mir_type_id('Int'), 'representation' => mir_rep_id('i64'), 'ownership' => mir_own_id('none') },
    'abi' => { 'convention' => 'hey_internal', 'result' => 'int64_t' },
    'effects' => { 'may_fail' => false, 'allocates' => false }
  }
  no_eff = { 'may_fail' => false, 'allocates' => false }
  sc = [
    { 'kind_id' => mir_kind_id('resolution_scope'), 'id' => { 'kind_id' => mir_kind_id('scope_ref'), 'unit_id' => 0, 'scope_id' => 0 }, 'origin' => { 'kind_id' => mir_kind_id('node_ref'), 'unit_id' => 0, 'node_id' => 0 }, 'parent' => nil, 'kind' => 1, 'span' => nil },
    { 'kind_id' => mir_kind_id('resolution_scope'), 'id' => { 'kind_id' => mir_kind_id('scope_ref'), 'unit_id' => 0, 'scope_id' => 1 }, 'origin' => { 'kind_id' => mir_kind_id('node_ref'), 'unit_id' => 0, 'node_id' => 1 }, 'parent' => { 'kind_id' => mir_kind_id('scope_ref'), 'unit_id' => 0, 'scope_id' => 0 }, 'kind' => 4, 'span' => nil }
  ]
  fn_sc = sc[1]['id']
  MIR_ENVELOPE.merge(
    'scopes' => sc,
    'functions' => [
      {
        'scope' => fn_sc, 'target' => { 'unit' => 0, 'id' => 0 }, 'linkage' => mir_link_id('private'),
        'parameters' => [], 'result_type' => mir_type_id('Int'), 'signature' => sig,
        'values' => [
          { 'id' => 0, 'type' => mir_type_id('RegionToken'), 'representation' => mir_rep_id('region_token'), 'owner' => nil, 'borrow_region' => nil, 'origin' => nil, 'span' => nil },
          { 'id' => 1, 'type' => mir_type_id('Int'), 'representation' => mir_rep_id('i64'), 'owner' => nil, 'borrow_region' => nil, 'origin' => nil, 'span' => nil }
        ],
        'blocks' => [
          {
            'id' => 0, 'scope' => fn_sc, 'parameters' => [],
            'operations' => [
              { 'op' => MIR_OP['region_enter'], 'result' => 0, 'operands' => [], 'attributes' => { 'physical' => { 'runtime' => nil, 'operand_representations' => [], 'result_representation' => mir_rep_id('region_token'), 'effects' => no_eff, 'ownership' => { 'operands' => [], 'result' => enter_res_own } } }, 'edges' => [], 'origin' => nil },
              { 'op' => MIR_OP['region_exit'], 'result' => nil, 'operands' => [0], 'attributes' => { 'physical' => { 'runtime' => nil, 'operand_representations' => [mir_rep_id('region_token')], 'result_representation' => mir_rep_id('void'), 'effects' => no_eff, 'ownership' => { 'operands' => [exit_op_own], 'result' => mir_own_id('none') } } }, 'edges' => [], 'origin' => nil },
              { 'op' => MIR_OP['constant'], 'result' => 1, 'operands' => [], 'attributes' => { 'value' => 7, 'physical' => { 'runtime' => nil, 'operand_representations' => [], 'result_representation' => mir_rep_id('i64'), 'effects' => no_eff, 'ownership' => { 'operands' => [], 'result' => mir_own_id('none') } } }, 'edges' => [], 'origin' => nil }
            ],
            'terminator' => {
              'op' => MIR_OP['return'], 'result' => nil, 'operands' => [1],
              'attributes' => { 'signature' => sig, 'physical' => { 'runtime' => nil, 'operand_representations' => [mir_rep_id('i64')], 'result_representation' => mir_rep_id('void'), 'effects' => no_eff, 'ownership' => { 'operands' => [mir_own_id('none')], 'result' => mir_own_id('none') } } },
              'edges' => [], 'origin' => nil
            }
          }
        ],
        'entry' => 0
      }
    ],
    'targets' => [{ 'target' => { 'unit' => 0, 'id' => 0 }, 'symbol' => 'hey_fn_reg', 'linkage' => mir_link_id('private'), 'signature' => sig }],
    'entry' => nil
  )
end

mutants['region_enter_legacy_owned_result'] = [make_region_module(enter_res_own: mir_own_id('owned')), any_err]
mutants['region_exit_legacy_consume_ops'] = [make_region_module(exit_op_own: mir_own_id('consume')), any_err]

# Finding 35: Global and Actor slot_index bounds & identity
has_global = H::Run.ops(owned).any? { |op| op['op'] == MIR_OP['global_load'] }
t.check(has_global && owned['global_slot_count'].to_i > 0, 'fixture exercises module global_slot_count and global_load')

mutants['global_load_missing_slot_index'] = [
  t.mutate(owned, ->(op) { op['op'] == MIR_OP['global_load'] }) do |_, op|
    op['attributes'].delete('slot_index')
  end,
  any_err
]
mutants['global_load_negative_slot_index'] = [
  t.mutate(owned, ->(op) { op['op'] == MIR_OP['global_load'] }) do |_, op|
    op['attributes']['slot_index'] = -1
  end,
  any_err
]
mutants['global_load_slot_out_of_bounds'] = [
  t.mutate(owned, ->(op) { op['op'] == MIR_OP['global_load'] }) do |_, op|
    op['attributes']['slot_index'] = owned.fetch('global_slot_count')
  end,
  any_err
]
mutants['global_store_missing_module_slot_count'] = [
  clone_ir(owned).tap { |m| m.delete('global_slot_count') },
  any_err
]

mutants['actor_param_slot_out_of_bounds'] = [
  t.mutate(owned, ->(op) { op['op'] == MIR_OP['actor_slot_load'] }) do |_, op|
    op['attributes']['slot_index'] = 1 # arity is 1, so slot 1 is a state slot, not parameter slot 0!
  end,
  any_err
]
mutants['actor_state_take_in_param_slot'] = [
  t.mutate(owned, ->(op) { op['op'] == MIR_OP['actor_slot_take'] }) do |_, op|
    op['attributes']['slot_index'] = 0 # arity is 1, so state slots start at 1!
  end,
  any_err
]
mutants['actor_state_store_out_of_bounds'] = [
  t.mutate(owned, ->(op) { op['op'] == MIR_OP['actor_slot_store'] }) do |_, op|
    op['attributes']['slot_index'] = 2 # arity(1) + state_count(1) == 2 -> out of bounds!
  end,
  any_err
]
mutants['actor_slot_outside_actor_fn'] = [
  clone_ir(owned).tap do |m|
    entry_fn = m['functions'].find { |f| f['target'] == m['entry'] }
    gload = entry_fn['blocks'].flat_map { |b| b['operations'] }.find { |o| o['op'] == MIR_OP['global_load'] }
    gload['op'] = MIR_OP['actor_slot_load']
    gload['attributes']['slot_index'] = 0
  end,
  any_err
]
mutants['actor_spawn_state_count_mismatch'] = [
  t.mutate(owned, ->(op) { op['op'] == MIR_OP['actor_spawn'] }) do |_, op|
    op['attributes']['state_count'] = op['attributes']['state_count'] + 1
  end,
  any_err
]

# Finding 36: Canonical tail-call contract & OP_CONVERT representation/type checks
# Synthetic clean module for tail-call, linkage, convert-teleport, and join-phi ownership tests
def make_sig(params, res_type, res_rep, res_own = 'none')
  c_ty = lambda do |rep|
    case mir_rep_id(rep)
    when mir_rep_id('i64') then 'int64_t'
    when mir_rep_id('string16') then 'HeyStr'
    when mir_rep_id('void') then 'void'
    when mir_rep_id('bool') then 'i1'
    else 'HeyValue*'
    end
  end
  norm_params = params.map do |p|
    {
      'type' => mir_type_id(p['type']),
      'representation' => mir_rep_id(p['representation']),
      'ownership' => mir_own_id(p['ownership'])
    }
  end
  {
    'parameters' => norm_params,
    'result' => { 'type' => mir_type_id(res_type), 'representation' => mir_rep_id(res_rep), 'ownership' => mir_own_id(res_own) },
    'abi' => { 'convention' => 'hey_internal', 'result' => c_ty.call(res_rep) },
    'effects' => { 'may_fail' => true, 'allocates' => true }
  }
end

SCOPES = [
  { 'kind_id' => mir_kind_id('resolution_scope'), 'id' => { 'kind_id' => mir_kind_id('scope_ref'), 'unit_id' => 0, 'scope_id' => 0 }, 'origin' => { 'kind_id' => mir_kind_id('node_ref'), 'unit_id' => 0, 'node_id' => 0 }, 'parent' => nil, 'kind' => 1, 'span' => nil },
  { 'kind_id' => mir_kind_id('resolution_scope'), 'id' => { 'kind_id' => mir_kind_id('scope_ref'), 'unit_id' => 0, 'scope_id' => 1 }, 'origin' => { 'kind_id' => mir_kind_id('node_ref'), 'unit_id' => 0, 'node_id' => 1 }, 'parent' => { 'kind_id' => mir_kind_id('scope_ref'), 'unit_id' => 0, 'scope_id' => 0 }, 'kind' => 4, 'span' => nil }
].freeze
FN_SCOPE = SCOPES[1]['id'].freeze

def base_tail_module
  sig = make_sig([{ 'type' => 'Int', 'representation' => 'i64', 'ownership' => 'none' }], 'Int', 'i64')
  MIR_ENVELOPE.merge(
    'scopes' => SCOPES,
    'functions' => [
      {
        'scope' => FN_SCOPE,
        'target' => { 'unit' => 0, 'id' => 0 },
        'linkage' => mir_link_id('private'),
        'parameters' => [0],
        'result_type' => mir_type_id('Int'),
        'signature' => sig,
        'values' => [
          { 'id' => 0, 'type' => mir_type_id('Int'), 'representation' => mir_rep_id('i64'), 'owner' => nil, 'borrow_region' => nil, 'origin' => nil, 'span' => nil },
          { 'id' => 1, 'type' => mir_type_id('Int'), 'representation' => mir_rep_id('i64'), 'owner' => nil, 'borrow_region' => nil, 'origin' => nil, 'span' => nil }
        ],
        'blocks' => [
          {
            'id' => 0,
            'scope' => FN_SCOPE,
            'parameters' => [],
            'operations' => [
              {
                'op' => MIR_OP['call'],
                'result' => 1,
                'operands' => [0],
                'attributes' => {
                  'target' => { 'unit' => 0, 'id' => 0 },
                  'tail' => 'musttail',
                  'signature' => sig,
                  'physical' => {
                    'runtime' => nil,
                    'operand_representations' => [mir_rep_id('i64')], 'result_representation' => mir_rep_id('i64'),
                    'effects' => { 'may_fail' => true, 'allocates' => true },
                    'ownership' => { 'operands' => [mir_own_id('none')], 'result' => mir_own_id('none') }, 'proof' => nil
                  }
                },
                'edges' => [], 'origin' => nil
              }
            ],
            'terminator' => {
              'op' => MIR_OP['return'], 'result' => nil, 'operands' => [1],
              'attributes' => {
                'signature' => sig,
                'physical' => {
                  'runtime' => nil,
                  'operand_representations' => [mir_rep_id('i64')], 'result_representation' => mir_rep_id('void'),
                  'effects' => { 'may_fail' => false, 'allocates' => false },
                  'ownership' => { 'operands' => [mir_own_id('none')], 'result' => mir_own_id('none') }, 'proof' => nil
                }
              },
              'edges' => [], 'origin' => nil
            }
          }
        ],
        'entry' => 0
      }
    ],
    'targets' => [
      { 'target' => { 'unit' => 0, 'id' => 0 }, 'symbol' => 'hey_fn_priv_tail', 'linkage' => mir_link_id('private'), 'signature' => sig }
    ],
    'entry' => nil
  )
end

tail_ok_in = File.join(t.out, 'tail_valid.json')
File.write(tail_ok_in, JSON.generate(base_tail_module))
ok_tv, log_tv = t.phase('verify-mir', tail_ok_in, File.join(t.out, 'tail_valid.ver.json'))
t.check(ok_tv, "verify-mir accepts matching private linkage + canonical musttail#{ok_tv ? '' : ": #{log_tv[0, 200]}"}")

mutants['tail_on_physical_only'] = [
  base_tail_module.tap do |m|
    op = m['functions'][0]['blocks'][0]['operations'][0]
    op['attributes'].delete('tail')
    op['attributes']['physical']['tail'] = 'musttail'
  end,
  tail_err
]
mutants['tail_contradictory_physical'] = [
  base_tail_module.tap do |m|
    op = m['functions'][0]['blocks'][0]['operations'][0]
    op['attributes']['physical']['tail'] = 'none'
  end,
  tail_err
]
mutants['tail_invalid_string'] = [
  base_tail_module.tap do |m|
    op = m['functions'][0]['blocks'][0]['operations'][0]
    op['attributes']['tail'] = 'always'
  end,
  tail_err
]
mutants['tail_on_non_call_op'] = [
  t.mutate(owned, ->(op) { op['op'] == MIR_OP['constant'] }) do |_, op|
    op['attributes']['tail'] = 'musttail'
  end,
  tail_err
]

# Finding 36b: OP_CONVERT unchecked teleports
def convert_teleport_module(src_type, src_rep, dst_type, dst_rep, contract)
  sig = make_sig([{ 'type' => src_type, 'representation' => src_rep, 'ownership' => 'borrow' }], dst_type, dst_rep, 'owned')
  s_ty = mir_type_id(src_type)
  d_ty = mir_type_id(dst_type)
  s_rp = mir_rep_id(src_rep)
  d_rp = mir_rep_id(dst_rep)
  to_own_op = dst_rep == 'string16' ? 'to_owned_str' : 'to_owned_clone'
  MIR_ENVELOPE.merge(
    'scopes' => SCOPES,
    'functions' => [
      {
        'scope' => FN_SCOPE,
        'target' => { 'unit' => 0, 'id' => 0 },
        'linkage' => mir_link_id('private'),
        'parameters' => [0],
        'result_type' => d_ty,
        'signature' => sig,
        'values' => [
          { 'id' => 0, 'type' => s_ty, 'representation' => s_rp, 'owner' => nil, 'borrow_region' => nil, 'origin' => nil, 'span' => nil },
          { 'id' => 1, 'type' => d_ty, 'representation' => d_rp, 'owner' => nil, 'borrow_region' => nil, 'origin' => nil, 'span' => nil },
          { 'id' => 2, 'type' => d_ty, 'representation' => d_rp, 'owner' => nil, 'borrow_region' => nil, 'origin' => nil, 'span' => nil }
        ],
        'blocks' => [
          {
            'id' => 0, 'scope' => FN_SCOPE, 'parameters' => [],
            'operations' => [
              {
                'op' => MIR_OP['convert'], 'result' => 1, 'operands' => [0],
                'attributes' => { 'from' => s_rp, 'to' => d_rp, 'source_type' => s_ty, 'target_type' => d_ty, 'physical' => contract },
                'edges' => [], 'origin' => nil
              },
              {
                'op' => MIR_OP['to_owned'], 'result' => 2, 'operands' => [1],
                'attributes' => {
                  'physical' => {
                    'runtime' => nil,
                    'operand_representations' => [d_rp], 'result_representation' => d_rp,
                    'effects' => { 'may_fail' => false, 'allocates' => dst_rep == 'string16' },
                    'ownership' => { 'operands' => [mir_own_id('borrow')], 'result' => mir_own_id('owned') }, 'proof' => nil
                  }
                },
                'edges' => [], 'origin' => nil
              }
            ],
            'terminator' => {
              'op' => MIR_OP['return'], 'result' => nil, 'operands' => [2],
              'attributes' => {
                'signature' => sig,
                'physical' => {
                  'runtime' => nil,
                  'operand_representations' => [d_rp], 'result_representation' => mir_rep_id('void'),
                  'effects' => { 'may_fail' => false, 'allocates' => false },
                  'ownership' => { 'operands' => [mir_own_id('consume')], 'result' => mir_own_id('none') }, 'proof' => nil
                }
              },
              'edges' => [], 'origin' => nil
            }
          }
        ],
        'entry' => 0
      }
    ],
    'targets' => [{ 'target' => { 'unit' => 0, 'id' => 0 }, 'symbol' => 'hey_fn_conv', 'linkage' => mir_link_id('private'), 'signature' => sig }],
    'entry' => nil
  )
end

mutants['convert_dynamic_as_array_from_value'] = [
  convert_teleport_module('Value', 'dynamic', 'Array', 'array', {
    'runtime' => nil,
    'operand_representations' => [mir_rep_id('dynamic')], 'result_representation' => mir_rep_id('array'),
    'effects' => { 'may_fail' => false, 'allocates' => false },
    'ownership' => { 'operands' => [mir_own_id('borrow')], 'result' => mir_own_id('alias') }, 'proof' => nil
  }),
  any_err
]
mutants['convert_identity_value_to_string'] = [
  convert_teleport_module('Value', 'dynamic', 'String', 'string16', {
    'runtime' => nil,
    'operand_representations' => [mir_rep_id('dynamic')], 'result_representation' => mir_rep_id('dynamic'),
    'effects' => { 'may_fail' => false, 'allocates' => false },
    'ownership' => { 'operands' => [mir_own_id('borrow')], 'result' => mir_own_id('alias') }, 'proof' => nil
  }).tap do |m|
    fn = m['functions'][0]
    fn['values'][1]['representation'] = mir_rep_id('dynamic') # v0(Value/dynamic) -> v1(String/dynamic) via identity!
    fn['blocks'][0]['operations'][0]['attributes']['to'] = mir_rep_id('dynamic')
    fn['blocks'][0]['operations'][1] = {
      'op' => MIR_OP['convert'], 'result' => 2, 'operands' => [1],
      'attributes' => {
        'from' => mir_rep_id('dynamic'), 'to' => mir_rep_id('string16'), 'source_type' => mir_type_id('String'), 'target_type' => mir_type_id('String'),
        'physical' => {
          'runtime' => nil, 'proven_str' => true,
          'operand_representations' => [mir_rep_id('dynamic')], 'result_representation' => mir_rep_id('string16'),
          'effects' => { 'may_fail' => true, 'allocates' => false },
          'ownership' => { 'operands' => [mir_own_id('borrow')], 'result' => mir_own_id('owned') }, 'proof' => nil
        }
      },
      'edges' => [], 'origin' => nil
    }
  end,
  any_err
]
mutants['convert_string_unbox_from_value'] = [
  convert_teleport_module('Value', 'dynamic', 'String', 'string16', {
    'runtime' => nil, 'proven_str' => true,
    'operand_representations' => [mir_rep_id('dynamic')], 'result_representation' => mir_rep_id('string16'),
    'effects' => { 'may_fail' => true, 'allocates' => false },
    'ownership' => { 'operands' => [mir_own_id('borrow')], 'result' => mir_own_id('owned') }, 'proof' => nil
  }).tap do |m|
    # v1 is already owned from hey_llvm_string_unbox; return v1 directly
    fn = m['functions'][0]
    fn['values'].pop
    fn['blocks'][0]['operations'].pop
    fn['blocks'][0]['terminator']['operands'] = [1]
  end,
  any_err
]

# Finding 37: Function linkage agreement & undefined target linkage
mutants['linkage_fn_without_target'] = [
  base_tail_module.tap { |m| m['targets'][0].delete('linkage') },
  link_err
]
mutants['linkage_target_without_fn'] = [
  base_tail_module.tap { |m| m['functions'][0].delete('linkage') },
  link_err
]
mutants['linkage_fn_target_contradiction'] = [
  base_tail_module.tap { |m| m['targets'][0]['linkage'] = mir_link_id('external') },
  link_err
]
mutants['linkage_undefined_target_private'] = [
  base_tail_module.tap do |m|
    ext_sig = make_sig([], 'Int', 'i64')
    m['targets'] << { 'target' => { 'unit' => 0, 'id' => 99 }, 'symbol' => 'hey_ext_priv', 'linkage' => mir_link_id('private'), 'signature' => ext_sig }
  end,
  link_err
]

# Finding 37b: Block merge (phi) mixed incoming edge ownership dispositions ('borrow_view' vs 'transfer')
# and Finding 32b: legacy 'view' spelling on CFG edge ownership
def make_join_view_module(edge0_disp, edge1_disp, use_empty_on_b2: false)
  sig_phi = make_sig(
    [{ 'type' => 'Bool', 'representation' => 'bool', 'ownership' => 'none' },
     { 'type' => 'String', 'representation' => 'string16', 'ownership' => 'borrow' }],
    'Int', 'i64'
  )
  no_eff = { 'may_fail' => false, 'allocates' => false }
  sl_eff = { 'may_fail' => true, 'allocates' => false }
  b2_op = if use_empty_on_b2
            { 'op' => MIR_OP['constant'], 'result' => 4, 'operands' => [], 'attributes' => { 'value' => '', 'physical' => { 'runtime' => nil, 'literal' => { 'bytes' => [] }, 'operand_representations' => [], 'result_representation' => mir_rep_id('string16'), 'effects' => no_eff, 'ownership' => { 'operands' => [], 'result' => mir_own_id('owned') } } }, 'edges' => [], 'origin' => nil }
          else
            { 'op' => MIR_OP['borrow_slice'], 'result' => 4, 'operands' => [1, 2, 2], 'attributes' => { 'physical' => { 'runtime' => nil, 'operand_representations' => [mir_rep_id('string16'), mir_rep_id('i64'), mir_rep_id('i64')], 'result_representation' => mir_rep_id('string16'), 'effects' => sl_eff, 'ownership' => { 'operands' => [mir_own_id('borrow'), mir_own_id('none'), mir_own_id('none')], 'result' => mir_own_id('borrowed') } } }, 'edges' => [], 'origin' => nil }
          end
  MIR_ENVELOPE.merge(
    'scopes' => SCOPES,
    'functions' => [
      {
        'scope' => FN_SCOPE, 'target' => { 'unit' => 0, 'id' => 0 }, 'linkage' => mir_link_id('private'),
        'parameters' => [0, 1], 'result_type' => mir_type_id('Int'), 'signature' => sig_phi,
        'values' => [
          { 'id' => 0, 'type' => mir_type_id('Bool'), 'representation' => mir_rep_id('bool'), 'owner' => nil, 'borrow_region' => nil, 'origin' => nil, 'span' => nil },
          { 'id' => 1, 'type' => mir_type_id('String'), 'representation' => mir_rep_id('string16'), 'owner' => nil, 'borrow_region' => nil, 'origin' => nil, 'span' => nil },
          { 'id' => 2, 'type' => mir_type_id('Int'), 'representation' => mir_rep_id('i64'), 'owner' => nil, 'borrow_region' => nil, 'origin' => nil, 'span' => nil },
          { 'id' => 3, 'type' => mir_type_id('String'), 'representation' => mir_rep_id('string16'), 'owner' => 1, 'borrow_region' => nil, 'origin' => nil, 'span' => nil },
          { 'id' => 4, 'type' => mir_type_id('String'), 'representation' => mir_rep_id('string16'), 'owner' => use_empty_on_b2 ? nil : 1, 'borrow_region' => nil, 'origin' => nil, 'span' => nil },
          { 'id' => 5, 'type' => mir_type_id('String'), 'representation' => mir_rep_id('string16'), 'owner' => 1, 'borrow_region' => nil, 'origin' => nil, 'span' => nil }
        ],
        'blocks' => [
          {
            'id' => 0, 'scope' => FN_SCOPE, 'parameters' => [],
            'operations' => [
              { 'op' => MIR_OP['constant'], 'result' => 2, 'operands' => [], 'attributes' => { 'value' => 0, 'physical' => { 'runtime' => nil, 'operand_representations' => [], 'result_representation' => mir_rep_id('i64'), 'effects' => no_eff, 'ownership' => { 'operands' => [], 'result' => mir_own_id('none') } } }, 'edges' => [], 'origin' => nil }
            ],
            'terminator' => {
              'op' => MIR_OP['conditional_branch'], 'result' => nil, 'operands' => [0],
              'attributes' => { 'physical' => { 'runtime' => nil, 'operand_representations' => [mir_rep_id('bool')], 'result_representation' => mir_rep_id('void'), 'effects' => no_eff, 'ownership' => { 'operands' => [mir_own_id('none')], 'result' => mir_own_id('none') } } },
              'edges' => [{ 'target' => 1, 'arguments' => [], 'representations' => [], 'ownership' => [] }, { 'target' => 2, 'arguments' => [], 'representations' => [], 'ownership' => [] }],
              'origin' => nil
            }
          },
          {
            'id' => 1, 'scope' => FN_SCOPE, 'parameters' => [],
            'operations' => [
              { 'op' => MIR_OP['borrow_slice'], 'result' => 3, 'operands' => [1, 2, 2], 'attributes' => { 'physical' => { 'runtime' => nil, 'operand_representations' => [mir_rep_id('string16'), mir_rep_id('i64'), mir_rep_id('i64')], 'result_representation' => mir_rep_id('string16'), 'effects' => sl_eff, 'ownership' => { 'operands' => [mir_own_id('borrow'), mir_own_id('none'), mir_own_id('none')], 'result' => mir_own_id('borrowed') } } }, 'edges' => [], 'origin' => nil }
            ],
            'terminator' => {
              'op' => MIR_OP['branch'], 'result' => nil, 'operands' => [],
              'attributes' => { 'physical' => { 'runtime' => nil, 'operand_representations' => [], 'result_representation' => mir_rep_id('void'), 'effects' => no_eff, 'ownership' => { 'operands' => [], 'result' => mir_own_id('none') } } },
              'edges' => [{ 'target' => 3, 'arguments' => [3], 'representations' => [mir_rep_id('string16')], 'ownership' => [edge0_disp] }],
              'origin' => nil
            }
          },
          {
            'id' => 2, 'scope' => FN_SCOPE, 'parameters' => [],
            'operations' => [b2_op],
            'terminator' => {
              'op' => MIR_OP['branch'], 'result' => nil, 'operands' => [],
              'attributes' => { 'physical' => { 'runtime' => nil, 'operand_representations' => [], 'result_representation' => mir_rep_id('void'), 'effects' => no_eff, 'ownership' => { 'operands' => [], 'result' => mir_own_id('none') } } },
              'edges' => [{ 'target' => 3, 'arguments' => [4], 'representations' => [mir_rep_id('string16')], 'ownership' => [edge1_disp] }],
              'origin' => nil
            }
          },
          {
            'id' => 3, 'scope' => FN_SCOPE, 'parameters' => [5],
            'operations' => [
              { 'op' => MIR_OP['end_borrow'], 'result' => nil, 'operands' => [5, 1], 'attributes' => { 'physical' => { 'runtime' => nil, 'operand_representations' => [mir_rep_id('string16'), mir_rep_id('string16')], 'result_representation' => mir_rep_id('void'), 'effects' => no_eff, 'ownership' => { 'operands' => [mir_own_id('end_borrow_view'), mir_own_id('borrow')], 'result' => mir_own_id('none') } } }, 'edges' => [], 'origin' => nil }
            ],
            'terminator' => {
              'op' => MIR_OP['return'], 'result' => nil, 'operands' => [2],
              'attributes' => { 'signature' => sig_phi, 'physical' => { 'runtime' => nil, 'operand_representations' => [mir_rep_id('i64')], 'result_representation' => mir_rep_id('void'), 'effects' => no_eff, 'ownership' => { 'operands' => [mir_own_id('none')], 'result' => mir_own_id('none') } } },
              'edges' => [], 'origin' => nil
            }
          }
        ],
        'entry' => 0
      }
    ],
    'targets' => [{ 'target' => { 'unit' => 0, 'id' => 0 }, 'symbol' => 'hey_fn_join_view', 'linkage' => mir_link_id('private'), 'signature' => sig_phi }],
    'entry' => nil
  )
end

join_ok_in = File.join(t.out, 'join_view_valid.json')
File.write(join_ok_in, JSON.generate(make_join_view_module(mir_own_id('borrow_view'), mir_own_id('borrow_view'))))
ok_jv, log_jv = t.phase('verify-mir', join_ok_in, File.join(t.out, 'join_view_valid.ver.json'))
t.check(ok_jv, "verify-mir accepts canonical borrow_view join#{ok_jv ? '' : ": #{log_jv[0, 200]}"}")

mutants['edge_view_legacy_spelling'] = [make_join_view_module('view', 'view'), edge_err]
mutants['phi_mixed_view_and_transfer_edges'] = [make_join_view_module(mir_own_id('borrow_view'), mir_own_id('transfer'), use_empty_on_b2: true), edge_err]

t.refuse_all(mutants)
t.native(FIXTURE, EXPECTED)
t.finish
