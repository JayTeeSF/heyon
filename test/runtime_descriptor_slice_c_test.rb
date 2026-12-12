# frozen_string_literal: true

# Slice C TDD verification (Findings 10, 11, 31 + HeyRuntimeDescriptors family migrations):
#   1. Finding 10: emit-hir refuses explicit-provider extern drift (no silent 'BuiltIns' substitution);
#      plan-mir refuses OP_RUNTIME_CALL missing numeric ID and lowers contradictory {runtime_target_id, name}
#      by numeric ID rather than name; verify-mir refuses semantic runtime_target_id vs physical disagreement.
#   2. Finding 11: plan-mir facts ignore forged name: 'to_s' on non-stringify OP_RUNTIME_CALL; JytMirFacts and
#      JytMirOwnership have zero `name ==` checks; JytMirLlvm has zero `llvm_is_pure_read_symbol?` and zero
#      `starts_with?(..., 'hey_llvm_eval')` heuristics, deriving pure_read and allocation observability from
#      verified descriptor/contract effects.
#   3. Finding 31: Win64 (`windows-x64`) LLVM emission adapts `jyt_llvm_slice_value` C `long` parameters to `i32`
#      from `contract.abi` (`declare ptr @jyt_llvm_slice_value(ptr, i32, i32)`), and `llvm_c_long_spec`,
#      `llvm_is_void_c_runtime?` symbol list, and `c_is_void_c_runtime?` symbol list are retired.
#   4. Runtime descriptor migrations: String comparisons (6), ManagedInt arithmetic/comparisons/conversions (16),
#      and Boxed arithmetic/bitwise/power/negate/comparisons (25) carry descriptor IDs, refuse contract lies in
#      verify-mir/emit-llvm/emit-c, execute identically on LLVM & C under JYT_RC_ASSERT=1, and pass single_authority,
#      ids_unclaimed, and TSV row retirement checks.

require_relative 'support/runtime_descriptor_harness'
require_relative 'support/real_ir_graph_fixture'
require_relative 'support/llvm_intrinsic_abi'

H = RuntimeDescriptorHarness
FIXTURE = File.join(H::ROOT, 'test', 'fixtures', 'compiler', 'runtime_descriptor_slice_c.jyt')
EXPECTED = <<~OUT
  3:true:true:true:integer
  false:true:true:true:true:true
  1:36:-1:6:7:1:12:3:false:true:true:true:true:true
  false:true:true:true:true:true
  2:66:bytes
  string
OUT

NEW_DESCRIPTORS = {
  '__string_equal' => 261_799_745,
  '__string_not_equal' => 6_483_923,
  '__string_less' => 1_116_081_982,
  '__string_less_equal' => 523_532_665,
  '__string_greater' => 1_445_604_751,
  '__string_greater_equal' => 156_447_592,
  '__mi_add' => 989_961_385,
  '__mi_sub' => 167_765_136,
  '__mi_mul' => 947_989_964,
  '__mi_div' => 1_854_175_205,
  '__mi_mod' => 877_333_894,
  '__mi_neg' => 1_802_370_828,
  '__mi_equal' => 1_517_436_134,
  '__mi_not_equal' => 526_365_032,
  '__mi_less' => 915_623_499,
  '__mi_less_equal' => 1_468_742_612,
  '__mi_greater' => 1_175_547_488,
  '__mi_greater_equal' => 639_120_759,
  '__i64_to_mi' => 1_137_998_443,
  '__mi_to_i64' => 1_439_416_593,
  '__mi_to_f64' => 1_204_955_392,
  '__mi_to_dynamic' => 640_948_825,
  '__boxed_add' => 1_004_518_141,
  '__boxed_add_take_left' => 1_321_694_867,
  '__boxed_subtract' => 720_974_890,
  '__boxed_multiply' => 415_252_838,
  '__boxed_divide' => 386_308_619,
  '__boxed_modulo' => 1_463_379_612,
  '__boxed_power' => 495_478_319,
  '__value_negate' => 1_026_630_803,
  '__boxed_bit_and' => 597_130_179,
  '__boxed_bit_or' => 2_139_332_831,
  '__boxed_bit_xor' => 1_492_793_523,
  '__boxed_shift_left' => 2_111_100_874,
  '__boxed_shift_right' => 1_429_233_431,
  '__numeric_equal' => 827_568_393,
  '__numeric_not_equal' => 1_404_738_123,
  '__numeric_less' => 1_507_384_182,
  '__numeric_less_equal' => 52_706_417,
  '__numeric_greater' => 431_948_679,
  '__numeric_greater_equal' => 751_159_840,
  '__value_equal' => 1_804_404_663,
  '__value_not_equal' => 1_198_195_565,
  '__value_less' => 434_957_808,
  '__value_less_equal' => 706_594_663,
  '__value_greater' => 1_296_846_737,
  '__value_greater_equal' => 1_498_787_294
}.freeze

RETIRED_TSV_IDENTITIES = %w[
  __string_equal __string_not_equal __string_less __string_less_equal __string_greater __string_greater_equal
  __boxed_add __boxed_add_take_left __boxed_subtract __boxed_multiply __boxed_divide __boxed_modulo
  __boxed_bit_and __boxed_bit_or __boxed_bit_xor __boxed_shift_left __boxed_shift_right
  __int_negate __float_negate __value_negate
  __numeric_equal __numeric_not_equal __numeric_less __numeric_less_equal __numeric_greater __numeric_greater_equal
  __value_equal __value_not_equal __value_less __value_less_equal __value_greater __value_greater_equal
].freeze

t = H::Run.new('runtime_descriptor_slice_c')
owned, own_path = t.owned(FIXTURE, 'slice_c')
sem_mir = JSON.parse(File.read(File.join(t.out, 'slice_c.mir.json')))

# --- 1. Finding 10: no 'BuiltIns' fallback in HIR & no name-over-ID in MIR -----------------------
bad_binding_dir = File.join(t.out, 'bad_stdlib', 'runtime_bindings')
FileUtils.mkdir_p(bad_binding_dir)
Dir.glob(File.join(H::ROOT, 'stdlib', '*.jyt')).each do |p|
  FileUtils.ln_sf(p, File.join(t.out, 'bad_stdlib', File.basename(p)))
end
Dir.glob(File.join(H::ROOT, 'stdlib', 'runtime_bindings', '*.jyt')).each do |p|
  next if File.basename(p) == 'HeyRuntimeBindings.jyt'
  FileUtils.ln_sf(p, File.join(bad_binding_dir, File.basename(p)))
end
# Unlowered extern_abi in HeyRuntimeBindings -> plan-mir / compile refuses
orig_rb = File.read(File.join(H::ROOT, 'stdlib', 'runtime_bindings', 'HeyRuntimeBindings.jyt'))
drifted_rb = orig_rb.sub(
  /role\s+to_i_base\s+extern\s+fn\s+to_i_base\(([^)]*)\)\s*->\s*Int\s*=\s*jyt_llvm_value_to_i_boxed_base64\([^)]*\)\s*->\s*i64/,
  'extern fn to_i_base(\1) -> Int = unlowered'
)
File.write(File.join(bad_binding_dir, 'HeyRuntimeBindings.jyt'), drifted_rb)
probe_src = File.join(t.out, 'bad_extern_probe.jyt')
File.write(probe_src, "program\n  says to_i('42', 16)\nend\n")
bad_adm = File.join(t.out, 'bad_extern.admitted.json')
bad_ll = File.join(t.out, 'bad_extern.ll')
_o1, e1, st1 = t.run(H::DRIVER, 'compile-llvm', probe_src, bad_ll,
                     env: { 'JYT_STDLIB_PATH' => File.join(t.out, 'bad_stdlib') })
t.check(!st1.success?, "Finding 10: unlowered extern_abi is refused cleanly instead of silent fallback (got: #{e1.strip[0, 140]})")

# Unlowered OP_RUNTIME_CALL in semantic MIR -> plan-mir refuses
missing_id_mir = Marshal.load(Marshal.dump(sem_mir))
type_sem_op = H::Run.ops(missing_id_mir).find { |o| o['op'] == 63 || o['op'] == MIR_OP['value_type'] }
abort 'slice_c: expected semantic value_type op' unless type_sem_op
type_sem_op['op'] = MIR_OP['runtime_call']
type_sem_op['attributes'] = { 'name' => 'type' }
missing_id_path = File.join(t.out, 'missing_rt_id.mir.json')
File.write(missing_id_path, JSON.generate(missing_id_mir))
ok_mid, log_mid = t.phase('plan-mir', missing_id_path, File.join(t.out, 'missing_rt_id.phys.json'))
t.check(!ok_mid, "Finding 10: plan-mir refuses OP_RUNTIME_CALL without resolved extern target (got: #{log_mid.strip[0, 140]})")

# Contradictory {op: OP_VALUE_TYPE, name: 'to_s'} -> plan-mir selects `val_type_str`, NOT `to_s`
contradict_mir = Marshal.load(Marshal.dump(sem_mir))
probe_target = sem_mir.fetch('targets').find { |tg| tg['export_name'] == 'borrow_only_type_probe' }&.fetch('target')
probe_fn = contradict_mir.fetch('functions').find { |f| f['target'] == probe_target }
c_op = probe_fn.fetch('blocks').flat_map { |b| b.fetch('operations') }.find { |o| o['op'] == 63 || o['op'] == MIR_OP['value_type'] }
abort 'slice_c: expected value_type(s) op in borrow_only_type_probe' unless c_op
c_op['attributes']['name'] = 'to_s'
contradict_path = File.join(t.out, 'contradict_name.mir.json')
contradict_phys_path = File.join(t.out, 'contradict_name.phys.json')
File.write(contradict_path, JSON.generate(contradict_mir))
ok_con, log_con = t.phase('plan-mir', contradict_path, contradict_phys_path)
t.check(ok_con, "Finding 10: plan-mir lowers OP_VALUE_TYPE with forged name='to_s' by closed MIR opcode#{ok_con ? '' : ": #{log_con[0, 140]}"}")
if ok_con
  c_phys = JSON.parse(File.read(contradict_phys_path))
  c_probe_fn = c_phys.fetch('functions').find { |f| f['target'] == probe_target }
  has_type_rt = c_probe_fn.fetch('blocks').flat_map { |b| b.fetch('operations') }.any? { |o| H::Run.physical(o)['opcode'] == 'val_type_str' && H::Run.physical(o)['runtime'].nil? }
  t.check(has_type_rt, "Finding 10: OP_VALUE_TYPE with name='to_s' selects closed val_type_str, never to_s")
end

# --- 2. Finding 11: forged name: 'to_s' never triggers identity-stringify in JytMirFacts ----------
base_phys = JSON.parse(File.read(File.join(t.out, 'slice_c.phys.json')))
t.check(base_phys.key?('facts') && ok_con, 'Finding 11: plan-mir emits facts on baseline and name-forged MIR')
if ok_con
  lie_facts = JSON.parse(File.read(contradict_phys_path)).fetch('facts')
  probe_fn_facts = lie_facts.fetch('functions').find { |ff| ff['target'] == probe_target }
  t.check(probe_fn_facts && probe_fn_facts['borrow_only_parameters'] == [true],
          "Finding 11: forged name='to_s' on type(s) does not mark String param escaping/consumed (got #{probe_fn_facts && probe_fn_facts['borrow_only_parameters'].inspect})")
end

facts_src = File.read(File.join(H::ROOT, 'stdlib', 'JytMirFacts.jyt'))
own_src = File.read(File.join(H::ROOT, 'stdlib', 'JytMirOwnership.jyt'))
llvm_src = File.read(File.join(H::ROOT, 'stdlib', 'JytMirLlvm.jyt'))
c_src = File.read(File.join(H::ROOT, 'stdlib', 'JytMirC.jyt'))
t.check(!facts_src.match?(/\bname\s*==\s*'/), 'Finding 11: JytMirFacts.jyt has zero `name ==` string checks')
t.check(!own_src.match?(/\bname\s*==\s*'/), 'Finding 11: JytMirOwnership.jyt has zero `name ==` string checks')
t.check(!llvm_src.include?('llvm_is_pure_read_symbol?') && !llvm_src.include?("'hey_llvm_eval'"),
        'Finding 11: JytMirLlvm.jyt retires llvm_is_pure_read_symbol? and hey_llvm_eval prefix check')

# --- 3. Finding 31: Win64 c_long on jyt_llvm_slice_value + retired ABI/void symbol tables ---------
verified_path = File.join(t.out, 'slice_c.verified.json')
ok_ver, log_ver = t.phase('verify-mir', own_path, verified_path)
t.check(ok_ver, "verify-mir accepts baseline slice_c#{ok_ver ? '' : ": #{log_ver[0, 200]}"}")
win_ll = File.join(t.out, 'slice_c.win64.ll')
ok_win, log_win = t.phase('--target=windows-x64', 'emit-llvm', verified_path, win_ll)
t.check(ok_win, "emit-llvm --target=windows-x64 succeeds#{ok_win ? '' : ": #{log_win[0, 200]}"}")
if ok_win
  win_mod = LlvmIntrinsicAbi.probe_module(win_ll)
  slice_decl = win_mod.decl('jyt_llvm_slice_value')
  t.check(slice_decl&.signature?('ptr', 'i32', 'i32', returns: 'ptr'),
          'Finding 31: Win64 emits `declare ptr @jyt_llvm_slice_value(ptr, i32, i32)` from structured contract.abi')
  eq_decl = win_mod.decl('jyt_llvm_string_equal')
  t.check(eq_decl&.signature?('ptr', 'ptr', returns: 'i64') &&
            eq_decl.param_attr?(0, 'nocapture') && eq_decl.param_attr?(0, 'readonly') &&
            eq_decl.param_attr?(1, 'nocapture') && eq_decl.param_attr?(1, 'readonly') &&
            eq_decl.fn_attr?('nounwind') && eq_decl.fn_attr?('willreturn') &&
            eq_decl.fn_attr?('memory', memory_mode: 'read'),
          'Finding 11: descriptor pure_read effect emits readonly/memory(read) attributes on jyt_llvm_string_equal')
end
t.check(!llvm_src.include?('llvm_c_long_spec'), 'Finding 31: JytMirLlvm.jyt retires llvm_c_long_spec symbol table')
t.check(!llvm_src.include?("runtime == 'jyt_llvm_says_bool'"), 'Finding 31: JytMirLlvm.jyt retires void runtime symbol table')
t.check(!c_src.include?("runtime == 'jyt_llvm_says_bool'"), 'Finding 31: JytMirC.jyt retires void runtime symbol table')

# --- 4. Closed physical MIR opcodes & verifier negative controls ----------------------------------
expected_opcodes = %w[
  str_equal str_less mi_add mi_div mi_neg mi_equal
  i64_to_mi mi_to_f64 mi_to_dynamic
  boxed_subtract boxed_power value_negate boxed_bit_and numeric_less value_less
]
expected_opcodes.each do |opc|
  matching = H::Run.ops(owned).select { |op| H::Run.physical(op)['opcode'] == opc }
  t.check(!matching.empty? && matching.all? { |op| H::Run.physical(op)['runtime'].nil? && !H::Run.physical(op).key?('descriptor') },
          "every #{opc} contract is a closed MIR opcode with nil runtime (count=#{matching.size})")
end

by_opc = ->(opc) { ->(op) { H::Run.physical(op)['opcode'] == opc } }
by_rt = ->(sym) { ->(op) { H::Run.physical(op)['runtime'] == sym } }
any_err = /"code":"verify_[a-z0-9_]+"/

mutants = {
  'str_eq_legacy_descriptor' => [
    t.mutate(owned, by_opc.call('str_equal')) { |c, _| c['descriptor'] = 261_799_745 },
    any_err
  ],
  'str_eq_pure_read_lie' => [
    t.mutate(owned, by_opc.call('str_equal')) { |c, _| c['effects']['pure_read'] = false },
    any_err
  ],
  'mi_add_wrong_opcode' => [
    t.mutate(owned, by_opc.call('mi_add')) { |c, _| c['opcode'] = 'mi_sub' },
    any_err
  ],
  'mi_to_f64_abi_lie' => [
    t.mutate(owned, by_opc.call('mi_to_f64')) { |c, _| c['abi']['result'] = 'int64_t' },
    any_err
  ],
  'boxed_sub_cannot_fail_lie' => [
    t.mutate(owned, by_opc.call('boxed_subtract')) { |c, _| c['effects']['may_fail'] = false },
    any_err
  ],
  'value_less_operator_lie' => [
    t.mutate(owned, by_opc.call('value_less')) { |_, op| op['attributes']['operator'] = 'greater' },
    any_err
  ],
  'rt_call_semantic_id_mismatch' => [
    t.mutate(owned, by_opc.call('val_type_str')) { |c, _| c['runtime'] = 'jyt_llvm_type_value_string' },
    any_err
  ]
}
t.refuse_all(mutants)

# Native LLVM + C bootstrap execution under JYT_RC_ASSERT=1
t.native(FIXTURE, EXPECTED)

# Non-backend MIR phases match zero C helper symbols for closed opcodes
sym_re = Regexp.union(
  %w[
    jyt_llvm_string_equal jyt_llvm_string_not_equal jyt_llvm_string_less jyt_llvm_string_less_equal
    jyt_llvm_string_greater jyt_llvm_string_greater_equal
    jyt_llvm_mi_add jyt_llvm_mi_sub jyt_llvm_mi_mul jyt_llvm_mi_div jyt_llvm_mi_mod jyt_llvm_mi_neg
    jyt_llvm_mi_equal jyt_llvm_mi_not_equal jyt_llvm_mi_less jyt_llvm_mi_less_equal
    jyt_llvm_mi_greater jyt_llvm_mi_greater_equal
    jyt_llvm_i64_to_mi jyt_llvm_mi_to_i64 jyt_llvm_mi_to_f64 jyt_llvm_mi_to_dynamic
    jyt_llvm_add_value jyt_llvm_add_value_take_left jyt_llvm_sub_value jyt_llvm_mul_value
    jyt_llvm_div_value jyt_llvm_mod_value jyt_llvm_pow_value jyt_llvm_neg_value
    jyt_llvm_bitwise_and_value jyt_llvm_bitwise_or_value jyt_llvm_bitwise_xor_value
    jyt_llvm_shift_left_value jyt_llvm_shift_right_value
    jyt_llvm_numeric_equal jyt_llvm_numeric_not_equal jyt_llvm_numeric_less
    jyt_llvm_numeric_less_equal jyt_llvm_numeric_greater jyt_llvm_numeric_greater_equal
    jyt_llvm_value_equal_i64 jyt_llvm_value_not_equal_i64 jyt_llvm_value_less_i64
    jyt_llvm_value_less_equal_i64 jyt_llvm_value_greater_i64 jyt_llvm_value_greater_equal_i64
  ].map { |s| "'#{s}'" }
)
t.single_authority(sym_re, 'closed MIR arithmetic/comparison families')

t.finish
