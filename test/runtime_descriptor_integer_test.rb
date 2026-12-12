# frozen_string_literal: true

# Checked integer arithmetic (i64 -> managed Int promotion, Int ** Int) and checked Value->Int extraction
# through runtime descriptors (docs/developers/runtime-descriptor.md, migration step 2).
#
# Observable contract, through the public phase driver and the native products:
#   1. The fixture prints the same output through LLVM and through the C bootstrap route under
#      JYT_RC_ASSERT=1, and the counted tally loop still verifies (its element bump stays a raw i64 add).
#   2. JytMirVerify refuses, before either backend emits code, a family operation whose contract is missing
#      its descriptor, names another descriptor, implements a different semantic operator, lies about the
#      C ABI, the C `long` data-model requirement, effects or ownership, or claims an extraction cannot fail
#      without the canonical range proof that discharges its failure.
#   3. Win64 LLVM declares the C `long` parameters of the power helper and the result of the checked
#      extraction as i32 (audit finding 31), and the bootstrap C declares the exact descriptor prototypes.
#   4. The descriptors are the only authority for both families: no MIR phase or backend matches their C
#      symbols, the dead promote helpers and the unused checked_int_value helper are gone from the compiler
#      and the schema, and the symbol predicate verify_checked_int_extract? no longer exists.
require_relative 'support/runtime_descriptor_harness'
require_relative 'support/llvm_intrinsic_abi'

H = RuntimeDescriptorHarness
FIXTURE = File.join(H::ROOT, 'test', 'fixtures', 'compiler', 'runtime_descriptor_integer.jyt')
EXPECTED = <<~OUT
  18446744073709551616
  -15
  4
  13835058055282163712
  12157665459056928801
  9223372036854775806
  [1,2,1]
  8
OUT
OPCODES = %w[i64_add_mi i64_sub_mi i64_mul_mi i64_div_mi i64_neg_mi i64_shl_mi int_pow_value checked_int_i64 checked_mi_value].freeze

t = H::Run.new('runtime_descriptor_integer')
owned, owned_path = t.owned(FIXTURE, 'integer')
ops = H::Run.ops(owned)
by = ->(opc) { ->(op) { H::Run.physical(op)['opcode'] == opc } }
present = OPCODES.select { |s| ops.any?(&by.call(s)) }
missing = OPCODES - present - %w[checked_int_i64]
abort "runtime_descriptor_integer: fixture does not exercise #{missing.join(', ')}" unless missing.empty?

# --- 1. every family operation uses its closed MIR opcode with nil runtime ------------------------
present.each do |opc|
  fam = ops.select(&by.call(opc))
  t.check(fam.all? { |op| H::Run.physical(op)['runtime'].nil? && !H::Run.physical(op).key?('descriptor') }, "every #{opc} contract is closed MIR with nil runtime (#{fam.size} ops)")
end
ok, log = t.phase('verify-mir', owned_path, File.join(t.out, 'integer.verified.json'))
t.check(ok, "verify-mir accepts the fixture#{ok ? '' : ": #{log[0, 300]}"}")

# --- 2. verifier-only negative controls ----------------------------------------------------------
any = /"code":"verify_[a-z0-9_]+"/
add = by.call('i64_add_mi')
mutants = {
  'add_legacy_descriptor' => [t.mutate(owned, add) { |c, _| c['descriptor'] = 12_345 }, any],
  'add_runtime_symbol_lie' => [t.mutate(owned, add) { |c, _| c['runtime'] = 'jyt_llvm_i64_add_mi' }, any],
  'add_as_subtract_opcode' => [t.mutate(owned, add) { |c, _| c['opcode'] = 'i64_sub_mi' }, any],
  'add_abi_lie' => [t.mutate(owned, add) { |c, _| c['abi']['arguments'] = %w[double double] }, any],
  'add_result_borrowed_lie' => [t.mutate(owned, add) { |c, _| c['ownership']['result'] = 'none' }, any],
  'div_cannot_fail_lie' => [t.mutate(owned, by.call('i64_div_mi')) { |c, _| c['effects']['may_fail'] = false }, any],
  'pow_abi_lie' => [t.mutate(owned, by.call('int_pow_value')) { |c, _| c['abi']['arguments'] = %w[double double] }, any],
  'checked_mi_cannot_fail_without_proof' => [t.mutate(owned, by.call('checked_mi_value')) { |c, _| c['effects']['may_fail'] = false }, any],
  'checked_mi_long_result_lie' => [t.mutate(owned, by.call('checked_mi_value')) { |c, _| c['abi']['result'] = 'long' }, any]
}
t.refuse_all(mutants)

# --- 3. native execution, exact prototypes and the Win64 C-long width ----------------------------
c_text = t.native(FIXTURE, EXPECTED)
['extern JytValue* jyt_llvm_int_pow_value(long, long);', 'extern JytValue* jyt_llvm_i64_div_mi(int64_t, int64_t);',
 'extern JytValue* jyt_llvm_checked_mi_value(JytValue*);'].each do |decl|
  t.check(c_text.include?(decl), "bootstrap C declares #{decl}")
end
verified = File.join(t.out, 'integer.verified.json')
win_ll = File.join(t.out, 'integer.win64.ll')
ok, log = t.phase('--target', 'x86_64-pc-windows-msvc', 'emit-llvm', verified, win_ll)
t.check(ok, "emit-llvm targets Win64#{ok ? '' : ": #{log[0, 300]}"}")
if ok
  mod = LlvmIntrinsicAbi.probe_module(win_ll)
  pow_decl = mod.decl('jyt_llvm_int_pow_value')
  t.check(pow_decl&.signature?('i32', 'i32', returns: 'ptr'), 'Win64 LLVM passes the power helper its C long operands as i32')
end

# --- 4. one authority -----------------------------------------------------------------------------
t.single_authority(/'jyt_llvm_(?:i64_(?:add|sub|mul|div|neg|shl)_mi|int_(?:add|sub|mul|div|neg|shl)_promote|int_pow_value|checked_int_i64|checked_mi_value|checked_int_value)'/,
                   'checked integer / checked extraction')
verify_text = File.read(File.join(H::ROOT, 'stdlib', 'JytMirVerify.jyt'))
t.check(!verify_text.include?('verify_checked_int_extract?'), 'JytMirVerify has no verify_checked_int_extract? symbol predicate')
t.finish
