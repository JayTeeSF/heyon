# End-to-end verified MIR -> mechanical LLVM IR -> clang -x ir -Werror -> native Mach-O execution tests.
require 'json'
require 'open3'
require 'digest'
require 'fileutils'
require_relative 'support/real_ir_graph_fixture'
require_relative 'support/llvm_intrinsic_abi'

ROOT = File.expand_path('..', __dir__)
OUT = if ENV.key?('OUT')
        out_dir = File.expand_path(ENV.fetch('OUT'))
        raise 'fresh output directory required' if File.exist?(out_dir)
        out_dir
      else
        default_dir = File.join(ROOT, 'build', 'evidence-out', "llvm-exec-test-#{Process.pid}")
        FileUtils.rm_rf(default_dir)
        default_dir
      end
FileUtils.mkdir_p(OUT)

BUILD_ROOT = if File.executable?(File.join(ROOT, 'build', 'hey-selfc-pipeline-product')) || File.executable?(File.join(ROOT, 'build', 'hey-selfc-pipeline'))
               ROOT
             elsif ENV['HEY_ROOT'] && !ENV['HEY_ROOT'].empty?
               File.expand_path(ENV['HEY_ROOT'])
             else
               ROOT
             end

ENV['XDG_CACHE_HOME'] = File.join(OUT, 'xdg-cache')
ENV['HEY_CACHE_HOME'] = File.join(OUT, 'hey-cache')
ENV['HEY_PARSER_CACHE_DIR'] = File.join(OUT, 'hey-cache', 'parser')
ENV['TMPDIR'] ||= '/private/tmp'
ENV['HEY_ROOT'] = BUILD_ROOT
ENV['HEY_STDLIB_PATH'] = File.join(ROOT, 'stdlib')
FileUtils.mkdir_p(ENV['XDG_CACHE_HOME'])

DRIVER = File.expand_path(
  [ENV['LLVM_PIPELINE'], ENV['VERIFY_PIPELINE'], ENV['PIPELINE'], ENV['HEY_PIPELINE_BIN']].find { |v| v && !v.empty? } ||
  [File.join(ROOT, 'build', 'hey-selfc-pipeline-product'), File.join(BUILD_ROOT, 'build', 'hey-selfc-pipeline-product')].find { |p| File.executable?(p) } ||
  File.join(ROOT, 'build', 'hey-selfc-pipeline-product')
)

def need(ok, message)
  raise message unless ok
end

OPENSSL_FLAGS_BIN = [File.join(ROOT, 'bin/subcmds/heyon-openssl-flags'), File.join(BUILD_ROOT, 'bin/subcmds/heyon-openssl-flags')].find { |p| File.executable?(p) } || File.join(ROOT, 'bin/subcmds/heyon-openssl-flags')
OPENSSL_CFLAGS = `#{OPENSSL_FLAGS_BIN} cflags`.strip.split
OPENSSL_LIBS   = `#{OPENSSL_FLAGS_BIN} libs`.strip.split

RUNTIME_OBJ = File.expand_path(ENV.fetch('RUNTIME_OBJ', File.join(ROOT, 'build', 'evidence-out', 'hey_runtime.o')))
unless File.exist?(RUNTIME_OBJ)
  FileUtils.mkdir_p(File.dirname(RUNTIME_OBJ))
  cmd = [
    'clang', '-std=c11', '-O2', '-g', '-fno-common', '-ffunction-sections', '-fdata-sections',
    '-DHEY_RUNTIME_TEST_HOOKS=1', "-I#{File.join(ROOT, 'runtime')}", *OPENSSL_CFLAGS,
    '-c', File.join(ROOT, 'runtime/hey_runtime_bundle.c'), '-o', RUNTIME_OBJ
  ]
  out_c, err_c, st_c = Open3.capture3(*cmd)
  raise "failed to compile hey_runtime_bundle.c: #{out_c}\n#{err_c}" unless st_c.success?
end

EXTRA_RUNTIME_OBJS = []
COMPILER_NODES_SRC = File.join(ROOT, 'runtime/hey_compiler_nodes_bundle.c')
if File.exist?(COMPILER_NODES_SRC)
  nodes_obj = File.join(File.dirname(RUNTIME_OBJ), 'hey_compiler_nodes.o')
  unless File.exist?(nodes_obj)
    cmd_n = [
      'clang', '-std=c11', '-O2', '-g', '-fno-common', '-ffunction-sections', '-fdata-sections',
      '-DHEY_RUNTIME_TEST_HOOKS=1', "-I#{File.join(ROOT, 'runtime')}", "-I#{File.join(ROOT, 'compiler/generated')}",
      '-c', COMPILER_NODES_SRC, '-o', nodes_obj
    ]
    out_n, err_n, st_n = Open3.capture3(*cmd_n)
    raise "failed to compile hey_compiler_nodes_bundle.c: #{out_n}\n#{err_n}" unless st_n.success?
  end
  EXTRA_RUNTIME_OBJS << nodes_obj
end

def run_phase(phase, input_path, output_path)
  Open3.capture3(DRIVER, phase, input_path, output_path)
end

MIR_ENVELOPE = begin
  probe_hey = File.join(OUT, 'envelope_probe.hey')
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

def wrap_mir_envelope(mir_hash)
  return mir_hash if mir_hash.key?(:format) || mir_hash.key?('format')
  base = MIR_ENVELOPE.merge(mir_hash)
  base.delete('source_identity') if base.key?('source_identity') && base['source_identity'].nil?
  base[:source_identity] = MIR_ENVELOPE[:source_identity] if base[:source_identity].nil? && base['source_identity'].nil?
  base
end

def compile_hey_source_to_ll(name, hey_path)
  adm = File.join(OUT, "#{name}.admitted.json")
  hir = File.join(OUT, "#{name}.hir.json")
  mir = File.join(OUT, "#{name}.mir.json")
  phy = File.join(OUT, "#{name}.phys.json")
  own = File.join(OUT, "#{name}.own.json")
  ver = File.join(OUT, "#{name}.verified.json")
  ll  = File.join(OUT, "#{name}.ll")

  [
    ['resolve-source', hey_path, adm],
    ['emit-hir', adm, hir],
    ['lower-mir', hir, mir],
    ['plan-mir', mir, phy],
    ['own-mir', phy, own],
    ['verify-mir', own, ver],
    ['emit-llvm', ver, ll]
  ].each do |phase, inp, outp|
    _, err, st = run_phase(phase, inp, outp)
    need(st.success?, "#{name} failed at #{phase}: #{err}")
  end
  [JSON.parse(File.read(ver)), ll]
end

def emit_mir_hash_to_ll(name, mir_hash)
  in_json = File.join(OUT, "#{name}.mir.in.json")
  ver_json = File.join(OUT, "#{name}.verified.json")
  ll_path = File.join(OUT, "#{name}.ll")
  File.write(in_json, JSON.generate(wrap_mir_envelope(mir_hash)))
  _, err_v, st_v = run_phase('verify-mir', in_json, ver_json)
  need(st_v.success?, "#{name} verify-mir failed: #{err_v}")
  _, err_l, st_l = run_phase('emit-llvm', ver_json, ll_path)
  need(st_l.success?, "#{name} emit-llvm failed: #{err_l}")
  ll_path
end

def clang_ir_to_obj(ll_path, obj_path)
  cmd = ['clang', '-x', 'ir', '-Werror', '-Wno-override-module', '-O1', '-c', ll_path, '-o', obj_path]
  out, err, st = Open3.capture3(*cmd)
  need(st.success?, "clang -x ir -Werror failed on #{ll_path}:\n#{out}\n#{err}")
  obj_path
end

DEAD_STRIP_FLAG = RUBY_PLATFORM.include?('darwin') ? '-Wl,-dead_strip' : '-Wl,--gc-sections'
OBJ_SYM_PREFIX = RUBY_PLATFORM.include?('darwin') ? '_' : ''
LLVM_OBJCOPY = (
  %w[/opt/homebrew/opt/llvm/bin /opt/homebrew/bin /usr/local/opt/llvm/bin /usr/bin] +
  ENV.fetch('PATH', '').split(File::PATH_SEPARATOR)
).uniq.map { |d| File.join(d, 'llvm-objcopy') }.find { |p| File.file?(p) && File.executable?(p) }
need(!LLVM_OBJCOPY.nil?, 'llvm-objcopy is required for typed object symbol renaming')

def build_standalone_macho(name, ll_path)
  obj = clang_ir_to_obj(ll_path, File.join(OUT, "#{name}.o"))
  bin = File.join(OUT, "#{name}.bin")
  cmd = ['clang', obj, RUNTIME_OBJ, *EXTRA_RUNTIME_OBJS, DEAD_STRIP_FLAG, *OPENSSL_LIBS, '-lm', '-lpthread', '-o', bin]
  out, err, st = Open3.capture3(*cmd)
  need(st.success?, "link failed for #{name}:\n#{out}\n#{err}")
  bin
end

def build_c_harness_macho(name, obj_paths, c_source)
  c_path = File.join(OUT, "#{name}_harness.c")
  h_obj  = File.join(OUT, "#{name}_harness.o")
  bin    = File.join(OUT, "#{name}_harness.bin")
  File.write(c_path, c_source)
  out1, err1, st1 = Open3.capture3(
    'clang', '-std=c11', '-O1', '-Wall', '-Werror', '-DHEY_RUNTIME_TEST_HOOKS=1',
    "-I#{File.join(ROOT, 'runtime')}", '-c', c_path, '-o', h_obj
  )
  need(st1.success?, "harness C compile failed for #{name}:\n#{out1}\n#{err1}")
  out2, err2, st2 = Open3.capture3('clang', *obj_paths, h_obj, RUNTIME_OBJ, *EXTRA_RUNTIME_OBJS, DEAD_STRIP_FLAG, *OPENSSL_LIBS, '-lm', '-lpthread', '-o', bin)
  need(st2.success?, "harness link failed for #{name}:\n#{out2}\n#{err2}")
  bin
end

def run_native(bin, *args, extra_env: {})
  env = { 'HEY_RC_ASSERT' => '1' }.merge(extra_env)
  Open3.capture3(env, bin, *args)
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
  return 'HeyValue*' if mir_box_rep?(id)
  case id
  when mir_rep_id('string16') then 'HeyStr'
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

def make_contract(_opcode, op_reps, res_rep, op_own, res_own, runtime: nil, proof: nil, literal: nil, sds_bridge: nil, capacity: nil, pure_read: nil, may_fail: false, allocates: false, fresh: nil, orig_op: nil, key: nil, use_ic: nil)
  reps = op_reps.map { |r| mir_rep_id(r) }
  r_rep = mir_rep_id(res_rep)
  norm_proof = if proof.is_a?(Hash) && proof.key?(:kind)
                 proof.merge(kind: mir_proof_id(proof[:kind]))
               else
                 proof
               end
  eff = { may_fail: may_fail, allocates: allocates }
  eff[:pure_read] = pure_read unless pure_read.nil?
  eff[:fresh] = fresh unless fresh.nil?
  c = {
    runtime: runtime,
    operand_representations: reps,
    result_representation: r_rep,
    effects: eff,
    ownership: { operands: op_own.map { |o| mir_own_id(o) }, result: mir_own_id(res_own) },
    proof: norm_proof
  }
  unless literal.nil?
    lit = literal.is_a?(Hash) ? literal.dup : literal
    if lit.is_a?(Hash) && lit.key?(:bytes) && !lit.key?(:byte_length)
      lit[:byte_length] = lit[:bytes].length
    end
    c[:literal] = lit
  end
  c[:sds_bridge] = sds_bridge unless sds_bridge.nil?
  c[:capacity] = capacity unless capacity.nil?
  c[:orig_op] = mir_op_id(orig_op) unless orig_op.nil?
  c[:key] = key unless key.nil?
  c[:use_ic] = use_ic unless use_ic.nil?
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

rows = []
record_case = lambda do |name, category, &blk|
  row = { name: name, category: category, passed: false }
  begin
    blk.call(row)
    row[:passed] = true
  rescue => e
    row[:failure] = e.message
  end
  puts JSON.generate(row)
  rows << row
end

# ==============================================================================
# CATEGORY 1: Real .hey Source Fixtures, Recursion, @main Entry, musttail, and Unwind Cleanup
# ==============================================================================

record_case.call('cat1_all_16_real_ir_correction_fixtures_native_exec', 'cat1_real_hey_programs') do |row|
  fixture_names = %w[
    local_chain local_bool local_snapshot arithmetic boolean float
    dynamic_parameter branch_merge while_sum branch_early_return
    branch_nested_local_call short_circuit dynamic_comparison
    intermediate_overflow huge_exact_integer negate_minimum
  ]
  objs = []
  decls = []
  checks = []

  add_int_check = lambda do |sym, rep, expected_c_lit, err_code|
    if rep == mir_rep_id('i64')
      decls << "int64_t #{sym}(void);"
      checks << "if (#{sym}() != #{expected_c_lit}) return #{err_code};"
    else
      decls << "HeyValue *#{sym}(void);"
      checks << "{ HeyValue *v = #{sym}(); if (hey_llvm_checked_int_i64(v) != #{expected_c_lit}) return #{err_code}; hey_llvm_release_value_ptr(v); }"
    end
  end

  fixture_names.each do |fname|
    src = File.join(ROOT, 'test/fixtures/compiler/real_ir_correction', "#{fname}.hey")
    ver, ll = compile_hey_source_to_ll("fix_#{fname}", src)
    # Rename symbols uniquely per fixture object via llvm-objcopy so all 16 link into one fast native test binary
    raw_obj = clang_ir_to_obj(ll, File.join(OUT, "fix_#{fname}_raw.o"))
    primary_fn = ver['functions'].find { |f| f['target']['id'] == 0 } || ver['functions'][0]
    redefine_args = []
    ver['functions'].each_with_index do |fn_ir, fidx|
      tinfo = ver['targets'].find { |t| t['target'] == fn_ir['target'] }
      osym = tinfo['symbol']
      usym = (fn_ir == primary_fn) ? "fixsym_#{fname}" : "fixsym_#{fname}_sub#{fidx}"
      redefine_args << '--redefine-sym' << "#{OBJ_SYM_PREFIX}#{osym}=#{OBJ_SYM_PREFIX}#{usym}"
    end
    fn_info = ver['targets'].find { |t| t['target'] == primary_fn['target'] }
    uniq_sym = "fixsym_#{fname}"
    uniq_obj = File.join(OUT, "fix_#{fname}.o")
    out_oc, err_oc, st_oc = Open3.capture3(LLVM_OBJCOPY, *redefine_args, raw_obj, uniq_obj)
    need(st_oc.success?, "llvm-objcopy failed on #{raw_obj}: #{out_oc} #{err_oc}")
    objs << uniq_obj

    res_rep = fn_info['signature']['result']['representation']
    case fname
    when 'local_chain'
      add_int_check.call(uniq_sym, res_rep, '8', 11)
    when 'local_bool', 'boolean'
      decls << "_Bool #{uniq_sym}(void);"
      checks << "if (!#{uniq_sym}()) return 12;"
    when 'local_snapshot'
      add_int_check.call(uniq_sym, res_rep, '2', 13)
    when 'arithmetic'
      add_int_check.call(uniq_sym, res_rep, '7', 14)
    when 'float'
      decls << "double #{uniq_sym}(void);"
      checks << "if (#{uniq_sym}() != 1.5) return 15;"
    when 'dynamic_parameter'
      decls << "HeyValue *#{uniq_sym}(HeyValue *);"
      checks << "{ HeyValue *in = hey_llvm_int_value(42); HeyValue *out = #{uniq_sym}(in); hey_llvm_release_value_ptr(in); if (hey_llvm_checked_int_i64(out) != 42) return 16; hey_llvm_release_value_ptr(out); }"
    when 'branch_merge'
      add_int_check.call(uniq_sym, res_rep, '7', 17)
    when 'while_sum'
      add_int_check.call(uniq_sym, res_rep, '10', 18)
    when 'branch_early_return'
      add_int_check.call(uniq_sym, res_rep, '9', 19)
    when 'branch_nested_local_call'
      add_int_check.call(uniq_sym, res_rep, '3', 20)
    when 'short_circuit'
      decls << "_Bool #{uniq_sym}(void);"
      checks << "if (#{uniq_sym}()) return 21;"
    when 'dynamic_comparison'
      decls << "_Bool #{uniq_sym}(HeyValue *);"
      checks << "{ HeyValue *nv = hey_llvm_nil_value(); HeyValue *iv = hey_llvm_int_value(5); if (!#{uniq_sym}(nv) || #{uniq_sym}(iv)) return 22; hey_llvm_release_value_ptr(nv); hey_llvm_release_value_ptr(iv); }"
    when 'intermediate_overflow'
      add_int_check.call(uniq_sym, res_rep, '9223372036854775807LL', 23)
    when 'huge_exact_integer'
      decls << "HeyValue *#{uniq_sym}(void);"
      checks << <<~C
        {
          HeyValue *v = #{uniq_sym}();
          HeyStr s = hey_llvm_to_s_value_string(v);
          const char *exp = "1606938044258990275541962092341162602522202993782792835301376";
          if (hey_str_length(&s) != strlen(exp) || memcmp(hey_str_data(&s), exp, strlen(exp)) != 0) return 24;
          hey_llvm_string_release(&s);
          hey_llvm_release_value_ptr(v);
        }
      C
    when 'negate_minimum'
      decls << "HeyValue *#{uniq_sym}(void);"
      checks << <<~C
        {
          HeyValue *v = #{uniq_sym}();
          HeyStr s = hey_llvm_to_s_value_string(v);
          const char *exp = "9223372036854775808";
          if (hey_str_length(&s) != strlen(exp) || memcmp(hey_str_data(&s), exp, strlen(exp)) != 0) return 25;
          hey_llvm_string_release(&s);
          hey_llvm_release_value_ptr(v);
        }
      C
    end
  end

  c_code = <<~C
    #include <stdint.h>
    #include <stdbool.h>
    #include <string.h>
    #include "hey_runtime.h"
    #{decls.join("\n")}
    static int64_t run_all(void) {
      #{checks.join("\n  ")}
      return 0;
    }
    int main(void) {
      hey_runtime_init();
      int64_t rc = hey_runtime_run_entry(run_all);
      hey_runtime_shutdown();
      return (int)rc;
    }
  C
  bin = build_c_harness_macho('all_16_fixtures', objs, c_code)
  out, err, st = run_native(bin)
  need(st.success?, "16 fixtures native binary failed (exit #{st.exitstatus}): #{out} #{err}")
  row[:fixtures_executed] = fixture_names.length
end

record_case.call('cat1_standalone_hey_program_recursion_json_files_and_fail70', 'cat1_real_hey_programs') do |row|
  # Part A: Pure .hey standalone program with while-loop gcd + multi-function call graph + @main entry (zero C harness!)
  hey_prog = File.join(OUT, 'standalone_prog.hey')
  File.write(hey_prog, <<~HEY)
    fn gcd(a, b)
      let x = a
      let y = b
      while y != 0
        let r = x - (x / y) * y
        set x = y
        set y = r
      end
      return x
    end

    fn lcm_pair(a, b)
      let g = gcd(a, b)
      return (a / g) * b
    end

    fn run_entry()
      if gcd(1071, 462) != 21 or lcm_pair(12, 18) != 36
        let bad = 1 / 0
        return bad
      end
      return 0
    end
  HEY

  ver_prog, _ = compile_hey_source_to_ll('standalone_prog_lib', hey_prog)
  ver_prog['entry'] = ver_prog['functions'].select { |f| f['target']['unit'] == 0 && !f.key?('worker_of') }.last['target']
  ver_prog['entry_returns_status'] = true
  ll = emit_mir_hash_to_ll('standalone_prog', ver_prog)
  # Verify no unreferenced HeyCompilerIntrinsics symbols were emitted in declare list
  prog_mod = LlvmIntrinsicAbi.probe_module(ll)
  need((prog_mod.symbol_names | prog_mod.called_symbols).none? { |s| s.include?('hey_compiler_') },
       'LLVM IR must never declare unreferenced HeyCompilerIntrinsics symbols')
  main_fn = prog_mod.fn('main')
  need(main_fn&.linkage == 'external' && main_fn.signature?('i32', 'ptr', returns: 'i32'),
       'program module must emit C @main wrapper')

  bin = build_standalone_macho('standalone_prog', ll)
  _, err_prog, st_prog = run_native(bin)
  need(st_prog.success?, "standalone_prog failed (exit #{st_prog.exitstatus}): #{err_prog}")

  # Exercise JSON and Files through their current source modules and native LLVM route.
  io_source = File.join(OUT, 'standalone_io.hey')
  File.write(io_source, <<~HEY)
    import 'stdlib:Cli'
    import 'stdlib:Files'
    import 'stdlib:Json'

    fn fib(n)
      if n <= 1
        return n
      end
      return fib(n - 1) + fib(n - 2)
    end

    fn even?(n)
      if n == 0
        return true
      end
      return odd?(n - 1)
    end

    fn odd?(n)
      if n == 0
        return false
      end
      return even?(n - 1)
    end

    program
      let args = Cli.args()
      if len(args) != 2
        fail 'expected input and output paths'
      end
      let input = Json.decode(Files.read_text(args[0]))
      let output = {fib10: fib(input.n), even14: even?(14), odd14: odd?(14)}
      let written = Files.write_atomic(args[1], Json.encode(output))
      if !written.ok
        fail written.error
      end
    end
  HEY

  _, io_ll = compile_hey_source_to_ll('standalone_io_mir', io_source)
  io_mod = LlvmIntrinsicAbi.probe_module(io_ll)
  need((io_mod.symbol_names | io_mod.called_symbols).none? { |s| s.include?('hey_compiler_') },
       'standalone_io_mir must never declare unreferenced HeyCompilerIntrinsics symbols')
  io_main = io_mod.fn('main')
  need(io_main&.linkage == 'external' && io_main.signature?('i32', 'ptr', returns: 'i32'),
       'standalone_io_mir must emit C @main wrapper')
  io_bin = build_standalone_macho('standalone_io_mir', io_ll)

  in_json = File.join(OUT, 'prog_in.json')
  out_json = File.join(OUT, 'prog_out.json')
  File.write(in_json, JSON.generate(n: 10))

  _, err_ok, st_ok = run_native(io_bin, in_json, out_json)
  need(st_ok.success?, "standalone_io_mir failed: #{err_ok}")
  decoded = JSON.parse(File.read(out_json))
  need(decoded == { 'fib10' => 55, 'even14' => true, 'odd14' => false }, "unexpected output: #{decoded.inspect}")

  # Calling with wrong argv triggers `fail` -> exit code 1 cleanly under Ruling B3 & HEY_RC_ASSERT=1!
  _, err_fail, st_fail = run_native(io_bin)
  need([1, 70].include?(st_fail.exitstatus), "expected exit 1 on fail, got #{st_fail.exitstatus}: #{err_fail}")
  row[:result] = decoded.merge('gcd_1071_462' => 21, 'lcm_12_18' => 36)
  row[:fail_exit] = st_fail.exitstatus
end

record_case.call('cat1_linkonce_odr_musttail_100k_and_cleanup_frame_unwind', 'cat1_real_hey_programs') do |row|
  # Function 0: linkonce_odr musttail tail-recursive sum(n, acc) executed for n = 100,000
  worker_sig = make_sig([slot('Int', 'i64', 'none'), slot('Int', 'i64', 'none')], slot('Int', 'i64', 'none'), may_fail: false, allocates: false)
  i64_unbounded_proof = {
    kind: 'integer_operation_range',
    operands: [{ min: -(1 << 63), max: (1 << 63) - 1 }, { min: -(1 << 63), max: (1 << 63) - 1 }],
    result: { min: -(1 << 63), max: (1 << 63) - 1 }
  }
  # Use bounded parameters via mask/clamp? Even cleaner: tail countdown worker `tail_countdown(n, acc)`:
  # To satisfy independent range proof on raw i64 arithmetic without overflow, test n <= 0 ? acc : tail_countdown(0, acc) OR
  # use `hey_llvm_checked_int_i64` / proven range! Let's prove exact i64 range by clamping `n` into `0..100000`!
  # Wait: even simpler! Count down with `i64_subtract` when `n` comes from a constant `100000` inside `entry_runner()` -> wait: interprocedural range analysis joins parameter ranges as full i64, so in `tail_steps(n, steps)` we can decrement `n` via `hey_llvm_int_sub_promote`? No, `musttail` needs no live credits! How do we do raw `i64` decrement in `tail_steps` with proven non-overflowing range?
  # Look! If `n` is `i64` parameter (`[-2^63, 2^63-1]`), `n - 1` could underflow `-2^63` ONLY if `n == -2^63`!
  # What if we test `n % 1000000` (`i64_modulo` with constant `1000000`, whose recomputed range in `HeyMirVerify` is `[-999999, 999999]`!) and subtract `1` (`[-1000000, 999998]`, 100% inside `fits_i64?`!)!!
  # GENIUS!! `n_bounded = n % 1000000` has range `[-999999, 999999]`, so `n_bounded - 1` has range `[-1000000, 999998]` — 100% proven `fits_i64?` by `HeyMirVerify`'s independent range analysis!
  w_vals = [
    val_rec(0, 'Int', 'i64'),  # param n
    val_rec(1, 'Int', 'i64'),  # param acc
    val_rec(2, 'Int', 'i64'),  # zero = 0
    val_rec(3, 'Bool', 'bool'),# n <= 0
    val_rec(4, 'Int', 'i64'),  # mod_bound = 200000
    val_rec(5, 'Int', 'i64'),  # n_bounded = n % 200000  (range -199999..199999)
    val_rec(6, 'Int', 'i64'),  # one = 1
    val_rec(7, 'Int', 'i64'),  # next_n = n_bounded - 1  (range -200000..199998)
    val_rec(8, 'Int', 'i64'),  # acc_b = acc % 1000000000000 (range -999999999999..999999999999)
    val_rec(9, 'Int', 'i64'),  # next_acc = acc_b + n_bounded
    val_rec(10, 'Int', 'i64')  # musttail result
  ]
  w_b0_ops = [
    op_rec('constant', 2, [], make_contract('i64_constant', [], 'i64', [], 'none'), value: 0),
    op_rec('binary', 3, [0, 2], make_contract('i64_less_equal', %w[i64 i64], 'bool', %w[none none], 'none'), operator: 'less_equal')
  ]
  w_b0_term = {
    op: MIR_OP['conditional_branch'], result: nil, operands: [3],
    attributes: { physical: make_contract('conditional_branch', ['bool'], 'void', ['none'], 'none') },
    edges: [{ target: 1, arguments: [], representations: [], ownership: [] }, { target: 2, arguments: [], representations: [], ownership: [] }],
    origin: nil
  }
  w_b2_ops = [
    op_rec('constant', 4, [], make_contract('i64_constant', [], 'i64', [], 'none'), value: 200_000),
    op_rec('binary', 5, [0, 4], make_contract('i64_modulo', %w[i64 i64], 'i64', %w[none none], 'none', proof: { kind: 'int_modulo_safe', result: { empty: false, min: -199_999, max: 199_999 } }), operator: 'modulo'),
    op_rec('constant', 6, [], make_contract('i64_constant', [], 'i64', [], 'none'), value: 1),
    op_rec('binary', 7, [5, 6], make_contract('i64_subtract', %w[i64 i64], 'i64', %w[none none], 'none', proof: { kind: 'int_op_range', result: { empty: false, min: -200_000, max: 199_998 } }), operator: 'subtract'),
    op_rec('constant', 8, [], make_contract('i64_constant', [], 'i64', [], 'none'), value: 1_000_000_000_000),
    op_rec('binary', 9, [1, 8], make_contract('i64_modulo', %w[i64 i64], 'i64', %w[none none], 'none', proof: { kind: 'int_modulo_safe', result: { empty: false, min: -999_999_999_999, max: 999_999_999_999 } }), operator: 'modulo'),
    op_rec('call', 10, [7, 9], make_contract('call', %w[i64 i64], 'i64', %w[none none], 'none'), target: { unit: 0, id: 0 }, signature: worker_sig, tail: 'musttail')
  ]
  # Add n_bounded into next_acc before musttail! Let's insert v11 = v9 + v5:
  w_vals[10] = val_rec(10, 'Int', 'i64') # next_acc = acc_b + n_bounded
  w_vals << val_rec(11, 'Int', 'i64')    # musttail res
  w_b2_ops[-1] = op_rec('binary', 10, [9, 5], make_contract('i64_add', %w[i64 i64], 'i64', %w[none none], 'none', proof: { kind: 'int_op_range', result: { empty: false, min: -1_000_000_199_998, max: 1_000_000_199_998 } }), operator: 'add')
  w_b2_ops << op_rec('call', 11, [7, 10], make_contract('call', %w[i64 i64], 'i64', %w[none none], 'none'), target: { unit: 0, id: 0 }, signature: worker_sig, tail: 'musttail')

  # Function 1: Track 4 cleanup_frame (`S` + `v` shadow slots) unwind test with real heap HEY_STR_OWNED + HeyValue*
  cf_sig = make_sig([slot('Bool', 'bool', 'none')], slot('Int', 'i64', 'none'))
  cf_vals = [
    val_rec(0, 'Bool', 'bool'),
    val_rec(1, 'String', 'string16'),
    val_rec(2, 'String', 'string16'),
    val_rec(3, 'String', 'string16', cleanup_slot: 0),
    val_rec(4, 'Value', 'dynamic', cleanup_slot: 1),
    val_rec(5, 'Int', 'i64')
  ]
  cf_b0_ops = [
    op_rec('constant', 1, [], make_contract('string16_inline_constant', [], 'string16', [], 'owned', literal: { bytes: 'unwind-clean'.bytes })),
    op_rec('constant', 2, [], make_contract('string16_inline_constant', [], 'string16', [], 'owned', literal: { bytes: 'up-heap!'.bytes })),
    op_rec('binary', 3, [1, 2], make_contract('str_concat', %w[string16 string16], 'string16', %w[borrow borrow], 'owned', may_fail: true, allocates: true), operator: 'add'),
    op_rec('drop', nil, [2], make_contract('drop_str', ['string16'], 'void', ['consume'], 'none')),
    op_rec('drop', nil, [1], make_contract('drop_str', ['string16'], 'void', ['consume'], 'none')),
    op_rec('convert', 4, [3], make_contract('str_box', ['string16'], 'dynamic', ['borrow'], 'owned', allocates: true)),
    op_rec('constant', 5, [], make_contract('i64_constant', [], 'i64', [], 'none'), value: 77)
  ]
  cf_b0_term = {
    op: MIR_OP['conditional_branch'], result: nil, operands: [0],
    attributes: { physical: make_contract('conditional_branch', ['bool'], 'void', ['none'], 'none') },
    edges: [{ target: 1, arguments: [], representations: [], ownership: [] }, { target: 2, arguments: [], representations: [], ownership: [] }],
    origin: nil
  }
  cf_b1_ops = [
    op_rec('drop', nil, [4], make_contract('drop_box', ['dynamic'], 'void', ['consume'], 'none')),
    op_rec('drop', nil, [3], make_contract('drop_str', ['string16'], 'void', ['consume'], 'none'))
  ]
  cf_b2_term = {
    op: MIR_OP['fail'], result: nil, operands: [4],
    attributes: { physical: make_contract('fail_borrowed', ['dynamic'], 'void', ['borrow'], 'none', may_fail: true) },
    edges: [], origin: nil
  }

  # Function 2: exported caller `hey_tail_sum_run(n)` invoking `linkonce_odr` `hey_tail_sum(n, 0)` so clang -O1 retains and executes the linkonce_odr worker
  run_tail_sig = make_sig([slot('Int', 'i64', 'none')], slot('Int', 'i64', 'none'), may_fail: false, allocates: false)
  rt_vals = [
    val_rec(0, 'Int', 'i64'),
    val_rec(1, 'Int', 'i64'),
    val_rec(2, 'Int', 'i64')
  ]
  rt_ops = [
    op_rec('constant', 1, [], make_contract('i64_constant', [], 'i64', [], 'none'), value: 0),
    op_rec('call', 2, [0, 1], make_contract('call', %w[i64 i64], 'i64', %w[none none], 'none'), target: { unit: 0, id: 0 }, signature: worker_sig)
  ]

  mir_mod = MIR_ENVELOPE.merge(
    scopes: base_scope_table,
    functions: [
      {
        scope: FN_SCOPE, target: { unit: 0, id: 0 }, linkage: mir_link_id('linkonce_odr'),
        parameters: [0, 1], result_type: mir_type_id('Int'), signature: worker_sig, values: w_vals,
        blocks: [
          { id: 0, scope: FN_SCOPE, parameters: [], operations: w_b0_ops, terminator: w_b0_term },
          { id: 1, scope: SUB_SCOPE, parameters: [], operations: [], terminator: ret_term([1], worker_sig) },
          { id: 2, scope: SUB_SCOPE, parameters: [], operations: w_b2_ops, terminator: ret_term([11], worker_sig) }
        ],
        entry: 0
      },
      {
        scope: FN_SCOPE, target: { unit: 0, id: 1 }, linkage: mir_link_id('external'),
        parameters: [0], result_type: mir_type_id('Int'), signature: cf_sig,
        cleanup_frame: {
          enabled: true, count: 2, kinds: 'Sv',
          slots: [{ slot_id: 0, tag: 'S', representation: mir_rep_id('string16') }, { slot_id: 1, tag: 'v', representation: mir_rep_id('dynamic') }]
        },
        values: cf_vals,
        blocks: [
          { id: 0, scope: FN_SCOPE, parameters: [], operations: cf_b0_ops, terminator: cf_b0_term },
          { id: 1, scope: SUB_SCOPE, parameters: [], operations: cf_b1_ops, terminator: ret_term([5], cf_sig) },
          { id: 2, scope: SUB_SCOPE, parameters: [], operations: [], terminator: cf_b2_term }
        ],
        entry: 0
      },
      {
        scope: FN_SCOPE, target: { unit: 0, id: 2 }, linkage: mir_link_id('external'),
        parameters: [0], result_type: mir_type_id('Int'), signature: run_tail_sig, values: rt_vals,
        blocks: [
          { id: 0, scope: FN_SCOPE, parameters: [], operations: rt_ops, terminator: ret_term([2], run_tail_sig) }
        ],
        entry: 0
      }
    ],
    targets: [
      { target: { unit: 0, id: 0 }, symbol: 'hey_tail_sum', linkage: mir_link_id('linkonce_odr'), signature: worker_sig },
      { target: { unit: 0, id: 1 }, symbol: 'hey_cf_unwind', linkage: mir_link_id('external'), signature: cf_sig },
      { target: { unit: 0, id: 2 }, symbol: 'hey_tail_sum_run', linkage: mir_link_id('external'), signature: run_tail_sig }
    ],
    entry: nil
  )

  ll = emit_mir_hash_to_ll('musttail_and_cf', mir_mod)
  mt_mod = LlvmIntrinsicAbi.probe_module(ll)
  tail_fn = mt_mod.fn('hey_tail_sum')
  need(tail_fn&.linkage == 'linkonce_odr' && tail_fn.return_type == 'i64', 'must emit linkonce_odr linkage')
  need(tail_fn.calls?('hey_tail_sum', tail: 'musttail', return_type: 'i64'), 'must emit musttail call')
  obj = clang_ir_to_obj(ll, File.join(OUT, 'musttail_and_cf.o'))

  c_code = <<~C
    #include <stdint.h>
    #include <stdbool.h>
    #include "hey_runtime.h"
    int64_t hey_tail_sum_run(int64_t n);
    int64_t hey_cf_unwind(_Bool ok);
    static int64_t run_fail_path(void) {
      return hey_cf_unwind(false);
    }
    int main(void) {
      hey_runtime_init();
      int64_t sum = hey_tail_sum_run(100000);
      if (sum != 5000050000LL) return 31;
      if (hey_cf_unwind(true) != 77) return 32;
      hey_runtime_error_silence_push();
      int64_t fail_status = hey_runtime_run_entry(run_fail_path);
      hey_runtime_error_silence_pop();
      if (fail_status != 70) return 33;
      HeyValue *allocs = hey_llvm_allocations_value();
      long live_str = hey_llvm_json_get_key_i64(allocs, HEY_SDS("string_backings_live"));
      hey_llvm_release_value_ptr(allocs);
      if (live_str != 0) return 34;
      hey_runtime_shutdown();
      return 0;
    }
  C
  bin = build_c_harness_macho('musttail_and_cf', [obj], c_code)
  out, err, st = run_native(bin, extra_env: { 'HEY_ALLOC_STATS' => '1' })
  need(st.success?, "musttail + cleanup_frame unwind failed (exit #{st.exitstatus}): #{out} #{err}")
  row[:tail_sum_100k] = 5_000_050_000
  row[:unwind_leaks] = 0
end

# ==============================================================================
# CATEGORY 2: Exact Arithmetic, BigInt Promotion, Mixed Comparison, Truthiness & Counted Ranges
# ==============================================================================

record_case.call('cat2_exact_arithmetic_promotion_mixed_cmp_truthiness_and_ranges', 'cat2_arithmetic_and_truthiness') do |row|
  hey_arith = File.join(OUT, 'exact_arith.hey')
  File.write(hey_arith, <<~HEY)
    fn promoted_add()
      let max_i64 = 9223372036854775807
      return max_i64 + 1
    end

    fn promoted_neg()
      let min_i64 = -9223372036854775807 - 1
      return -min_i64
    end

    fn exact_int_gt_f64()
      return 9007199254740993 > 9007199254740992.0
    end

    fn truthy_probe(v)
      if v
        return 1
      end
      return 0
    end

    fn sc_and()
      return false and (1 / 0 == 0)
    end

    fn sc_or()
      return true or (1 / 0 == 0)
    end
  HEY

  ver_arith, ll = compile_hey_source_to_ll('exact_arith', hey_arith)
  arith_obj = clang_ir_to_obj(ll, File.join(OUT, 'exact_arith.o'))
  fn_syms = ver_arith['functions'].select { |fn_ir| fn_ir['target']['unit'] == 0 && !fn_ir.key?('worker_of') }.map do |fn_ir|
    ver_arith['targets'].find { |t| t['target'] == fn_ir['target'] }['symbol']
  end
  need(fn_syms.length == 6, "expected 6 functions in exact_arith, got #{fn_syms.inspect}")
  sym_add, sym_neg, sym_cmp, sym_truthy, sym_and, sym_or = fn_syms

  c_arith = <<~C
    #include <stdint.h>
    #include <stdbool.h>
    #include <string.h>
    #include "hey_runtime.h"
    HeyValue *#{sym_add}(void);
    HeyValue *#{sym_neg}(void);
    _Bool #{sym_cmp}(void);
    int64_t #{sym_truthy}(HeyValue *);
    _Bool #{sym_and}(void);
    _Bool #{sym_or}(void);
    static int64_t run_checks(void) {
      const char *exp = "9223372036854775808";
      HeyValue *va = #{sym_add}();
      HeyStr sa = hey_llvm_to_s_value_string(va);
      if (hey_str_length(&sa) != strlen(exp) || memcmp(hey_str_data(&sa), exp, strlen(exp)) != 0) return 61;
      hey_llvm_string_release(&sa);
      hey_llvm_release_value_ptr(va);

      HeyValue *vn = #{sym_neg}();
      HeyStr sn = hey_llvm_to_s_value_string(vn);
      if (hey_str_length(&sn) != strlen(exp) || memcmp(hey_str_data(&sn), exp, strlen(exp)) != 0) return 62;
      hey_llvm_string_release(&sn);
      hey_llvm_release_value_ptr(vn);

      if (!#{sym_cmp}()) return 63;

      HeyValue *z_int = hey_llvm_int_value(0);
      HeyValue *z_flt = hey_llvm_float_value(0.0);
      HeyStr empty_s = hey_str_empty();
      HeyValue *e_str = hey_llvm_string_box(&empty_s);
      HeyValue *f_bol = hey_llvm_bool_value(0);
      HeyValue *n_val = hey_llvm_nil_value();

      int64_t t0 = #{sym_truthy}(z_int);
      int64_t t1 = #{sym_truthy}(z_flt);
      int64_t t2 = #{sym_truthy}(e_str);
      int64_t t3 = #{sym_truthy}(f_bol);
      int64_t t4 = #{sym_truthy}(n_val);

      hey_llvm_release_value_ptr(z_int);
      hey_llvm_release_value_ptr(z_flt);
      hey_llvm_release_value_ptr(e_str);
      hey_llvm_release_value_ptr(f_bol);
      hey_llvm_release_value_ptr(n_val);

      if (t0 != 1 || t1 != 1 || t2 != 1 || t3 != 0 || t4 != 0) return 64;
      if (#{sym_and}()) return 65;
      if (!#{sym_or}()) return 66;
      return 0;
    }
    int main(void) {
      hey_runtime_init();
      int64_t rc = hey_runtime_run_entry(run_checks);
      hey_runtime_shutdown();
      return (int)rc;
    }
  C
  bin = build_c_harness_macho('exact_arith', [arith_obj], c_arith)
  out_a, err_a, st_a = run_native(bin)
  need(st_a.success?, "exact_arith native checks failed (exit #{st_a.exitstatus}): #{out_a} #{err_a}")

  # Also execute range_i64 + range_extract_counted_i64 + i64_modulo directly in native code
  rng_sig = make_sig([], slot('Int', 'i64', 'none'))
  rng_vals = [
    val_rec(0, 'Int', 'i64'),          # 10
    val_rec(1, 'Int', 'i64'),          # 14
    val_rec(2, 'Range', 'range_i64'),  # 10..14 -> len 5, [3] == 13
    val_rec(3, 'Int', 'i64'),          # len == 5
    val_rec(4, 'Int', 'i64'),          # idx 3
    val_rec(5, 'Int', 'i64'),          # elem == 13
    val_rec(6, 'Int', 'i64'),          # hundred = 100
    val_rec(7, 'Int', 'i64'),          # elem_b = elem % 100 == 13 (range -99..99)
    val_rec(8, 'Range', 'range'),      # boxed range via hey_llvm_range_until_value
    val_rec(9, 'Range', 'range_i64'),  # extracted via range_extract_counted_i64
    val_rec(10, 'Int', 'i64'),         # extracted len == 5
    val_rec(11, 'Int', 'i64'),         # sum = elem_b + extracted_len = 18
    val_rec(12, 'Int', 'i64'),         # seven = 7
    val_rec(13, 'Int', 'i64')          # 18 % 7 = 4
  ]
  rng_ops = [
    op_rec('constant', 0, [], make_contract('i64_constant', [], 'i64', [], 'none'), value: 10),
    op_rec('constant', 1, [], make_contract('i64_constant', [], 'i64', [], 'none'), value: 14),
    op_rec('binary', 2, [0, 1], make_contract('range_closed_i64', %w[i64 i64], 'range_i64', %w[none none], 'none', proof: { kind: 'counted_range_i64' }), operator: 'range_closed'),
    op_rec('length', 3, [2], make_contract('range_length_i64', ['range_i64'], 'i64', ['none'], 'none')),
    op_rec('constant', 4, [], make_contract('i64_constant', [], 'i64', [], 'none'), value: 3),
    op_rec('index', 5, [2, 4], make_contract('range_index_i64', %w[range_i64 i64], 'i64', %w[none none], 'none')),
    op_rec('constant', 6, [], make_contract('i64_constant', [], 'i64', [], 'none'), value: 100),
    op_rec('binary', 7, [5, 6], make_contract('i64_modulo', %w[i64 i64], 'i64', %w[none none], 'none', proof: { kind: 'int_modulo_safe', result: { empty: false, min: -99, max: 99 } }), operator: 'modulo'),
    op_rec('convert', 8, [2], make_contract('range_until_box', ['range_i64'], 'range', ['none'], 'owned', allocates: true)),
    op_rec('convert', 9, [8], make_contract('range_extract_counted_i64', ['range'], 'range_i64', ['borrow'], 'none', proof: { kind: 'counted_range_i64' })),
    op_rec('drop', nil, [8], make_contract('drop_box', ['range'], 'void', ['consume'], 'none')),
    op_rec('length', 10, [9], make_contract('range_length_i64', ['range_i64'], 'i64', ['none'], 'none')),
    op_rec('binary', 11, [7, 10], make_contract('i64_add', %w[i64 i64], 'i64', %w[none none], 'none', proof: { kind: 'int_op_range', result: { empty: false, min: -99, max: (1 << 62) } }), operator: 'add'),
    op_rec('constant', 12, [], make_contract('i64_constant', [], 'i64', [], 'none'), value: 7),
    op_rec('binary', 13, [11, 12], make_contract('i64_modulo', %w[i64 i64], 'i64', %w[none none], 'none', proof: { kind: 'int_modulo_safe', result: { empty: false, min: -6, max: 6 } }), operator: 'modulo')
  ]

  rng_mod = MIR_ENVELOPE.merge(
    scopes: base_scope_table,
    functions: [{
      scope: FN_SCOPE, target: { unit: 0, id: 0 }, linkage: mir_link_id('external'),
      parameters: [], result_type: mir_type_id('Int'),
      signature: rng_sig, values: rng_vals,
      blocks: [{ id: 0, scope: FN_SCOPE, parameters: [], operations: rng_ops, terminator: ret_term([13], rng_sig) }],
      entry: 0
    }],
    targets: [{ target: { unit: 0, id: 0 }, symbol: 'hey_range_mod_entry', linkage: mir_link_id('external'), signature: rng_sig }],
    entry: { unit: 0, id: 0 },
    entry_returns_status: true
  )
  rng_ll = emit_mir_hash_to_ll('range_mod_exec', rng_mod)
  rng_bin = build_standalone_macho('range_mod_exec', rng_ll)
  _, rng_err, rng_st = run_native(rng_bin)
  need(rng_st.exitstatus == 4, "expected (13 + 5) % 7 == 4, got #{rng_st.exitstatus}: #{rng_err}")
  overflow_range = Marshal.load(Marshal.dump(rng_mod))
  overflow_range.fetch(:functions).first.fetch(:blocks).first.fetch(:operations)[1].fetch(:attributes)[:value] = (1 << 63) - 2
  invalid_input = File.join(OUT, 'range_mod_overflow.mir.json')
  invalid_output = File.join(OUT, 'range_mod_overflow.verified.json')
  File.write(invalid_input, JSON.generate(wrap_mir_envelope(overflow_range)))
  _, overflow_err, overflow_status = run_phase('verify-mir', invalid_input, invalid_output)
  need(!overflow_status.success? && overflow_err.include?('verify_unproved_i64_arithmetic'),
       "range arithmetic overflow must be refused: #{overflow_err}")
  need(!File.exist?(invalid_output), 'overflow range must publish no verified module')

  row[:results] = {
    promoted_add: '9223372036854775808',
    promoted_neg: '9223372036854775808',
    exact_int_gt_f64: true,
    truthy: [1, 1, 1, 0, 0],
    short_circuit: [false, true],
    range_mod_exit: rng_st.exitstatus
  }
end

# ==============================================================================
# CATEGORY 3: HeyStr 16-Byte ABI, Embedded NULs, HEY_STR_STATIC, borrow_slice & to_owned
# ==============================================================================

record_case.call('cat3_heystr_16byte_abi_embedded_nul_borrow_slice_and_to_owned', 'cat3_heystr_abi_and_borrows') do |row|
  # Function 0: returns promoted to_owned slice [2..15) of heap 16-byte string "0123456789abcdef" after dropping parent
  f0_sig = make_sig([], slot('String', 'string16', 'owned'))
  f0_vals = [
    val_rec(0, 'String', 'string16'),
    val_rec(1, 'Int', 'i64'),
    val_rec(2, 'Int', 'i64'),
    val_rec(3, 'String', 'string16', owner: 0),
    val_rec(4, 'String', 'string16')
  ]
  f0_ops = [
    op_rec('constant', 0, [], make_contract('string16_static_constant', [], 'string16', [], 'owned', literal: { bytes: '0123456789abcdef'.bytes }), value: '0123456789abcdef'),
    op_rec('constant', 1, [], make_contract('i64_constant', [], 'i64', [], 'none'), value: 2),
    op_rec('constant', 2, [], make_contract('i64_constant', [], 'i64', [], 'none'), value: 13),
    op_rec('borrow_slice', 3, [0, 1, 2], make_contract('borrow_slice', %w[string16 i64 i64], 'string16', %w[borrow none none], 'borrowed')),
    op_rec('to_owned', 4, [3, 0], make_contract('to_owned_str', %w[string16 string16], 'string16', %w[borrow borrow], 'owned', allocates: true)),
    op_rec('end_borrow', nil, [3, 0], make_contract('end_borrow', %w[string16 string16], 'void', %w[end_borrow_view borrow], 'none')),
    op_rec('drop', nil, [0], make_contract('drop_str', ['string16'], 'void', ['consume'], 'none'))
  ]

  # Function 1: embedded NUL bytes (length 15 > 12), HEY_STR_STATIC, HEY_STR_SHORT (0 & 12), borrow_slice with 0 extra allocs
  f1_sig = make_sig([slot('String', 'string16', 'borrow')], slot('Int', 'i64', 'none'))
  nul_bytes_a = [65, 0, 66, 0, 67, 68, 69, 70, 71, 72, 73, 74, 75, 0, 90] # len 15, ends with 90 ('Z')
  nul_bytes_b = [65, 0, 66, 0, 67, 68, 69, 70, 71, 72, 73, 74, 75, 0, 89] # len 15, differs ONLY after embedded NULs!
  f1_vals = [
    val_rec(0, 'String', 'string16'),             # borrowed param HeyStr by value ([2 x i64])
    val_rec(1, 'String', 'string16'),             # empty string16_empty_constant (len 0)
    val_rec(2, 'String', 'string16'),             # 12-byte inline short boundary
    val_rec(3, 'String', 'string16'),             # >12-byte HEY_STR_STATIC literal (nul_bytes_a)
    val_rec(4, 'String', 'string16'),             # >12-byte HEY_STR_STATIC literal (nul_bytes_b)
    val_rec(5, 'Bool', 'bool'),                   # equal(v3, v4) == false (full counted comparison past \0!)
    val_rec(6, 'Bool', 'bool'),                   # !equal(v3, v4) == true
    val_rec(7, 'Int', 'i64'),                     # start = 1
    val_rec(8, 'Int', 'i64'),                     # len = 14
    val_rec(9, 'String', 'string16', owner: 3),   # borrow_slice(v3, 1, 14) -> len 14 BORROWED view (0 heap allocs!)
    val_rec(10, 'Int', 'i64'),                    # len(v9) == 14
    val_rec(11, 'Int', 'i64'),                    # idx = 13
    val_rec(12, 'Int', 'i64'),                    # len1 = 1
    val_rec(13, 'String', 'string16', owner: 9),  # borrow_slice(v9, 13, 1) -> 'Z'
    val_rec(14, 'String', 'string16'),             # inline 'Z' ([90])
    val_rec(15, 'Bool', 'bool'),                  # equal(v13, 'Z') == true
    val_rec(16, 'Int', 'i64'),                    # len(param v0) == 12
    val_rec(17, 'Int', 'i64'),                    # 90 ('Z')
    val_rec(18, 'Int', 'i64'),                    # 14 + 90 == 104
    val_rec(19, 'Int', 'i64'),                    # 104 + 12 == 116
    val_rec(20, 'Int', 'i64')                     # -1 failure sentinel
  ]
  f1_b0_ops = [
    op_rec('constant', 1, [], make_contract('string16_empty_constant', [], 'string16', [], 'owned', literal: { bytes: [] })),
    op_rec('constant', 2, [], make_contract('string16_inline_constant', [], 'string16', [], 'owned', literal: { bytes: '0123456789ab'.bytes })),
    op_rec('constant', 3, [], make_contract('string16_static_constant', [], 'string16', [], 'owned', literal: { bytes: nul_bytes_a })),
    op_rec('constant', 4, [], make_contract('string16_static_constant', [], 'string16', [], 'owned', literal: { bytes: nul_bytes_b })),
    op_rec('binary', 5, [3, 4], make_contract('str_equal', %w[string16 string16], 'bool', %w[borrow borrow], 'none', pure_read: true), operator: 'equal'),
    op_rec('unary', 6, [5], make_contract('bool_not', ['bool'], 'bool', ['none'], 'none'), operator: 'logical_not'),
    op_rec('constant', 7, [], make_contract('i64_constant', [], 'i64', [], 'none'), value: 1),
    op_rec('constant', 8, [], make_contract('i64_constant', [], 'i64', [], 'none'), value: 14),
    op_rec('borrow_slice', 9, [3, 7, 8], make_contract('borrow_slice', %w[string16 i64 i64], 'string16', %w[borrow none none], 'borrowed')),
    op_rec('length', 10, [9], make_contract('str_len', ['string16'], 'i64', ['borrow'], 'none')),
    op_rec('constant', 11, [], make_contract('i64_constant', [], 'i64', [], 'none'), value: 13),
    op_rec('constant', 12, [], make_contract('i64_constant', [], 'i64', [], 'none'), value: 1),
    op_rec('borrow_slice', 13, [9, 11, 12], make_contract('borrow_slice', %w[string16 i64 i64], 'string16', %w[borrow none none], 'borrowed')),
    op_rec('constant', 14, [], make_contract('string16_inline_constant', [], 'string16', [], 'owned', literal: { bytes: [90] })),
    op_rec('binary', 15, [13, 14], make_contract('str_equal', %w[string16 string16], 'bool', %w[borrow borrow], 'none', pure_read: true), operator: 'equal'),
    op_rec('end_borrow', nil, [13, 9], make_contract('end_borrow', %w[string16 string16], 'void', %w[end_borrow_view borrow], 'none')),
    op_rec('end_borrow', nil, [9, 3], make_contract('end_borrow', %w[string16 string16], 'void', %w[end_borrow_view borrow], 'none')),
    op_rec('length', 16, [0], make_contract('str_len', ['string16'], 'i64', ['borrow'], 'none')),
    op_rec('drop', nil, [14], make_contract('drop_str', ['string16'], 'void', ['consume'], 'none')),
    op_rec('drop', nil, [4], make_contract('drop_str', ['string16'], 'void', ['consume'], 'none')),
    op_rec('drop', nil, [3], make_contract('drop_str', ['string16'], 'void', ['consume'], 'none')),
    op_rec('drop', nil, [2], make_contract('drop_str', ['string16'], 'void', ['consume'], 'none')),
    op_rec('drop', nil, [1], make_contract('drop_str', ['string16'], 'void', ['consume'], 'none'))
  ]
  f1_b0_term = {
    op: MIR_OP['conditional_branch'], result: nil, operands: [6],
    attributes: { physical: make_contract('conditional_branch', ['bool'], 'void', ['none'], 'none') },
    edges: [{ target: 1, arguments: [], representations: [], ownership: [] }, { target: 3, arguments: [], representations: [], ownership: [] }],
    origin: nil
  }
  f1_b1_term = {
    op: MIR_OP['conditional_branch'], result: nil, operands: [15],
    attributes: { physical: make_contract('conditional_branch', ['bool'], 'void', ['none'], 'none') },
    edges: [{ target: 2, arguments: [], representations: [], ownership: [] }, { target: 3, arguments: [], representations: [], ownership: [] }],
    origin: nil
  }
  f1_b2_ops = [
    op_rec('constant', 17, [], make_contract('i64_constant', [], 'i64', [], 'none'), value: 90),
    op_rec('binary', 18, [10, 17], make_contract('i64_add', %w[i64 i64], 'i64', %w[none none], 'none', proof: { kind: 'int_op_range', result: { empty: false, min: 0, max: 1_000_000_000_000 } }), operator: 'add'),
    op_rec('binary', 19, [18, 16], make_contract('i64_add', %w[i64 i64], 'i64', %w[none none], 'none', proof: { kind: 'int_op_range', result: { empty: false, min: 0, max: 10_000_000_000_000 } }), operator: 'add')
  ]
  f1_b3_ops = [
    op_rec('constant', 20, [], make_contract('i64_constant', [], 'i64', [], 'none'), value: -1)
  ]

  str_mod = MIR_ENVELOPE.merge(
    scopes: base_scope_table,
    functions: [
      {
        scope: FN_SCOPE, target: { unit: 0, id: 0 }, linkage: mir_link_id('external'),
        parameters: [], result_type: mir_type_id('String'),
        signature: f0_sig, values: f0_vals,
        blocks: [{ id: 0, scope: FN_SCOPE, parameters: [], operations: f0_ops, terminator: ret_term([4], f0_sig) }],
        entry: 0
      },
      {
        scope: FN_SCOPE, target: { unit: 0, id: 1 }, linkage: mir_link_id('external'),
        parameters: [0], result_type: mir_type_id('Int'),
        signature: f1_sig, values: f1_vals,
        blocks: [
          { id: 0, scope: FN_SCOPE, parameters: [], operations: f1_b0_ops, terminator: f1_b0_term },
          { id: 1, scope: SUB_SCOPE, parameters: [], operations: [], terminator: f1_b1_term },
          { id: 2, scope: SUB_SCOPE, parameters: [], operations: f1_b2_ops, terminator: ret_term([19], f1_sig) },
          { id: 3, scope: SUB_SCOPE, parameters: [], operations: f1_b3_ops, terminator: ret_term([20], f1_sig) }
        ],
        entry: 0
      }
    ],
    targets: [
      { target: { unit: 0, id: 0 }, symbol: 'hey_str_escape_slice', linkage: mir_link_id('external'), signature: f0_sig },
      { target: { unit: 0, id: 1 }, symbol: 'hey_str_nul_and_static_probe', linkage: mir_link_id('external'), signature: f1_sig }
    ],
    entry: nil
  )

  ll = emit_mir_hash_to_ll('heystr_abi', str_mod)
  obj = clang_ir_to_obj(ll, File.join(OUT, 'heystr_abi.o'))

  c_code = <<~C
    #include <stdint.h>
    #include <string.h>
    #include "hey_runtime.h"
    HeyStr hey_str_escape_slice(void);
    int64_t hey_str_nul_and_static_probe(HeyStr arg);
    int main(void) {
      hey_runtime_init();
      hey_allocations_reset();

      /* 1. STATIC + SHORT + BORROWED slice probe must leave 0 live heap string backings AND allocate 0 heap backings! */
      HeyStr short12 = hey_str_from_bytes("abcdefghijkl", 12);
      if (hey_str_class(&short12) != HEY_STR_SHORT) return 41;
      int64_t probe = hey_str_nul_and_static_probe(short12);
      /* 14 (slice len) + 90 ('Z') + 12 (short12 len) == 116 */
      if (probe != 116) return 42;

      HeyValue *a1 = hey_llvm_allocations_value();
      long live_after_static = hey_llvm_json_get_key_i64(a1, HEY_SDS("string_backings_live"));
      hey_llvm_release_value_ptr(a1);
      if (live_after_static != 0) return 43;

      /* 2. Promoted to_owned slice outlives dropped parent and releases cleanly to 0 live backings */
      HeyStr escaped = hey_str_escape_slice();
      if (hey_str_length(&escaped) != 13 || hey_str_class(&escaped) != HEY_STR_OWNED) return 44;
      if (memcmp(hey_str_data(&escaped), "23456789abcde", 13) != 0) return 45;
      hey_llvm_string_release(&escaped);

      HeyValue *a2 = hey_llvm_allocations_value();
      long live_final = hey_llvm_json_get_key_i64(a2, HEY_SDS("string_backings_live"));
      hey_llvm_release_value_ptr(a2);
      if (live_final != 0) return 46;

      hey_runtime_shutdown();
      return 0;
    }
  C
  bin = build_c_harness_macho('heystr_abi', [obj], c_code)
  out, err, st = run_native(bin, extra_env: { 'HEY_ALLOC_STATS' => '1' })
  need(st.success?, "HeyStr 16-byte ABI test failed (exit #{st.exitstatus}): #{out} #{err}")
  row[:probe] = 116
  row[:string_backings_live] = 0
end

# ==============================================================================
# CATEGORY 4: Perceus In-Place Reuse, LIFO Region Reclamation & Canonical Deterministic LLVM IR
# ==============================================================================

record_case.call('cat4_perceus_reuse_regions_and_canonical_determinism', 'cat4_reuse_regions_determinism') do |row|
  # Function 0: Perceus in-place reuse after borrow_field across diamond join + end_borrow,
  # PLUS hey_llvm_string_append_owned and hey_llvm_json_push_i64_owned reuse!
  f0_sig = make_sig([slot('Int', 'i64', 'none'), slot('Bool', 'bool', 'none')], slot('Object', 'object', 'owned'))
  f0_vals = [
    val_rec(0, 'Int', 'i64'),                     # initial x value
    val_rec(1, 'Bool', 'bool'),                   # branch cond
    val_rec(2, 'Value', 'dynamic', owner: 14),    # left borrow_field(v14, "x")
    val_rec(3, 'Value', 'dynamic', owner: 14),    # right borrow_field(v14, "x")
    val_rec(4, 'Value', 'dynamic', owner: 5),     # join view phi
    val_rec(5, 'Object', 'object', borrow_owner_phi: true), # join borrow_owner phi
    val_rec(6, 'Int', 'i64'),                     # read_i64(v4)
    val_rec(7, 'Int', 'i64'),                     # 1000
    val_rec(8, 'Int', 'i64'),                     # read % 1000
    val_rec(9, 'Int', 'i64'),                     # 10
    val_rec(10, 'Int', 'i64'),                    # updated = (read % 1000) + 10
    val_rec(11, 'Object', 'object'),              # opened cell via obj_open_take(v14)
    val_rec(12, 'Object', 'object'),              # reused object at identical cell pointer!
    val_rec(13, 'Object', 'object'),              # fresh object_seed(cap=1)
    val_rec(14, 'Object', 'object')               # fresh seeded object with x = v0
  ]
  b0_ops = [
    op_rec('object_seed', 13, [], make_contract('obj_seed', [], 'object', [], 'owned', may_fail: true, allocates: true, fresh: true), capacity: 1),
    op_rec('container_put', 14, [13, 0], make_contract('json_put_key_i64_owned', %w[object i64], 'object', %w[consume none], 'owned', may_fail: true, allocates: true, fresh: true, key: 'x', use_ic: true), key: 'x')
  ]
  b0_term = {
    op: MIR_OP['conditional_branch'], result: nil, operands: [1],
    attributes: { physical: make_contract('conditional_branch', ['bool'], 'void', ['none'], 'none') },
    edges: [{ target: 1, arguments: [], representations: [], ownership: [] }, { target: 2, arguments: [], representations: [], ownership: [] }],
    origin: nil
  }
  b1_ops = [op_rec('borrow_field', 2, [14], make_contract('borrow_field', ['object'], 'dynamic', ['borrow'], 'borrowed'), key: 'x')]
  b1_term = { op: MIR_OP['branch'], result: nil, operands: [], attributes: { physical: make_contract('branch', [], 'void', [], 'none') }, edges: [{ target: 3, arguments: [2, 14], representations: [mir_rep_id('dynamic'), mir_rep_id('object')], ownership: [mir_own_id('borrow_view'), mir_own_id('borrow_owner')] }], origin: nil }
  b2_ops = [op_rec('borrow_field', 3, [14], make_contract('borrow_field', ['object'], 'dynamic', ['borrow'], 'borrowed'), key: 'x')]
  b2_term = { op: MIR_OP['branch'], result: nil, operands: [], attributes: { physical: make_contract('branch', [], 'void', [], 'none') }, edges: [{ target: 3, arguments: [3, 14], representations: [mir_rep_id('dynamic'), mir_rep_id('object')], ownership: [mir_own_id('borrow_view'), mir_own_id('borrow_owner')] }], origin: nil }
  b3_ops = [
    op_rec('value_to_i64', 6, [4], make_contract('val_to_i64', ['dynamic'], 'i64', ['borrow'], 'none', may_fail: true)),
    op_rec('end_borrow', nil, [4, 5], make_contract('end_borrow', %w[dynamic object], 'void', %w[end_borrow_view borrow], 'none')),
    op_rec('constant', 7, [], make_contract('i64_constant', [], 'i64', [], 'none'), value: 1000),
    op_rec('binary', 8, [6, 7], make_contract('i64_modulo', %w[i64 i64], 'i64', %w[none none], 'none', proof: { kind: 'int_modulo_safe', result: { empty: false, min: -999, max: 999 } }), operator: 'modulo'),
    op_rec('constant', 9, [], make_contract('i64_constant', [], 'i64', [], 'none'), value: 10),
    op_rec('binary', 10, [8, 9], make_contract('i64_add', %w[i64 i64], 'i64', %w[none none], 'none', proof: { kind: 'int_op_range', result: { empty: false, min: -989, max: 1009 } }), operator: 'add'),
    op_rec('reuse', 11, [14], make_contract('obj_open_take', ['object'], 'object', ['consume'], 'owned', proof: { kind: 'perceus_unique_dead_zero_loans' }, may_fail: true, allocates: true, orig_op: 'object_seed'), entry_count: 1),
    op_rec('container_put', 12, [11, 10], make_contract('json_put_key_i64_owned', %w[object i64], 'object', %w[consume none], 'owned', may_fail: true, allocates: true, fresh: true, key: 'x', use_ic: true), key: 'x')
  ]

  # Function 1: Nested LIFO region_enter / region_exit + array push reuse + string append reuse
  f1_sig = make_sig([], slot('Int', 'i64', 'none'))
  f1_vals = [
    val_rec(0, 'Region', 'region_token'),         # outer region
    val_rec(1, 'Region', 'region_token'),         # inner region
    val_rec(2, 'Array', 'array'),                 # array_seed(2)
    val_rec(3, 'Int', 'i64'),                     # 99
    val_rec(4, 'Array', 'array'),                 # reuse push_i64_owned(v2, 99)
    val_rec(5, 'Int', 'i64'),                     # container_length_i64(v4) == 1
    val_rec(6, 'String', 'string16'),             # inline "hello-perceu" (12B)
    val_rec(7, 'String', 'string16'),             # inline "s-" (2B)
    val_rec(8, 'String', 'string16'),             # heap HEY_STR_OWNED "hello-perceus-" (14B)
    val_rec(9, 'String', 'string16'),             # suffix "reuse!" (6B)
    val_rec(10, 'String', 'string16'),            # reuse str_append_owned(v8, v9) -> len 20
    val_rec(11, 'Int', 'i64'),                    # len(v10) == 20
    val_rec(12, 'Int', 'i64')                     # 1 + 20 == 21
  ]
  f1_ops = [
    op_rec('region_enter', 0, [], make_contract('region_enter', [], 'region_token', [], 'region_token')),
    op_rec('region_enter', 1, [0], make_contract('region_enter', ['region_token'], 'region_token', ['borrow'], 'region_token')),
    op_rec('array_seed', 2, [], make_contract('arr_seed', [], 'array', [], 'owned', may_fail: true, allocates: true, fresh: true), capacity: 2),
    op_rec('constant', 3, [], make_contract('i64_constant', [], 'i64', [], 'none'), value: 99),
    op_rec('reuse', 4, [2, 3], make_contract('json_push_i64_owned', %w[array i64], 'array', %w[consume none], 'owned', proof: { kind: 'perceus_unique_dead_zero_loans' }, may_fail: true, allocates: true, orig_op: 'container_push')),
    op_rec('length', 5, [4], make_contract('arr_len', ['array'], 'i64', ['borrow'], 'none')),
    op_rec('drop', nil, [4], make_contract('drop_box', ['array'], 'void', ['consume'], 'none')),
    op_rec('region_exit', nil, [1], make_contract('region_exit', ['region_token'], 'void', ['consume_region'], 'none')),
    op_rec('constant', 6, [], make_contract('string16_inline_constant', [], 'string16', [], 'owned', literal: { bytes: 'hello-perceu'.bytes })),
    op_rec('constant', 7, [], make_contract('string16_inline_constant', [], 'string16', [], 'owned', literal: { bytes: 's-'.bytes })),
    op_rec('binary', 8, [6, 7], make_contract('str_concat', %w[string16 string16], 'string16', %w[borrow borrow], 'owned', may_fail: true, allocates: true, fresh: true), operator: 'add'),
    op_rec('drop', nil, [7], make_contract('drop_str', ['string16'], 'void', ['consume'], 'none')),
    op_rec('drop', nil, [6], make_contract('drop_str', ['string16'], 'void', ['consume'], 'none')),
    op_rec('constant', 9, [], make_contract('string16_inline_constant', [], 'string16', [], 'owned', literal: { bytes: 'reuse!'.bytes })),
    op_rec('reuse', 10, [8, 9], make_contract('str_append_owned', %w[string16 string16], 'string16', %w[consume borrow], 'owned', proof: { kind: 'perceus_unique_dead_zero_loans' }, may_fail: true, allocates: true, orig_op: 'binary'), operator: 'add'),
    op_rec('length', 11, [10], make_contract('str_len', ['string16'], 'i64', ['borrow'], 'none')),
    op_rec('drop', nil, [10], make_contract('drop_str', ['string16'], 'void', ['consume'], 'none')),
    op_rec('drop', nil, [9], make_contract('drop_str', ['string16'], 'void', ['consume'], 'none')),
    op_rec('region_exit', nil, [0], make_contract('region_exit', ['region_token'], 'void', ['consume_region'], 'none')),
    op_rec('binary', 12, [5, 11], make_contract('i64_add', %w[i64 i64], 'i64', %w[none none], 'none', proof: { kind: 'int_op_range', result: { empty: false, min: 0, max: 10_000_000_000 } }), operator: 'add')
  ]

  mod_a = MIR_ENVELOPE.merge(
    scopes: base_scope_table,
    functions: [
      {
        scope: FN_SCOPE, target: { unit: 0, id: 0 }, linkage: mir_link_id('external'),
        parameters: [0, 1], result_type: mir_type_id('Object'),
        signature: f0_sig, values: f0_vals,
        blocks: [
          { id: 0, scope: FN_SCOPE, parameters: [], operations: b0_ops, terminator: b0_term },
          { id: 1, scope: SUB_SCOPE, parameters: [], operations: b1_ops, terminator: b1_term },
          { id: 2, scope: SUB_SCOPE, parameters: [], operations: b2_ops, terminator: b2_term },
          { id: 3, scope: FN_SCOPE, parameters: [4, 5], operations: b3_ops, terminator: ret_term([12], f0_sig) }
        ],
        entry: 0
      },
      {
        scope: FN_SCOPE, target: { unit: 0, id: 1 }, linkage: mir_link_id('external'),
        parameters: [], result_type: mir_type_id('Int'),
        signature: f1_sig, values: f1_vals,
        blocks: [{ id: 0, scope: FN_SCOPE, parameters: [], operations: f1_ops, terminator: ret_term([12], f1_sig) }],
        entry: 0
      }
    ],
    targets: [
      { target: { unit: 0, id: 0 }, symbol: 'hey_perceus_reuse_obj', linkage: mir_link_id('external'), signature: f0_sig },
      { target: { unit: 0, id: 1 }, symbol: 'hey_region_and_append_reuse', linkage: mir_link_id('external'), signature: f1_sig }
    ],
    entry: nil
  )

  # Permute functions and targets in reverse order to prove canonical deterministic sorting (stage2.ll == stage3.ll)!
  mod_b = JSON.parse(JSON.generate(mod_a))
  mod_b['functions'].reverse!
  mod_b['targets'].reverse!

  ll_a = emit_mir_hash_to_ll('reuse_det_a', mod_a)
  ll_b = emit_mir_hash_to_ll('reuse_det_b', mod_b)
  sha_a = Digest::SHA256.file(ll_a).hexdigest
  sha_b = Digest::SHA256.file(ll_b).hexdigest
  need(sha_a == sha_b, "canonical LLVM IR emission must be deterministic under function/target permutation (#{sha_a} != #{sha_b})")

  det_mod = LlvmIntrinsicAbi.probe_module(ll_a)
  need(det_mod.calls?('hey_region_push') && det_mod.calls?('hey_region_pop'), 'region_enter/exit must lower to @hey_region_push and @hey_region_pop')

  obj = clang_ir_to_obj(ll_a, File.join(OUT, 'reuse_det.o'))
  c_code = <<~C
    #include <stdint.h>
    #include <stdbool.h>
    #include "hey_runtime.h"
    HeyValue *hey_perceus_reuse_obj(int64_t x_init, _Bool branch);
    int64_t hey_region_and_append_reuse(void);
    int main(void) {
      hey_runtime_init();
      hey_allocations_reset();
      HeyValue *reused = hey_perceus_reuse_obj(32, true);
      /* Sole-owned cell reused in-place allocates exactly 1 box, 0 retired, and updates field x == 42! */
      HeyValue *a_ru = hey_llvm_allocations_value();
      int64_t ru_boxes_made = hey_llvm_json_get_key_i64(a_ru, HEY_SDS("boxes_made"));
      int64_t ru_boxes_retired = hey_llvm_json_get_key_i64(a_ru, HEY_SDS("boxes_retired"));
      hey_llvm_release_value_ptr(a_ru);
      if (ru_boxes_made != 1 || ru_boxes_retired != 0) return 51;
      if (hey_llvm_json_get_key_i64(reused, HEY_SDS("x")) != 42) return 52;
      hey_llvm_release_value_ptr(reused);

      hey_allocations_reset();
      int64_t rsum = hey_region_and_append_reuse();
      if (rsum != 21) return 53;
      HeyValue *allocs = hey_llvm_allocations_value();
      int64_t live_boxes = hey_llvm_json_get_key_i64(allocs, HEY_SDS("boxes_live"));
      int64_t live_str = hey_llvm_json_get_key_i64(allocs, HEY_SDS("string_backings_live"));
      hey_llvm_release_value_ptr(allocs);
      if (live_boxes != 0) return 54;
      if (live_str != 0) return 55;

      hey_runtime_shutdown();
      return 0;
    }
  C
  bin = build_c_harness_macho('reuse_det', [obj], c_code)
  out, err, st = run_native(bin, extra_env: { 'HEY_REGION_STATS' => '1', 'HEY_ALLOC_STATS' => '1' })
  need(st.success?, "Perceus reuse & region reclamation failed (exit #{st.exitstatus}): #{out} #{err}")
  row[:ll_sha256] = sha_a
  row[:in_place_cell_reused] = true
  row[:region_outlived] = 0
end

summary = {
  pipeline_sha256: Digest::SHA256.file(DRIVER).hexdigest,
  runtime_obj_sha256: Digest::SHA256.file(RUNTIME_OBJ).hexdigest,
  scope: 'Verified MIR -> mechanical LLVM IR -> clang -x ir -Werror -> native arm64 Mach-O execution across all 4 mandatory categories',
  cases: rows
}
File.write(File.join(OUT, 'results.json'), JSON.pretty_generate(summary) + "\n")
exit(rows.all? { |r| r[:passed] } ? 0 : 1)
