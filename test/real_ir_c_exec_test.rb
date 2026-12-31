# End-to-end verified MIR -> mechanical C11 -> clang -std=c11 -Wall -Werror (no -Iruntime, no hey_compiler_nodes_bundle.c) -> native execution tests.
require 'json'
require 'open3'
require 'digest'
require 'fileutils'
# The pipeline under test is the native product: C_PIPELINE, else PIPELINE, else build/hey-selfc-pipeline-product.
# Without it the test stops naming the missing executable; it never interprets tools/hey_selfc_pipeline.hey.
ENV['PIPELINE'] = ENV['C_PIPELINE'] if ENV.key?('C_PIPELINE')
require_relative 'support/native_hey_driver'
require_relative 'support/real_ir_graph_fixture'
require 'tmpdir'

ROOT = File.expand_path('..', __dir__)
OUT = if ENV.key?('OUT')
        out_dir = File.expand_path(ENV.fetch('OUT'))
        raise 'fresh output directory required' if File.exist?(out_dir)
        out_dir
      else
        default_dir = File.join(ROOT, 'build', 'evidence-out', "c-exec-test-#{Process.pid}")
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
ENV['HEY_RUN_CACHE_DIR'] = File.join(OUT, 'hey-cache', 'run')
ENV['HEY_SOURCE_INDEX_CACHE_DIR'] = File.join(OUT, 'hey-cache', 'source-index')
ENV['HEY_PARSER_CACHE_DIR'] = File.join(OUT, 'hey-cache', 'parser')
ENV['HEY_RUNTIME_OBJECT_CACHE_DIR'] = File.join(OUT, 'hey-cache', 'runtime-objects')
ENV['TMPDIR'] ||= Dir.tmpdir
ENV['HEY_ROOT'] = BUILD_ROOT
ENV['HEY_STDLIB_PATH'] = File.join(ROOT, 'stdlib')
FileUtils.mkdir_p(ENV['XDG_CACHE_HOME'])

def need(ok, message)
  raise message unless ok
end

NATIVE_DRIVER = NativeHeyDriver.pipeline

OPENSSL_FLAGS_BIN = [File.join(ROOT, 'bin/subcmds/heyon-openssl-flags'), File.join(BUILD_ROOT, 'bin/subcmds/heyon-openssl-flags')].find { |p| File.executable?(p) } || File.join(ROOT, 'bin/subcmds/heyon-openssl-flags')
OPENSSL_CFLAGS = `#{OPENSSL_FLAGS_BIN} cflags`.strip.split
OPENSSL_LIBS   = `#{OPENSSL_FLAGS_BIN} libs`.strip.split

# Link ONLY against hey_runtime_bundle.c — NEVER hey_compiler_nodes_bundle.c!
RUNTIME_OBJ = File.expand_path(ENV.fetch('RUNTIME_OBJ', File.join(OUT, 'hey_runtime.o')))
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

DEAD_STRIP_FLAG = RUBY_PLATFORM.include?('darwin') ? '-Wl,-dead_strip' : '-Wl,--gc-sections'

def run_pipeline_cli(*args)
  Open3.capture3(NATIVE_DRIVER, *args)
end

MIR_ENVELOPE = begin
  probe_hey = File.join(OUT, 'envelope_probe.hey')
  probe_adm = File.join(OUT, 'envelope_probe.adm.json')
  probe_hir = File.join(OUT, 'envelope_probe.hir.json')
  File.write(probe_hey, "program\n  says 0\nend\n")
  _, e1, s1 = run_pipeline_cli('resolve-source', probe_hey, probe_adm)
  raise "envelope resolve-source failed: #{e1}" unless s1.success?
  _, e2, s2 = run_pipeline_cli('emit-hir', probe_adm, probe_hir)
  raise "envelope emit-hir failed: #{e2}" unless s2.success?
  hdr = JSON.parse(File.read(probe_hir))
  { format: 'hey-mir-artifact', version: 1, producer: hdr.fetch('producer'), source_identity: hdr.fetch('source_identity') }.freeze
end

# Compiles a batch of { kind: 'hey'|'mir', input: path, out_c: path, out_mir: optional } jobs
# in parallel via compile-c / compile-source-mir / emit-c.
def compile_c_batch(jobs)
  threads = jobs.map do |job|
    Thread.new do
      if job[:kind] == 'hey'
        if job[:out_mir]
          out1, err1, st1 = run_pipeline_cli('compile-source-mir', job[:input], job[:out_mir])
          need(st1.success?, "compile-source-mir failed for #{job[:name]}:\n#{out1}\n#{err1}")
          out2, err2, st2 = run_pipeline_cli('emit-c', job[:out_mir], job[:out_c])
          need(st2.success?, "emit-c failed for #{job[:name]}:\n#{out2}\n#{err2}")
        else
          out, err, st = run_pipeline_cli('compile-c', job[:input], job[:out_c])
          need(st.success?, "compile-c failed for #{job[:name]}:\n#{out}\n#{err}")
        end
      else
        out, err, st = run_pipeline_cli('emit-c', job[:input], job[:out_c])
        need(st.success?, "emit-c failed for #{job[:name]}:\n#{out}\n#{err}")
      end
    end
  end
  threads.each(&:value)
end

# Compile generated C11 strictly WITHOUT -Iruntime and WITH -Wall -Werror!
def clang_c_to_obj(c_path, obj_path)
  c_text = File.read(c_path)
  need(!c_text.include?('hey_compiler_'), "#{c_path} must never reference hey_compiler_* bridge symbols")
  need(!c_text.include?('#include "hey_runtime'), "#{c_path} must be 100% self-contained without runtime headers")
  cmd = [
    'clang', '-std=c11', '-O2', '-fomit-frame-pointer', '-fno-stack-protector',
    '-Wall', '-Werror', '-c', c_path, '-o', obj_path
  ]
  out, err, st = Open3.capture3(*cmd)
  need(st.success?, "clang -std=c11 -Wall -Werror failed on #{c_path}:\n#{out}\n#{err}")
  obj_path
end

def build_standalone_bin(name, c_path)
  obj = clang_c_to_obj(c_path, File.join(OUT, "#{name}.o"))
  bin = File.join(OUT, "#{name}.bin")
  cmd = ['clang', obj, RUNTIME_OBJ, DEAD_STRIP_FLAG, *OPENSSL_LIBS, '-lm', '-lpthread', '-o', bin]
  out, err, st = Open3.capture3(*cmd)
  need(st.success?, "standalone link (without hey_compiler_nodes_bundle.c) failed for #{name}:\n#{out}\n#{err}")
  bin
end

def build_c_harness_bin(name, obj_paths, c_source)
  c_path = File.join(OUT, "#{name}_harness.c")
  h_obj  = File.join(OUT, "#{name}_harness.o")
  bin    = File.join(OUT, "#{name}_harness.bin")
  File.write(c_path, c_source)
  out1, err1, st1 = Open3.capture3(
    'clang', '-std=c11', '-O2', '-Wall', '-Werror', '-DHEY_RUNTIME_TEST_HOOKS=1',
    "-I#{File.join(ROOT, 'runtime')}", '-c', c_path, '-o', h_obj
  )
  need(st1.success?, "harness C compile failed for #{name}:\n#{out1}\n#{err1}")
  out2, err2, st2 = Open3.capture3(
    'clang', *obj_paths, h_obj, RUNTIME_OBJ, DEAD_STRIP_FLAG, *OPENSSL_LIBS, '-lm', '-lpthread', '-o', bin
  )
  need(st2.success?, "harness link failed for #{name}:\n#{out2}\n#{err2}")
  bin
end

def run_native(bin, *args, extra_env: {})
  env = { 'HEY_RC_ASSERT' => '1', 'HEY_ALLOC_STATS' => '1' }.merge(extra_env)
  Open3.capture3(env, bin, *args)
end

def parse_alloc_stats(stderr_text)
  line = stderr_text.lines.reverse.find { |l| l.start_with?('HEY_ALLOC_STATS ') }
  need(!line.nil?, "missing HEY_ALLOC_STATS line in stderr:\n#{stderr_text}")
  JSON.parse(line.sub(/\AHEY_ALLOC_STATS\s+/, ''))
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

# ------------------------------------------------------------------------------
# Prepare all .hey and synthetic verified-MIR inputs up front for fast batch emission
# ------------------------------------------------------------------------------

# 1. Multi-function + CFG parallel-phi loop + mutual recursion + f64 + ranges + BigInt promotion
hey_multifn = File.join(OUT, 'multifn_cfg.hey')
File.write(hey_multifn, <<~HEY)
  fn fib(n)
    if n <= 1
      return n
    end
    return fib(n - 1) + fib(n - 2)
  end

  fn gcd_loop(a, b)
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
    let g = gcd_loop(a, b)
    return (a / g) * b
  end

  fn is_even(n)
    if n == 0
      return true
    end
    return is_odd(n - 1)
  end

  fn is_odd(n)
    if n == 0
      return false
    end
    return is_even(n - 1)
  end

  fn range_sums()
    let s1 = 0
    for i in 1..10
      set s1 = s1 + i
    end
    let s2 = 0
    for j in 0..<5
      set s2 = s2 + j
    end
    return s1 * 100 + s2
  end

  fn float_calc(x)
    return x * 2.0 + 0.25
  end

  fn promoted_bigint()
    let max_i64 = 9223372036854775807
    let min_i64 = -9223372036854775807 - 1
    let a = max_i64 + 1
    let b = -min_i64
    return to_s(a) + ':' + to_s(b)
  end

  program
    says fib(12)
    says gcd_loop(1071, 462)
    says lcm_pair(12, 18)
    says is_even(14)
    says is_odd(14)
    says range_sums()
    says float_calc(3.5)
    says promoted_bigint()
  end
HEY

# 2. HeyStr 16-byte ABI + embedded NUL + borrow_slice + to_owned + Json sds_bridge MIR + .hey program
hey_strings = File.join(OUT, 'strings_json.hey')
File.write(hey_strings, <<~HEY)
  import '#{File.join(ROOT, 'stdlib', 'Json.hey')}'
  import '#{File.join(ROOT, 'stdlib', 'Text.hey')}'

  fn build_greeting(who)
    let acc = 'hello-verified-mir-c-'
    set acc = acc + who
    set acc = acc + '-seed!'
    return acc
  end

  program
    let s = build_greeting('portable')
    let sub = slice(s, 6, 14)
    let b0 = Text.byte_at(sub, 0)
    let obj = {greeting: s, sub: sub, b0: b0, items: [10, 20, 30]}
    let enc = Json.encode(obj)
    let dec = Json.decode(enc)
    says dec.sub + ':' + to_s(dec.b0) + ':' + to_s(len(dec.items))
  end
HEY

# Synthetic MIR for HeyStr 16-byte ABI with embedded NUL bytes, HEY_STR_STATIC, borrow_slice & to_owned
f0_str_sig = make_sig([], slot('String', 'string16', 'owned'))
f0_str_vals = [
  val_rec(0, 'String', 'string16'),
  val_rec(1, 'Int', 'i64'),
  val_rec(2, 'Int', 'i64'),
  val_rec(3, 'String', 'string16', owner: 0),
  val_rec(4, 'String', 'string16')
]
f0_str_ops = [
  op_rec('constant', 0, [], make_contract('string16_static_constant', [], 'string16', [], 'owned', literal: { bytes: '0123456789abcdef'.bytes }), value: '0123456789abcdef'),
  op_rec('constant', 1, [], make_contract('i64_constant', [], 'i64', [], 'none'), value: 2),
  op_rec('constant', 2, [], make_contract('i64_constant', [], 'i64', [], 'none'), value: 13),
  op_rec('borrow_slice', 3, [0, 1, 2], make_contract('borrow_slice', %w[string16 i64 i64], 'string16', %w[borrow none none], 'borrowed')),
  op_rec('to_owned', 4, [3, 0], make_contract('to_owned_str', %w[string16 string16], 'string16', %w[borrow borrow], 'owned', allocates: true)),
  op_rec('end_borrow', nil, [3, 0], make_contract('end_borrow', %w[string16 string16], 'void', %w[end_borrow_view borrow], 'none')),
  op_rec('drop', nil, [0], make_contract('drop_str', ['string16'], 'void', ['consume'], 'none'))
]
f1_str_sig = make_sig([slot('String', 'string16', 'borrow')], slot('Int', 'i64', 'none'))
nul_bytes_a = [65, 0, 66, 0, 67, 68, 69, 70, 71, 72, 73, 74, 75, 0, 90]
nul_bytes_b = [65, 0, 66, 0, 67, 68, 69, 70, 71, 72, 73, 74, 75, 0, 89]
f1_str_vals = [
  val_rec(0, 'String', 'string16'),
  val_rec(1, 'String', 'string16'),
  val_rec(2, 'String', 'string16'),
  val_rec(3, 'String', 'string16'),
  val_rec(4, 'String', 'string16'),
  val_rec(5, 'Bool', 'bool'),
  val_rec(6, 'Bool', 'bool'),
  val_rec(7, 'Int', 'i64'),
  val_rec(8, 'Int', 'i64'),
  val_rec(9, 'String', 'string16', owner: 3),
  val_rec(10, 'Int', 'i64'),
  val_rec(11, 'Int', 'i64'),
  val_rec(12, 'Int', 'i64'),
  val_rec(13, 'String', 'string16', owner: 9),
  val_rec(14, 'String', 'string16'),
  val_rec(15, 'Bool', 'bool'),
  val_rec(16, 'Int', 'i64'),
  val_rec(17, 'Int', 'i64'),
  val_rec(18, 'Int', 'i64'),
  val_rec(19, 'Int', 'i64'),
  val_rec(20, 'Int', 'i64')
]
f1_str_b0_ops = [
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
f1_str_b0_term = {
  op: MIR_OP['conditional_branch'], result: nil, operands: [6],
  attributes: { physical: make_contract('conditional_branch', ['bool'], 'void', ['none'], 'none') },
  edges: [{ target: 1, arguments: [], representations: [], ownership: [] }, { target: 3, arguments: [], representations: [], ownership: [] }],
  origin: nil
}
f1_str_b1_term = {
  op: MIR_OP['conditional_branch'], result: nil, operands: [15],
  attributes: { physical: make_contract('conditional_branch', ['bool'], 'void', ['none'], 'none') },
  edges: [{ target: 2, arguments: [], representations: [], ownership: [] }, { target: 3, arguments: [], representations: [], ownership: [] }],
  origin: nil
}
f1_str_b2_ops = [
  op_rec('constant', 17, [], make_contract('i64_constant', [], 'i64', [], 'none'), value: 90),
  op_rec('binary', 18, [10, 17], make_contract('i64_add', %w[i64 i64], 'i64', %w[none none], 'none', proof: { kind: 'int_op_range', result: { empty: false, min: 0, max: 1_000_000_000_000 } }), operator: 'add'),
  op_rec('binary', 19, [18, 16], make_contract('i64_add', %w[i64 i64], 'i64', %w[none none], 'none', proof: { kind: 'int_op_range', result: { empty: false, min: 0, max: 10_000_000_000_000 } }), operator: 'add')
]
f1_str_b3_ops = [
  op_rec('constant', 20, [], make_contract('i64_constant', [], 'i64', [], 'none'), value: -1)
]
heystr_mir = MIR_ENVELOPE.merge(
  scopes: base_scope_table,
  functions: [
    {
      scope: FN_SCOPE, target: { unit: 0, id: 0 }, linkage: mir_link_id('external'),
      parameters: [], result_type: mir_type_id('String'),
      signature: f0_str_sig, values: f0_str_vals,
      blocks: [{ id: 0, scope: FN_SCOPE, parameters: [], operations: f0_str_ops, terminator: ret_term([4], f0_str_sig) }],
      entry: 0
    },
    {
      scope: FN_SCOPE, target: { unit: 0, id: 1 }, linkage: mir_link_id('external'),
      parameters: [0], result_type: mir_type_id('Int'),
      signature: f1_str_sig, values: f1_str_vals,
      blocks: [
        { id: 0, scope: FN_SCOPE, parameters: [], operations: f1_str_b0_ops, terminator: f1_str_b0_term },
        { id: 1, scope: SUB_SCOPE, parameters: [], operations: [], terminator: f1_str_b1_term },
        { id: 2, scope: SUB_SCOPE, parameters: [], operations: f1_str_b2_ops, terminator: ret_term([19], f1_str_sig) },
        { id: 3, scope: SUB_SCOPE, parameters: [], operations: f1_str_b3_ops, terminator: ret_term([20], f1_str_sig) }
      ],
      entry: 0
    }
  ],
  targets: [
    { target: { unit: 0, id: 0 }, symbol: 'hey_str_escape_slice', linkage: mir_link_id('external'), signature: f0_str_sig },
    { target: { unit: 0, id: 1 }, symbol: 'hey_str_nul_and_static_probe', linkage: mir_link_id('external'), signature: f1_str_sig }
  ],
  entry: nil
)
heystr_mir_a_json = File.join(OUT, 'heystr_mir_a.json')
heystr_mir_b_json = File.join(OUT, 'heystr_mir_b.json')
heystr_mir_b = JSON.parse(JSON.generate(heystr_mir))
heystr_mir_b['functions'].reverse!
heystr_mir_b['targets'].reverse!
File.write(heystr_mir_a_json, JSON.generate(heystr_mir))
File.write(heystr_mir_b_json, JSON.generate(heystr_mir_b))

# 3. Perceus in-place reuse + LIFO region_enter/region_exit MIR
ru_f0_sig = make_sig([slot('Int', 'i64', 'none'), slot('Bool', 'bool', 'none')], slot('Object', 'object', 'owned'))
ru_f0_vals = [
  val_rec(0, 'Int', 'i64'),
  val_rec(1, 'Bool', 'bool'),
  val_rec(2, 'Value', 'dynamic', owner: 14),
  val_rec(3, 'Value', 'dynamic', owner: 14),
  val_rec(4, 'Value', 'dynamic', owner: 5),
  val_rec(5, 'Object', 'object', borrow_owner_phi: true),
  val_rec(6, 'Int', 'i64'),
  val_rec(7, 'Int', 'i64'),
  val_rec(8, 'Int', 'i64'),
  val_rec(9, 'Int', 'i64'),
  val_rec(10, 'Int', 'i64'),
  val_rec(11, 'Object', 'object'),
  val_rec(12, 'Object', 'object'),
  val_rec(13, 'Object', 'object'),
  val_rec(14, 'Object', 'object')
]
ru_b0_ops = [
  op_rec('object_seed', 13, [], make_contract('obj_seed', [], 'object', [], 'owned', may_fail: true, allocates: true, fresh: true), capacity: 1),
  op_rec('container_put', 14, [13, 0], make_contract('json_put_key_i64_owned', %w[object i64], 'object', %w[consume none], 'owned', may_fail: true, allocates: true, fresh: true, key: 'x', use_ic: true), key: 'x')
]
ru_b0_term = {
  op: MIR_OP['conditional_branch'], result: nil, operands: [1],
  attributes: { physical: make_contract('conditional_branch', ['bool'], 'void', ['none'], 'none') },
  edges: [{ target: 1, arguments: [], representations: [], ownership: [] }, { target: 2, arguments: [], representations: [], ownership: [] }],
  origin: nil
}
ru_b1_ops = [op_rec('borrow_field', 2, [14], make_contract('borrow_field', ['object'], 'dynamic', ['borrow'], 'borrowed'), key: 'x')]
ru_b1_term = { op: MIR_OP['branch'], result: nil, operands: [], attributes: { physical: make_contract('branch', [], 'void', [], 'none') }, edges: [{ target: 3, arguments: [2, 14], representations: [mir_rep_id('dynamic'), mir_rep_id('object')], ownership: [mir_own_id('borrow_view'), mir_own_id('borrow_owner')] }], origin: nil }
ru_b2_ops = [op_rec('borrow_field', 3, [14], make_contract('borrow_field', ['object'], 'dynamic', ['borrow'], 'borrowed'), key: 'x')]
ru_b2_term = { op: MIR_OP['branch'], result: nil, operands: [], attributes: { physical: make_contract('branch', [], 'void', [], 'none') }, edges: [{ target: 3, arguments: [3, 14], representations: [mir_rep_id('dynamic'), mir_rep_id('object')], ownership: [mir_own_id('borrow_view'), mir_own_id('borrow_owner')] }], origin: nil }
ru_b3_ops = [
  op_rec('value_to_i64', 6, [4], make_contract('val_to_i64', ['dynamic'], 'i64', ['borrow'], 'none', may_fail: true)),
  op_rec('end_borrow', nil, [4, 5], make_contract('end_borrow', %w[dynamic object], 'void', %w[end_borrow_view borrow], 'none')),
  op_rec('constant', 7, [], make_contract('i64_constant', [], 'i64', [], 'none'), value: 1000),
  op_rec('binary', 8, [6, 7], make_contract('i64_modulo', %w[i64 i64], 'i64', %w[none none], 'none', proof: { kind: 'int_modulo_safe', result: { empty: false, min: -999, max: 999 } }), operator: 'modulo'),
  op_rec('constant', 9, [], make_contract('i64_constant', [], 'i64', [], 'none'), value: 10),
  op_rec('binary', 10, [8, 9], make_contract('i64_add', %w[i64 i64], 'i64', %w[none none], 'none', proof: { kind: 'int_op_range', result: { empty: false, min: -989, max: 1009 } }), operator: 'add'),
  op_rec('reuse', 11, [14], make_contract('obj_open_take', ['object'], 'object', ['consume'], 'owned', proof: { kind: 'perceus_unique_dead_zero_loans' }, may_fail: true, allocates: true, orig_op: 'object_seed'), entry_count: 1),
  op_rec('container_put', 12, [11, 10], make_contract('json_put_key_i64_owned', %w[object i64], 'object', %w[consume none], 'owned', may_fail: true, allocates: true, fresh: true, key: 'x', use_ic: true), key: 'x')
]
ru_f1_sig = make_sig([], slot('Int', 'i64', 'none'))
ru_f1_vals = [
  val_rec(0, 'Region', 'region_token'),
  val_rec(1, 'Region', 'region_token'),
  val_rec(2, 'Array', 'array'),
  val_rec(3, 'Int', 'i64'),
  val_rec(4, 'Array', 'array'),
  val_rec(5, 'Int', 'i64'),
  val_rec(6, 'String', 'string16'),
  val_rec(7, 'String', 'string16'),
  val_rec(8, 'String', 'string16'),
  val_rec(9, 'String', 'string16'),
  val_rec(10, 'String', 'string16'),
  val_rec(11, 'Int', 'i64'),
  val_rec(12, 'Int', 'i64')
]
ru_f1_ops = [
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
reuse_mir = MIR_ENVELOPE.merge(
  scopes: base_scope_table,
  functions: [
    {
      scope: FN_SCOPE, target: { unit: 0, id: 0 }, linkage: mir_link_id('external'),
      parameters: [0, 1], result_type: mir_type_id('Object'),
      signature: ru_f0_sig, values: ru_f0_vals,
      blocks: [
        { id: 0, scope: FN_SCOPE, parameters: [], operations: ru_b0_ops, terminator: ru_b0_term },
        { id: 1, scope: SUB_SCOPE, parameters: [], operations: ru_b1_ops, terminator: ru_b1_term },
        { id: 2, scope: SUB_SCOPE, parameters: [], operations: ru_b2_ops, terminator: ru_b2_term },
        { id: 3, scope: FN_SCOPE, parameters: [4, 5], operations: ru_b3_ops, terminator: ret_term([12], ru_f0_sig) }
      ],
      entry: 0
    },
    {
      scope: FN_SCOPE, target: { unit: 0, id: 1 }, linkage: mir_link_id('external'),
      parameters: [], result_type: mir_type_id('Int'),
      signature: ru_f1_sig, values: ru_f1_vals,
      blocks: [{ id: 0, scope: FN_SCOPE, parameters: [], operations: ru_f1_ops, terminator: ret_term([12], ru_f1_sig) }],
      entry: 0
    }
  ],
  targets: [
    { target: { unit: 0, id: 0 }, symbol: 'hey_perceus_reuse_obj', linkage: mir_link_id('external'), signature: ru_f0_sig },
    { target: { unit: 0, id: 1 }, symbol: 'hey_region_and_append_reuse', linkage: mir_link_id('external'), signature: ru_f1_sig }
  ],
  entry: nil
)
reuse_mir_json = File.join(OUT, 'reuse_mir.json')
File.write(reuse_mir_json, JSON.generate(reuse_mir))

# 4. First-class callables (`function_ref` + `call_indirect`) + Actors (`actor`, `spawn`, `send`, `join`)
hey_closures_actors = File.join(OUT, 'closures_actors.hey')
File.write(hey_closures_actors, <<~HEY)
  fn add_scaled(a, b)
    return a * 10 + b
  end

  fn decorate_str(prefix, item)
    return prefix + ':' + item + '!'
  end

  fn apply_twice(fn_val, x, y)
    let first = fn_val(x, y)
    return fn_val(first, y)
  end

  actor Accumulator()
    state total = 0
    receive msg
    if msg == 'stop'
      says 'actor_total=' + to_s(total)
      exit
    else
      set total = total + msg
    end
  end

  program
    let f_math = add_scaled
    let r_math = apply_twice(f_math, 3, 4)
    let f_str = decorate_str
    let r_str = f_str('long-prefix-hey-str', 'value-payload')
    says 'math=' + to_s(r_math)
    says 'str=' + r_str

    let acc = spawn Accumulator
    send acc, 15
    send acc, 27
    send acc, 'stop'
    join acc
  end
HEY

# 5. musttail 100,000-frame tail recursion + HeyFrameCleanup (`S` + `v` shadow slots) longjmp unwind + standalone Ruling B3 fail
worker_sig = make_sig([slot('Int', 'i64', 'none'), slot('Int', 'i64', 'none')], slot('Int', 'i64', 'none'), may_fail: false, allocates: false)
w_vals = [
  val_rec(0, 'Int', 'i64'),
  val_rec(1, 'Int', 'i64'),
  val_rec(2, 'Int', 'i64'),
  val_rec(3, 'Bool', 'bool'),
  val_rec(4, 'Int', 'i64'),
  val_rec(5, 'Int', 'i64'),
  val_rec(6, 'Int', 'i64'),
  val_rec(7, 'Int', 'i64'),
  val_rec(8, 'Int', 'i64'),
  val_rec(9, 'Int', 'i64'),
  val_rec(10, 'Int', 'i64'),
  val_rec(11, 'Int', 'i64')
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
  op_rec('binary', 10, [9, 5], make_contract('i64_add', %w[i64 i64], 'i64', %w[none none], 'none', proof: { kind: 'int_op_range', result: { empty: false, min: -1_000_000_199_998, max: 1_000_000_199_998 } }), operator: 'add'),
  op_rec('call', 11, [7, 10], make_contract('call', %w[i64 i64], 'i64', %w[none none], 'none'), target: { unit: 0, id: 0 }, signature: worker_sig, tail: 'musttail')
]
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
run_tail_sig = make_sig([slot('Int', 'i64', 'none')], slot('Int', 'i64', 'none'), may_fail: false, allocates: false)
rt_vals = [val_rec(0, 'Int', 'i64'), val_rec(1, 'Int', 'i64'), val_rec(2, 'Int', 'i64')]
rt_ops = [
  op_rec('constant', 1, [], make_contract('i64_constant', [], 'i64', [], 'none'), value: 0),
  op_rec('call', 2, [0, 1], make_contract('call', %w[i64 i64], 'i64', %w[none none], 'none'), target: { unit: 0, id: 0 }, signature: worker_sig)
]
musttail_cf_mir = MIR_ENVELOPE.merge(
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
      blocks: [{ id: 0, scope: FN_SCOPE, parameters: [], operations: rt_ops, terminator: ret_term([2], run_tail_sig) }],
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
musttail_cf_json = File.join(OUT, 'musttail_cf.json')
File.write(musttail_cf_json, JSON.generate(musttail_cf_mir))

hey_fail_unwind = File.join(OUT, 'fail_unwind.hey')
File.write(hey_fail_unwind, <<~HEY)
  fn inner_boom(tag)
    let heap_str = 'owned-heap-string-inside-inner-frame-' + tag
    let heap_arr = [heap_str, 1, 2, 3]
    if len(heap_arr) > 0
      fail 'boom:' + tag
    end
    return 0
  end

  fn outer_frame()
    let outer_str = 'owned-heap-string-inside-outer-frame-cleanup!'
    let rc = inner_boom(slice(outer_str, 0, 5))
    return rc
  end

  program
    says outer_frame()
  end
HEY

c_multifn         = File.join(OUT, 'multifn_cfg.c')
c_strings         = File.join(OUT, 'strings_json.c')
c_heystr_a        = File.join(OUT, 'heystr_mir_a.c')
c_heystr_b        = File.join(OUT, 'heystr_mir_b.c')
c_reuse           = File.join(OUT, 'reuse_mir.c')
c_closures_actors = File.join(OUT, 'closures_actors.c')
c_musttail_cf     = File.join(OUT, 'musttail_cf.c')
c_fail_unwind     = File.join(OUT, 'fail_unwind.c')
mir_fail_unwind   = File.join(OUT, 'fail_unwind.verified.json')

compile_c_batch([
  { name: 'multifn_cfg', kind: 'hey', input: hey_multifn, out_c: c_multifn },
  { name: 'strings_json', kind: 'hey', input: hey_strings, out_c: c_strings },
  { name: 'heystr_mir_a', kind: 'mir', input: heystr_mir_a_json, out_c: c_heystr_a },
  { name: 'heystr_mir_b', kind: 'mir', input: heystr_mir_b_json, out_c: c_heystr_b },
  { name: 'reuse_mir', kind: 'mir', input: reuse_mir_json, out_c: c_reuse },
  { name: 'closures_actors', kind: 'hey', input: hey_closures_actors, out_c: c_closures_actors },
  { name: 'musttail_cf', kind: 'mir', input: musttail_cf_json, out_c: c_musttail_cf },
  { name: 'fail_unwind', kind: 'hey', input: hey_fail_unwind, out_c: c_fail_unwind, out_mir: mir_fail_unwind }
])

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
# CASE 1: Multi-function, CFG loop parallel-phi, mutual recursion, f64, ranges, BigInt promotion
# ==============================================================================
record_case.call('cat1_multifn_cfg_phi_recursion_f64_ranges_and_exact_arith', 'cat1_multifn_control_flow') do |row|
  c_text = File.read(c_multifn)
  need(c_text.include?('/* hey-mir-c: unit_kind=application */'), 'program C unit must declare unit_kind=application')
  need(c_text.include?('int main(int argc, char **argv)'), 'program C unit must emit C main wrapper')
  bin = build_standalone_bin('multifn_cfg', c_multifn)
  out, err, st = run_native(bin)
  need(st.success?, "multifn_cfg failed (exit #{st.exitstatus}):\n#{out}\n#{err}")
  expected_lines = [
    '144',
    '21',
    '36',
    'true',
    'false',
    '5510',
    '7.25',
    '9223372036854775808:9223372036854775808'
  ]
  got_lines = out.lines.map(&:strip)
  need(got_lines == expected_lines, "unexpected stdout lines: #{got_lines.inspect} != #{expected_lines.inspect}")
  stats = parse_alloc_stats(err)
  need(stats['boxes_live'] == 0, "leaked boxes: #{stats.inspect}")
  need(stats['string_backings_live'] == 0, "leaked string backings: #{stats.inspect}")
  row[:lines] = got_lines
end

# ==============================================================================
# CASE 2: HeyStr 16B ABI, embedded NUL, borrow_slice, sds_bridge, Perceus reuse & determinism
# ==============================================================================
record_case.call('cat2_heystr_16b_abi_sds_bridge_perceus_reuse_and_determinism', 'cat2_heystr_and_perceus') do |row|
  # 2A: Standalone .hey string16 + slice + Text.byte_at + Json sds_bridge
  str_bin = build_standalone_bin('strings_json', c_strings)
  out_s, err_s, st_s = run_native(str_bin)
  need(st_s.success?, "strings_json failed (exit #{st_s.exitstatus}):\n#{out_s}\n#{err_s}")
  need(out_s.strip == 'verified-mir-c:118:3', "unexpected strings_json stdout: #{out_s.inspect}")
  stats_s = parse_alloc_stats(err_s)
  need(stats_s['boxes_live'] == 0, "strings_json leaked boxes: #{stats_s.inspect}")
  need(stats_s['string_backings_live'] == 0, "strings_json leaked string backings: #{stats_s.inspect}")

  # 2B: Canonical deterministic C11 emission under function/target permutation
  sha_a = Digest::SHA256.file(c_heystr_a).hexdigest
  sha_b = Digest::SHA256.file(c_heystr_b).hexdigest
  need(sha_a == sha_b, "C11 emission must be deterministic under function/target permutation (#{sha_a} != #{sha_b})")
  need(File.read(c_heystr_a).include?('/* hey-mir-c: unit_kind=library */'), 'library MIR must declare unit_kind=library')

  # 2C: Native C ABI interop with 16-byte HeyStr by value + Perceus cell reuse + LIFO regions
  obj_h = clang_c_to_obj(c_heystr_a, File.join(OUT, 'heystr_mir_a.o'))
  obj_r = clang_c_to_obj(c_reuse, File.join(OUT, 'reuse_mir.o'))
  c_harness = <<~C
    #include <stdint.h>
    #include <stdbool.h>
    #include <string.h>
    #include "hey_runtime.h"
    HeyStr hey_str_escape_slice(void);
    int64_t hey_str_nul_and_static_probe(HeyStr arg);
    HeyValue *hey_perceus_reuse_obj(int64_t x_init, _Bool branch);
    int64_t hey_region_and_append_reuse(void);
    int main(void) {
      hey_runtime_init();
      hey_allocations_reset();

      HeyStr short12 = hey_str_from_bytes("abcdefghijkl", 12);
      if (hey_str_class(&short12) != HEY_STR_SHORT) return 41;
      int64_t probe = hey_str_nul_and_static_probe(short12);
      if (probe != 116) return 42;

      HeyValue *a1 = hey_llvm_allocations_value();
      int64_t live_after_static = hey_llvm_json_get_key_i64(a1, HEY_SDS("string_backings_live"));
      hey_llvm_release_value_ptr(a1);
      if (live_after_static != 0) return 43;

      HeyStr escaped = hey_str_escape_slice();
      if (hey_str_length(&escaped) != 13 || hey_str_class(&escaped) != HEY_STR_OWNED) return 44;
      if (memcmp(hey_str_data(&escaped), "23456789abcde", 13) != 0) return 45;
      hey_llvm_string_release(&escaped);

      hey_allocations_reset();
      HeyValue *reused = hey_perceus_reuse_obj(32, true);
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
      HeyValue *a2 = hey_llvm_allocations_value();
      int64_t live_boxes = hey_llvm_json_get_key_i64(a2, HEY_SDS("boxes_live"));
      int64_t live_str = hey_llvm_json_get_key_i64(a2, HEY_SDS("string_backings_live"));
      hey_llvm_release_value_ptr(a2);
      if (live_boxes != 0) return 54;
      if (live_str != 0) return 55;

      hey_runtime_shutdown();
      return 0;
    }
  C
  h_bin = build_c_harness_bin('heystr_and_reuse', [obj_h, obj_r], c_harness)
  out_h, err_h, st_h = run_native(h_bin, extra_env: { 'HEY_REGION_STATS' => '1' })
  need(st_h.success?, "heystr_and_reuse failed (exit #{st_h.exitstatus}):\n#{out_h}\n#{err_h}")
  row[:c_sha256] = sha_a
  row[:in_place_cell_reused] = true
end

# ==============================================================================
# CASE 3: First-class callables (function_ref + call_indirect) and concurrent Actors
# ==============================================================================
record_case.call('cat3_closures_function_ref_call_indirect_and_actors', 'cat3_closures_and_actors') do |row|
  bin = build_standalone_bin('closures_actors', c_closures_actors)
  out, err, st = run_native(bin)
  need(st.success?, "closures_actors failed (exit #{st.exitstatus}):\n#{out}\n#{err}")
  got_lines = out.lines.map(&:strip)
  expected_lines = [
    'math=344',
    'str=long-prefix-hey-str:value-payload!',
    'actor_total=42'
  ]
  need(got_lines == expected_lines, "unexpected closures_actors stdout: #{got_lines.inspect}")
  stats = parse_alloc_stats(err)
  need(stats['string_backings_made'] == stats['string_backings_retired'], "closures_actors leaked string backings: #{stats.inspect}")
  row[:lines] = got_lines
end

# ==============================================================================
# CASE 4: Clang musttail 100k tail-calls, HeyFrameCleanup longjmp unwind & Ruling B3 exit 1
# ==============================================================================
record_case.call('cat4_musttail_100k_and_exception_cleanup_frame_unwind', 'cat4_musttail_and_exceptions') do |row|
  c_mt_text = File.read(c_musttail_cf)
  need(c_mt_text.include?('HEY_MIR_WEAK int64_t hey_tail_sum('), 'linkonce_odr must emit HEY_MIR_WEAK in C11')
  need(c_mt_text.include?('HEY_MIR_MUSTTAIL_RET(hey_tail_sum('), 'musttail call must emit HEY_MIR_MUSTTAIL_RET')

  obj_mt = clang_c_to_obj(c_musttail_cf, File.join(OUT, 'musttail_cf.o'))
  c_mt_harness = <<~C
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
      int64_t live_str = hey_llvm_json_get_key_i64(allocs, HEY_SDS("string_backings_live"));
      int64_t live_boxes = hey_llvm_json_get_key_i64(allocs, HEY_SDS("boxes_live"));
      hey_llvm_release_value_ptr(allocs);
      if (live_str != 0) return 34;
      if (live_boxes != 0) return 35;
      hey_runtime_shutdown();
      return 0;
    }
  C
  mt_bin = build_c_harness_bin('musttail_cf', [obj_mt], c_mt_harness)
  out_mt, err_mt, st_mt = run_native(mt_bin)
  need(st_mt.success?, "musttail_cf failed (exit #{st_mt.exitstatus}):\n#{out_mt}\n#{err_mt}")

  # Standalone .hey nested frame unwind on `fail` -> Ruling B3 exit status 1 and 0 leaked strings!
  fail_bin = build_standalone_bin('fail_unwind', c_fail_unwind)
  _, err_f, st_f = run_native(fail_bin)
  need(st_f.exitstatus == 1, "expected Ruling B3 exit status 1 on unhandled fail, got #{st_f.exitstatus}:\n#{err_f}")
  need(err_f.include?('boom:owned'), "expected fail message 'boom:owned' on stderr, got:\n#{err_f}")
  stats_f = parse_alloc_stats(err_f)
  need(stats_f['boxes_live'] == 0, "nested fail unwind leaked boxes: #{stats_f.inspect}")
  need(stats_f['string_backings_live'] == 0, "nested fail unwind leaked string backings: #{stats_f.inspect}")
  row[:tail_sum_100k] = 5_000_050_000
  row[:fail_exit_status] = st_f.exitstatus
end

# ==============================================================================
# CASE 5: Unverified MIR gate rejection + update_seed.rb --lower & build_from_seed.sh zero-bridge proof
# ==============================================================================
record_case.call('cat5_unverified_mir_gate_and_zero_bridge_seed_build', 'cat5_seed_zero_bridge') do |row|
  # 5A: Tamper with a verified MIR JSON (drop required release) and confirm emit-c refuses to emit C!
  bad_mir = JSON.parse(File.read(mir_fail_unwind))
  bad_mir['functions'][0]['values'][0]['representation'] = 999
  bad_mir_path = File.join(OUT, 'tampered_unverified.mir.json')
  bad_c_path   = File.join(OUT, 'tampered_unverified.c')
  File.write(bad_mir_path, JSON.generate(bad_mir))
  _, err_bad, st_bad = run_pipeline_cli('emit-c', bad_mir_path, bad_c_path)
  need(!st_bad.success?, 'HeyMirC / emit-c must reject tampered unverified MIR')
  need(!File.exist?(bad_c_path), 'emit-c must not write output file when HeyMirVerify fails')

  # 5B: End-to-end tools/update_seed.rb --lower + tools/build_from_seed.sh without hey_compiler_nodes_bundle.c
  seed_fixture = File.join(OUT, 'seed_micro_app.hey')
  File.write(seed_fixture, <<~HEY)
    fn compute_seed_magic(n)
      let acc = 0
      for i in 1..n
        set acc = acc + i * i
      end
      return acc
    end

    program
      says 'seed_magic=' + to_s(compute_seed_magic(6))
    end
  HEY

  pipeline_wrapper = File.join(OUT, 'seed_pipeline_wrapper')
  File.write(pipeline_wrapper, "#!/bin/sh\nexec '#{NATIVE_DRIVER}' \"$@\"\n")
  File.chmod(0o755, pipeline_wrapper)
  File.write(
    "#{pipeline_wrapper}.build-cache.json",
    JSON.pretty_generate(
      schema: 'hey-native-build-inputs-v1',
      builder: 'seed',
      seed_sha256sums_sha256: Digest::SHA256.file(pipeline_wrapper).hexdigest
    ) + "\n"
  )

  seed_dir = File.join(OUT, 'generated_seed')
  work_dir = File.join(OUT, 'seed_lower_work')
  hey_boot = [File.join(ROOT, 'build/hey-bootstrap'), File.join(BUILD_ROOT, 'build/hey-bootstrap')].find { |p| File.executable?(p) } || File.join(ROOT, 'build/hey-bootstrap')
  boot_c = [File.join(ROOT, 'build/bootstrap'), File.join(ROOT, 'bootstrap'), File.join(BUILD_ROOT, 'build/bootstrap'), File.join(BUILD_ROOT, 'bootstrap')].find { |p| File.executable?(p) }
  out_u, err_u, st_u = Open3.capture3(
    hey_boot, 'update-seed',
    '--out', seed_dir,
    '--pipeline', pipeline_wrapper,
    '--lower', work_dir,
    "micro=#{seed_fixture}"
  )
  need(st_u.success?, "hey-bootstrap update-seed --lower failed:\n#{out_u}\n#{err_u}")

  manifest = JSON.parse(File.read(File.join(seed_dir, 'manifest.json')))
  need(manifest['format'] == 'hey-c-seed' && manifest['version'] == 3, "unexpected seed format: #{manifest.inspect}")
  need(manifest['units'].length == 1 && manifest['units'][0]['unit_kind'] == 'application', "unexpected seed units: #{manifest['units'].inspect}")

  seeded_bin = File.join(OUT, 'seeded_micro_bin')
  out_b, err_b, st_b = Open3.capture3(boot_c, '--from-seed', seed_dir, seeded_bin)
  need(st_b.success?, "bootstrap --from-seed failed:\n#{out_b}\n#{err_b}")

  receipt_raw = File.read("#{seeded_bin}.build-cache.json")
  receipt = JSON.parse(receipt_raw)
  need(!receipt_raw.include?('compiler_nodes'), "seed receipt must NOT reference hey_compiler_nodes_bundle.c: #{receipt_raw}")
  need(receipt['execution_inputs']['inputs'].length == 4, "expected 4 seed inputs (manifest, sums, unit tar.xz, hey_runtime.o): #{receipt.inspect}")

  out_run, err_run, st_run = Open3.capture3({ 'HEY_RC_ASSERT' => '1' }, seeded_bin)
  need(st_run.success?, "seeded binary failed:\n#{out_run}\n#{err_run}")
  need(out_run.strip == 'seed_magic=91', "unexpected seeded binary output: #{out_run.inspect}")
  row[:seed_file_sha256] = manifest['units'][0]['file_sha256']
  row[:zero_compiler_nodes_bridge] = true
  row[:unverified_mir_rejected_msg] = err_bad.lines.first&.strip
end

summary = {
  runtime_obj_sha256: Digest::SHA256.file(RUNTIME_OBJ).hexdigest,
  scope: 'Verified MIR -> mechanical C11 -> clang -std=c11 -Wall -Werror (zero -Iruntime, zero hey_compiler_nodes_bundle.c) -> native execution + seed build',
  cases: rows
}
File.write(File.join(OUT, 'results.json'), JSON.pretty_generate(summary) + "\n")
exit(rows.all? { |r| r[:passed] } ? 0 : 1)
