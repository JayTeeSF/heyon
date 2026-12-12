# frozen_string_literal: true

# Canonical MIR schemas B (Findings 28, 29, 30, 34):
#   - Finding 28: one canonical property key attribute (op.attributes.key); reject field/member/property/selector
#     and conflicting physical.key across JytMirPhysical, JytMirVerify, JytMirLlvm, and JytMirC.
#   - Finding 29: one canonical spread_indices + compact string keys schema; retire spread_prefix, spreads,
#     entries, and nil-key fallbacks, and reject duplicate/unsorted/out-of-bounds spread indices.
#   - Finding 30: require explicit valid op.attributes.mode on OP_OBSERVE matching the physical helper; never
#     default to 'says' or guess from op.attributes.name.
#   - Finding 34: collision-free host export symbols (ready? vs ready_), strict JYT_HOST_CONTRACTS validation,
#     and full host_exports verification in JytMirVerify before LLVM or C emission.
require_relative 'support/runtime_descriptor_harness'
require_relative 'support/real_ir_graph_fixture'

H = RuntimeDescriptorHarness
FIXTURE = File.join(H::ROOT, 'test', 'fixtures', 'compiler', 'mir_schemas_b.jyt')
EXPORT_FIXTURE = File.join(H::ROOT, 'test', 'fixtures', 'compiler', 'mir_host_exports_b.jyt')
EXPECTED = "p:borrowed:5:5:7\n"

t = H::Run.new('mir_schemas_b')

adm_path = File.join(t.out, 'b.admitted.json')
hir_path = File.join(t.out, 'b.hir.json')
mir_path = File.join(t.out, 'b.mir.json')
phys_path = File.join(t.out, 'b.phys.json')
own_path = File.join(t.out, 'b.own.json')
[['resolve-source', FIXTURE, adm_path], ['emit-hir', adm_path, hir_path],
 ['lower-mir', hir_path, mir_path], ['plan-mir', mir_path, phys_path],
 ['own-mir', phys_path, own_path]].each do |ph, i, o|
  ok, log = t.phase(ph, i, o)
  abort "mir_schemas_b: #{ph} failed:\n#{log}" unless ok
end

mir = JSON.parse(File.read(mir_path))
owned = JSON.parse(File.read(own_path))

ok_base, log_base = t.phase('verify-mir', own_path, File.join(t.out, 'b.verified.json'))
t.check(ok_base, "verify-mir accepts baseline mir_schemas_b#{ok_base ? '' : ": #{log_base[0, 300]}"}")

# Finding 29a: lower-mir emits canonical spread_indices and never emits spread_prefix
mir_ops = H::Run.ops(mir)
arr_spread_op = mir_ops.find { |o| o['op'] == MIR_OP['array'] && o.dig('attributes', 'spread_indices') }
rec_spread_op = mir_ops.find { |o| o['op'] == MIR_OP['record'] && o.dig('attributes', 'spread_indices') }
t.check(!arr_spread_op.nil? && arr_spread_op['attributes']['spread_indices'] == [0, 2], 'lower-mir emits canonical array spread_indices [0, 2]')
t.check(!rec_spread_op.nil? && rec_spread_op['attributes']['spread_indices'] == [0, 2] && rec_spread_op['attributes']['keys'] == ['mid'],
        'lower-mir emits canonical record spread_indices [0, 2] and compact keys')
t.check(mir_ops.none? { |o| (o['attributes'] || {}).key?('spread_prefix') }, 'lower-mir never emits redundant spread_prefix')

def clone_ir(ir)
  Marshal.load(Marshal.dump(ir))
end

# Plan-MIR negative controls (Findings 28, 29, 30)
plan_mutants = {
  'plan_prop_field_alias' => clone_ir(mir).tap do |m|
    op = H::Run.ops(m).find { |o| o['op'] == MIR_OP['property_read'] && o['attributes']['key'] == 'mid' }
    op['attributes'].delete('key')
    op['attributes']['field'] = 'mid'
  end,
  'plan_prop_conflicting_member' => clone_ir(mir).tap do |m|
    op = H::Run.ops(m).find { |o| o['op'] == MIR_OP['property_read'] && o['attributes']['key'] == 'mid' }
    op['attributes']['member'] = 'other'
  end,
  'plan_array_spread_prefix_legacy' => clone_ir(mir).tap do |m|
    op = H::Run.ops(m).find { |o| o['op'] == MIR_OP['array'] && o.dig('attributes', 'spread_indices') }
    op['attributes'].delete('spread_indices')
    op['attributes']['spread_prefix'] = true
  end,
  'plan_array_spreads_bool_array_legacy' => clone_ir(mir).tap do |m|
    op = H::Run.ops(m).find { |o| o['op'] == MIR_OP['array'] && o.dig('attributes', 'spread_indices') }
    op['attributes'].delete('spread_indices')
    op['attributes']['spreads'] = [true, false, true]
  end,
  'plan_array_spread_out_of_bounds' => clone_ir(mir).tap do |m|
    op = H::Run.ops(m).find { |o| o['op'] == MIR_OP['array'] && o.dig('attributes', 'spread_indices') }
    op['attributes']['spread_indices'] = [0, 99]
  end,
  'plan_array_spread_duplicate_index' => clone_ir(mir).tap do |m|
    op = H::Run.ops(m).find { |o| o['op'] == MIR_OP['array'] && o.dig('attributes', 'spread_indices') }
    op['attributes']['spread_indices'] = [0, 0]
  end,
  'plan_record_entries_legacy' => clone_ir(mir).tap do |m|
    op = H::Run.ops(m).find { |o| o['op'] == MIR_OP['record'] && o.dig('attributes', 'spread_indices') }
    op['attributes'] = { 'entries' => ['spread', { 'key' => 'mid' }, 'spread'] }
  end,
  'plan_record_nil_key_spread_legacy' => clone_ir(mir).tap do |m|
    op = H::Run.ops(m).find { |o| o['op'] == MIR_OP['record'] && o.dig('attributes', 'spread_indices') }
    op['attributes'] = { 'keys' => [nil, 'mid', nil] }
  end,
  'plan_observe_missing_mode_default' => clone_ir(mir).tap do |m|
    op = H::Run.ops(m).find { |o| o['op'] == MIR_OP['observe'] }
    op['attributes'].delete('mode')
  end,
  'plan_observe_name_fallback' => clone_ir(mir).tap do |m|
    op = H::Run.ops(m).find { |o| o['op'] == MIR_OP['observe'] }
    op['attributes'].delete('mode')
    op['attributes']['name'] = 'print'
  end
}

plan_mutants.each do |label, bad_mir|
  in_p = File.join(t.out, "#{label}.mir.json")
  File.write(in_p, JSON.generate(bad_mir))
  ok, log = t.phase('plan-mir', in_p, File.join(t.out, "#{label}.phys.json"))
  t.check(!ok, "plan-mir refuses #{label}#{ok ? ' (accepted)' : " (got: #{log.strip[0, 140]})"}")
end

# Verify-MIR negative controls (Findings 28, 29, 30)
any_err = /"code":"verify_[a-z0-9_]+"/
verify_mutants = {
  'verify_prop_field_instead_of_key' => [
    t.mutate(owned, ->(op) { [MIR_OP['property_read'], MIR_OP['borrow_field']].include?(op['op']) || H::Run.physical(op)['opcode'] == 'dot_prop_val' }) do |c, op|
      k = op['attributes'].delete('key')
      c.delete('key')
      op['attributes']['field'] = k || 'mid'
    end,
    any_err
  ],
  'verify_prop_conflicting_contract_key' => [
    t.mutate(owned, ->(op) { %w[json_put_key_i64_owned json_put_key_val_owned dot_prop_i64 dot_prop_val borrow_field].include?(H::Run.physical(op)['opcode']) || op['op'] == MIR_OP['borrow_field'] }) do |c, op|
      op['attributes']['key'] ||= 'mid'
      c['key'] = "#{op['attributes']['key']}_conflict"
    end,
    any_err
  ],
  'verify_spread_op_with_spread_prefix' => [
    t.mutate(owned, ->(op) { [MIR_OP['array_spread'], MIR_OP['record_spread']].include?(op['op']) }) do |_, op|
      op['attributes']['spread_prefix'] = true
    end,
    any_err
  ],
  'verify_seed_negative_capacity' => [
    t.mutate(owned, ->(op) { [MIR_OP['array_seed'], MIR_OP['object_seed']].include?(op['op']) }) do |c, op|
      op['attributes']['capacity'] = -1
      c['capacity'] = -1
    end,
    any_err
  ],
  'verify_observe_missing_mode' => [
    t.mutate(owned, ->(op) { op['op'] == MIR_OP['observe'] }) do |_, op|
      op['attributes'].delete('mode')
    end,
    any_err
  ],
  'verify_observe_contradictory_mode' => [
    t.mutate(owned, ->(op) { op['op'] == MIR_OP['observe'] && op['attributes']['mode'] == mir_obs_id('print') }) do |_, op|
      op['attributes']['mode'] = mir_obs_id('warn') # runtime is jyt_llvm_print_value!
    end,
    any_err
  ]
}
t.refuse_all(verify_mutants)

# Finding 34: Host export symbol collision ('ready?' vs 'ready_'), strict JYT_HOST_CONTRACTS, and JytMirVerify host_exports
exp_adm = File.join(t.out, 'exp.admitted.json')
exp_hir = File.join(t.out, 'exp.hir.json')
ok_ea, log_ea = t.phase('resolve-source', EXPORT_FIXTURE, exp_adm)
ok_eh, log_eh = t.phase('emit-hir', exp_adm, exp_hir)
abort "mir_schemas_b: export fixture HIR failed:\n#{log_ea}#{log_eh}" unless ok_ea && ok_eh

exp_mir = File.join(t.out, 'exp.mir.json')
exp_phys = File.join(t.out, 'exp.phys.json')
exp_own = File.join(t.out, 'exp.own.json')
exp_ver = File.join(t.out, 'exp.ver.json')

out_lm, err_lm, st_lm = t.run(H::DRIVER, 'lower-mir', exp_hir, exp_mir, env: { 'JYT_BUILD_EXPORTS' => 'ready?,ready_,add_ten' })
t.check(st_lm.success?, "lower-mir plans host exports ready?, ready_, add_ten#{st_lm.success? ? '' : ": #{err_lm[0, 200]}"}")

if st_lm.success?
  ok_ep, log_ep = t.phase('plan-mir', exp_mir, exp_phys)
  ok_eo, log_eo = t.phase('own-mir', exp_phys, exp_own)
  abort "mir_schemas_b: plan/own export fixture failed:\n#{log_ep}#{log_eo}" unless ok_ep && ok_eo
  exp_owned_ir = JSON.parse(File.read(exp_own))
  exports = exp_owned_ir.fetch('host_exports')
  sym_q = exports.find { |e| e['name'] == 'ready?' }&.fetch('symbol')
  sym_u = exports.find { |e| e['name'] == 'ready_' }&.fetch('symbol')
  sym_a = exports.find { |e| e['name'] == 'add_ten' }&.fetch('symbol')
  t.check(!sym_q.nil? && !sym_u.nil? && sym_q != sym_u,
          "ready? (#{sym_q.inspect}) and ready_ (#{sym_u.inspect}) receive distinct host export symbols")
  t.check(sym_q&.match?(/\A[A-Za-z_][A-Za-z0-9_]*\z/) && sym_u == 'hey_export_ready_' && sym_a == 'hey_export_add_ten',
          "export symbols are valid C identifiers preserving plain hey_export_<name> (got #{[sym_q, sym_u, sym_a].inspect})")

  ok_ev, log_ev = t.phase('verify-mir', exp_own, exp_ver)
  t.check(ok_ev, "verify-mir accepts valid host_exports#{ok_ev ? '' : ": #{log_ev[0, 200]}"}")

  # Verify both LLVM and C emit callable host exports and execute them from a C host driver!
  if ok_ev && sym_q != sym_u
    exp_ll = File.join(t.out, 'exp_host.ll')
    exp_c = File.join(t.out, 'exp_host.c')
    # Strip module entry so main() comes from our C host harness
    lib_ir = clone_ir(exp_owned_ir).tap { |m| m['entry'] = nil }
    lib_in = File.join(t.out, 'exp_lib.own.json')
    File.write(lib_in, JSON.generate(lib_ir))
    ok_ll, log_ll = t.phase('emit-llvm', lib_in, exp_ll)
    ok_c, log_c = t.phase('emit-c', lib_in, exp_c)
    t.check(ok_ll && ok_c, "emit-llvm and emit-c emit library host_exports#{ok_ll && ok_c ? '' : ": #{log_ll} #{log_c}"}")

    host_main_c = File.join(t.out, 'host_caller.c')
    File.write(host_main_c, <<~C)
      #include "jyt_runtime.h"
      #include <stdio.h>
      #include <string.h>
      extern JytValue *#{sym_q}(void);
      extern JytValue *#{sym_u}(void);
      extern JytValue *#{sym_a}(JytValue *);
      int main(void) {
        jyt_runtime_init();
        JytValue *vq = #{sym_q}();
        JytValue *vu = #{sym_u}();
        JytValue *arg = jyt_llvm_int_value(32);
        JytValue *va = #{sym_a}(arg);
        size_t lq = 0, lu = 0;
        const char *sq = jyt_host_string_view(vq, &lq);
        const char *su = jyt_host_string_view(vu, &lu);
        long ia = jyt_llvm_value_to_i64(va);
        printf("%.*s:%.*s:%ld\\n", (int)lq, sq, (int)lu, su, ia);
        jyt_llvm_release_value_ptr(arg);
        jyt_llvm_release_value_ptr(va);
        jyt_llvm_release_value_ptr(vu);
        jyt_llvm_release_value_ptr(vq);
        jyt_runtime_shutdown();
        return 0;
      }
    C
    flags = ->(kind) { `#{File.join(H::ROOT, 'bin/subcmds/jayotee-openssl-flags')} #{kind}`.split }
    rt_obj = File.join(t.out, 'host_rt.o')
    _, e_rt, st_rt = t.run('clang', '-std=c11', '-O1', '-DHEY_RUNTIME_TEST_HOOKS=1', "-I#{H::ROOT}/runtime", *flags.call('cflags'),
                           '-c', File.join(H::ROOT, 'runtime/jyt_runtime_bundle.c'), '-o', rt_obj)
    t.check(st_rt.success?, "host runtime bundle compiles#{st_rt.success? ? '' : ": #{e_rt[0, 200]}"}")
    [['llvm', exp_ll], ['c', exp_c]].each do |tag, mod_src|
      bin = File.join(t.out, "host_#{tag}_bin")
      _, e_b, st_b = t.run('clang', '-O1', '-Wno-override-module', "-I#{H::ROOT}/runtime", mod_src, host_main_c, rt_obj,
                           *flags.call('libs'), '-lm', '-lpthread', '-o', bin)
      t.check(st_b.success?, "host #{tag} binary links distinct ready? and ready_ exports#{st_b.success? ? '' : ": #{e_b[0, 250]}"}")
      if st_b.success?
        o_r, e_r, st_r = t.run(bin, env: { 'JYT_RC_ASSERT' => '1' })
        t.check(st_r.success? && o_r == "yes:underscore:42\n", "host #{tag} calls ready? and ready_ distinctly (got #{o_r.inspect} #{e_r[0, 150]})")
      end
    end
  end

  # Verify-MIR refuses invalid host_exports before LLVM or C emits code
  export_err = /"code":"verify_(?:host_export|linkage)"/
  host_mutants = {
    'host_export_duplicate_symbol' => [
      clone_ir(exp_owned_ir).tap { |m| m['host_exports'][1]['symbol'] = m['host_exports'][0]['symbol'] },
      export_err
    ],
    'host_export_undefined_target' => [
      clone_ir(exp_owned_ir).tap { |m| m['host_exports'][0]['target'] = { 'unit' => 0, 'id' => 999_999 } },
      export_err
    ],
    'host_export_internal_symbol_mismatch' => [
      clone_ir(exp_owned_ir).tap { |m| m['host_exports'][0]['internal_symbol'] = 'hey_fn_wrong_sym' },
      export_err
    ],
    'host_export_private_linkage_target' => [
      clone_ir(exp_owned_ir).tap do |m|
        tgt = m['host_exports'][0]['target']
        m['functions'].find { |f| f['target'] == tgt }['linkage'] = 'private'
        m['targets'].find { |l| l['target'] == tgt }['linkage'] = 'private'
      end,
      export_err
    ],
    'host_export_invalid_c_symbol' => [
      clone_ir(exp_owned_ir).tap { |m| m['host_exports'][0]['symbol'] = 'ready?' },
      export_err
    ]
  }
  t.refuse_all(host_mutants)
end

# Strict JYT_HOST_CONTRACTS validation in JytMirLinkPlan
bad_contracts = {
  'contracts_non_array_object' => '{}',
  'contracts_scalar_entry' => '[123]',
  'contracts_missing_name' => '[{"signature":{"parameters":[],"result_kind":"boxed"}}]',
  'contracts_empty_name' => '[{"name":"","signature":{"parameters":[],"result_kind":"boxed"}}]',
  'contracts_missing_signature' => '[{"name":"add_ten"}]',
  'contracts_bad_signature' => '[{"name":"add_ten","signature":"not_an_object"}]',
  'contracts_missing_result' => '[{"name":"add_ten","signature":{"parameters":["boxed"]}}]',
  'contracts_bad_param_abi' => '[{"name":"add_ten","signature":{"parameters":["i64"],"result_kind":"boxed"}}]',
  'contracts_bad_result_abi' => '[{"name":"add_ten","signature":{"parameters":["boxed"],"result_kind":"i64"}}]',
  'contracts_arity_mismatch' => '[{"name":"add_ten","signature":{"parameters":["boxed","boxed"],"result_kind":"boxed"}}]',
  'contracts_duplicate_name' => '[{"name":"add_ten","signature":{"parameters":["boxed"],"result_kind":"boxed"}},{"name":"add_ten","signature":{"parameters":["boxed"],"result_kind":"boxed"}}]'
}
bad_contracts.each do |label, payload|
  cf = File.join(t.out, "#{label}.contracts.json")
  File.write(cf, payload)
  _o, err, st = t.run(H::DRIVER, 'lower-mir', exp_hir, File.join(t.out, "#{label}.mir.json"), env: { 'JYT_HOST_CONTRACTS' => cf })
  t.check(!st.success?, "lower-mir refuses malformed JYT_HOST_CONTRACTS #{label}#{st.success? ? ' (accepted)' : " (got: #{err.strip[0, 140]})"}")
end

# Non-fixed-positional function (default parameter) refused on host_exports
def_exp_src = File.join(t.out, 'default_export.jyt')
File.write(def_exp_src, "fn add_opt(x, y = 10)\n  return x + y\nend\n\nprogram\n  says add_opt(5)\nend\n")
def_adm = File.join(t.out, 'default_export.adm.json')
def_hir = File.join(t.out, 'default_export.hir.json')
ok_da, = t.phase('resolve-source', def_exp_src, def_adm)
ok_dh, = t.phase('emit-hir', def_adm, def_hir)
if ok_da && ok_dh
  _od, err_def, st_def = t.run(H::DRIVER, 'lower-mir', def_hir, File.join(t.out, 'default_export.mir.json'),
                               env: { 'JYT_BUILD_EXPORTS' => 'add_opt' })
  t.check(!st_def.success?, "lower-mir refuses non-fixed-positional host_export add_opt#{st_def.success? ? ' (accepted)' : " (got: #{err_def.strip[0, 140]})"}")
end

t.native(FIXTURE, EXPECTED)
t.finish
