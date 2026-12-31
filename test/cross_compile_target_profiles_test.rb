#!/usr/bin/env ruby
# frozen_string_literal: true

# Unit and integration tests for self-contained clang-free cross-compilation targets
# (`darwin-arm64`, `darwin-x64`, `linux-x64`, `linux-arm64`, `linux-musl-x64`, `windows-x64`,
# plus `windows-gnu-x64` / Android targets):
#   1. Target catalog, normalization, datalayout/triple/linker metadata, and fail-closed ABI rejections
#      in `stdlib/HeyTargetProfile.hey` and `tools/hey_toolchain_core.hey`.
#   2. Target-aware LLVM IR emission across AAPCS64, System V x86_64, and Win64 (`x86_64-pc-windows-msvc`
#      and `x86_64-w64-windows-gnu`), verifying Win64 `HeyStr` hidden `ptr sret(%HeyStr) align 8`
#      indirect returns, Win64 LLP64 C `long` (`i32`) adaptation, and internal `[2 x i64]` `musttail`
#      preservation.
#   3. Real native object codegen (`llc -filetype=obj`) across Mach-O 64-bit, ELF64 (glibc & musl),
#      and Win64 COFF (`0x8664`), plus C <-> Hey LLVM IR Win64 `HeyStr` / `long` ABI agreement.
#   4. `tools/hey_toolchain.hey` and `tools/hey_selfc_pipeline.hey` `--target` plumbing without host `clang`.
#   5. Self-contained clang-free `bin/subcmds/heyon-compile --target` PE32+ executable linking (`llc` + `lld-link`)
#      and fail-closed refusal of unconfigured host `cc` (Maintainer Ruling B3 exit `2`).

require 'fileutils'
require 'json'
require_relative 'support/real_ir_graph_fixture'
require_relative 'support/llvm_intrinsic_abi'
require 'open3'
require 'tmpdir'

ROOT = File.expand_path('..', __dir__)
BUILD_ROOT = if File.executable?(File.join(ROOT, 'bin/heyon')) || File.executable?(File.join(ROOT, 'build/hey-selfc-pipeline-product'))
               ROOT
             elsif ENV['HEY_ROOT'] && !ENV['HEY_ROOT'].empty?
               File.expand_path(ENV['HEY_ROOT'])
             else
               ROOT
             end
HEY_BIN = [File.join(ROOT, 'bin/heyon'), File.join(BUILD_ROOT, 'bin/heyon')].find { |p| File.executable?(p) } || File.join(ROOT, 'bin/heyon')
HEY_COMPILE = [File.join(ROOT, 'bin/subcmds/heyon-compile'), File.join(BUILD_ROOT, 'bin/subcmds/heyon-compile')].find { |p| File.executable?(p) } || File.join(ROOT, 'bin/subcmds/heyon-compile')
HEY_PHASE = [File.join(ROOT, 'bin/subcmds/heyon-phase'), File.join(BUILD_ROOT, 'bin/subcmds/heyon-phase')].find { |p| File.executable?(p) } || File.join(ROOT, 'bin/subcmds/heyon-phase')
HEY_SELFC = [File.join(ROOT, 'bin/subcmds/heyon-selfc'), File.join(BUILD_ROOT, 'bin/subcmds/heyon-selfc')].find { |p| File.executable?(p) } || File.join(ROOT, 'bin/subcmds/heyon-selfc')
TOOLCHAIN_BIN = [
  File.join(ROOT, 'build/hey-toolchain'), File.join(ROOT, 'libexec/hey/hey-toolchain'),
  File.join(BUILD_ROOT, 'build/hey-toolchain'), File.join(BUILD_ROOT, 'libexec/hey/hey-toolchain')
].find { |p| File.executable?(p) } || File.join(ROOT, 'build/hey-toolchain')
PIPELINE_BIN = [
  ENV['PIPELINE'], ENV['HEY_PIPELINE_BIN'],
  File.join(ROOT, 'build/hey-selfc-pipeline-product'), File.join(ROOT, 'build/hey-selfc-pipeline'), File.join(ROOT, 'libexec/hey/hey-selfc-pipeline'),
  File.join(BUILD_ROOT, 'build/hey-selfc-pipeline-product'), File.join(BUILD_ROOT, 'build/hey-selfc-pipeline'), File.join(BUILD_ROOT, 'libexec/hey/hey-selfc-pipeline')
].compact.reject(&:empty?).find { |p| File.executable?(p) } || File.join(ROOT, 'build/hey-selfc-pipeline-product')

$pass_count = 0
$failures = []

def check(label, ok, detail = nil)
  if ok
    $pass_count += 1
    puts "PASS: #{label}"
  else
    msg = detail ? "#{label} -- #{detail}" : label
    warn "FAIL: #{msg}"
    $failures << msg
  end
end

def find_tool(names, extra_dirs = [])
  search_dirs = extra_dirs + ENV.fetch('PATH', '').split(':')
  Array(names).each do |name|
    search_dirs.each do |dir|
      next if dir.nil? || dir.empty?
      cand = File.join(dir, name)
      return cand if File.file?(cand) && File.executable?(cand)
    end
  end
  nil
end

LLC_BIN = find_tool('llc', %w[/opt/homebrew/opt/llvm/bin /opt/homebrew/bin /usr/local/opt/llvm/bin /usr/bin])
LLD_LINK_BIN = find_tool('lld-link', %w[/opt/homebrew/opt/lld/bin /opt/homebrew/opt/llvm/bin /opt/homebrew/bin /usr/bin])
CLANG_BIN = find_tool('clang', %w[/opt/homebrew/opt/llvm/bin /usr/bin /opt/homebrew/bin])

def base_env(tmp_dir, extra = {})
  rt_cache = File.join(ROOT, 'build/cache/runtime-objects')
  FileUtils.mkdir_p(rt_cache)
  scrubbed = ENV.keys.grep(/\A(HEY_|HTGZ_|CLANG\z|CC\z)/).to_h { |k| [k, nil] }
  scrubbed.merge(
    'PATH' => "/opt/homebrew/bin:/usr/bin:/bin:/usr/sbin:/sbin:#{ENV.fetch('PATH', '')}",
    'TMPDIR' => tmp_dir,
    'XDG_CACHE_HOME' => File.join(tmp_dir, 'xdg-cache'),
    'HEY_CACHE_HOME' => File.join(tmp_dir, 'hey-cache'),
    'HEY_RUNTIME_OBJECT_CACHE_DIR' => rt_cache,
    'HEY_ROOT' => BUILD_ROOT,
    'HEY_STDLIB_PATH' => File.join(ROOT, 'stdlib')
  ).merge(extra)
end

def run_cmd(env, *cmd, chdir: ROOT)
  out, err, st = Open3.capture3(env, *cmd, chdir: chdir)
  [out, err, st.exitstatus]
end

MIR_ENVELOPE = Dir.mktmpdir('hey-cross-env-') do |d|
  env = base_env(d)
  probe_hey = File.join(d, 'probe.hey')
  probe_adm = File.join(d, 'probe.adm.json')
  probe_hir = File.join(d, 'probe.hir.json')
  File.write(probe_hey, "program\n  says 0\nend\n")
  _, e1, s1 = run_cmd(env, PIPELINE_BIN, 'resolve-source', probe_hey, probe_adm)
  raise "envelope resolve-source failed: #{e1}" unless s1 == 0
  _, e2, s2 = run_cmd(env, PIPELINE_BIN, 'emit-hir', probe_adm, probe_hir)
  raise "envelope emit-hir failed: #{e2}" unless s2 == 0
  hdr = JSON.parse(File.read(probe_hir))
  { format: 'hey-mir-artifact', version: 1, producer: hdr.fetch('producer'), source_identity: hdr.fetch('source_identity') }.freeze
end

# Minimal verified MIR builder exercising:
# - C `HeyStr` returns (`hey_str_from_bytes`, `hey_str_from_static`, `hey_str_slice`, `hey_str_to_owned`, `hey_llvm_string_append_owned`)
# - C `long` LLP64 boundaries (`hey_frame_cleanup_push`, `hey_llvm_json_array_literal_seed_value`, `hey_llvm_container_length_i64`, `HeyCallableEntry`)
# - Internal `@hey_fn_*` `[2 x i64]` `musttail` call (`hey_fn_tail_str`)
# - Program `@main` entry wrapper
NK_NODE_REF = 1
NK_SCOPE_REF = 3
NK_RESOLUTION_SCOPE = 13

TY_BOOL = 3
TY_INT = 4
TY_STRING = 6
TY_ARRAY = 8
TY_CALLABLE = 15

OP_ADD = 8
OP_LESS_EQUAL = 17

REP_VOID = 0
REP_I64 = 1
REP_F64 = 2
REP_BOOL = 3
REP_NIL = 4
REP_STRING16 = 5
REP_MANAGED_INT = 6
REP_BYTES = 7
REP_ARRAY = 8
REP_OBJECT = 9
REP_RANGE = 10
REP_RANGE_I64 = 11
REP_CALLABLE = 12
REP_ACTOR = 13
REP_DYNAMIC = 14
REP_REGION_TOKEN = 15

OWN_NONE = 1
OWN_BORROW = 2
OWN_CONSUME = 3
OWN_OWNED = 4
OWN_BORROWED = 5
OWN_END_BORROW_VIEW = 9

LINK_LINKONCE_ODR = 2
PROOF_PERCEUS_REUSE = 5

FN_SCOPE = { kind_id: NK_SCOPE_REF, unit_id: 0, scope_id: 1 }.freeze
SUB_SCOPE = { kind_id: NK_SCOPE_REF, unit_id: 0, scope_id: 2 }.freeze

def slot(type, rep, ownership)
  { type: type, representation: rep, ownership: ownership }
end

def abi_for(rep)
  case rep
  when REP_MANAGED_INT, REP_BYTES, REP_ARRAY, REP_OBJECT, REP_RANGE, REP_CALLABLE, REP_ACTOR, REP_DYNAMIC then 'HeyValue*'
  when REP_STRING16 then 'HeyStr'
  when REP_RANGE_I64 then '{int64_t, int64_t}'
  when REP_REGION_TOKEN then 'void*'
  when REP_F64 then 'double'
  when REP_BOOL then 'i1'
  when REP_I64 then 'int64_t'
  when REP_NIL then 'i8'
  else 'void'
  end
end

def managed_rep?(rep)
  [REP_MANAGED_INT, REP_BYTES, REP_ARRAY, REP_OBJECT, REP_RANGE, REP_CALLABLE, REP_ACTOR, REP_DYNAMIC, REP_STRING16].include?(rep)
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

def make_contract(op_reps, res_rep, op_own, res_own, runtime: nil, proof: nil, literal: nil, may_fail: false, allocates: false, fresh: nil, orig_op: nil)
  eff = { may_fail: may_fail, allocates: allocates }
  eff[:fresh] = fresh unless fresh.nil?
  c = {
    runtime: runtime,
    operand_representations: op_reps,
    result_representation: res_rep,
    effects: eff,
    ownership: { operands: op_own, result: res_own },
    proof: proof
  }
  unless literal.nil?
    lit = literal.is_a?(Hash) ? literal.dup : literal
    if lit.is_a?(Hash) && lit.key?(:bytes) && !lit.key?(:byte_length)
      lit[:byte_length] = lit[:bytes].length
    end
    c[:literal] = lit
  end
  c[:orig_op] = mir_op_id(orig_op) unless orig_op.nil?
  c
end

def val_rec(id, type, rep, owner: nil, cleanup_slot: nil)
  rec = { id: id, type: type, representation: rep, owner: owner, origin: nil }
  rec[:cleanup_slot] = cleanup_slot unless cleanup_slot.nil?
  rec
end

def op_rec(kind, result, operands, physical, extra_attrs = {})
  {
    op: mir_op_id(kind),
    result: result,
    operands: operands,
    attributes: extra_attrs.merge(physical: physical),
    edges: [],
    origin: nil
  }
end

def ret_term(operands, sig)
  res_rep = sig[:result][:representation]
  op_reps = operands.empty? ? [] : [res_rep]
  op_own = operands.empty? ? [] : [managed_rep?(res_rep) ? OWN_CONSUME : OWN_NONE]
  {
    op: mir_op_id('return'),
    result: nil,
    operands: operands,
    attributes: {
      signature: sig,
      physical: make_contract(op_reps, REP_VOID, op_own, OWN_NONE)
    },
    edges: [],
    origin: nil
  }
end

def build_cross_abi_mir_module
  root_scope = { kind_id: NK_SCOPE_REF, unit_id: 0, scope_id: 0 }
  scopes = [
    {
      kind_id: NK_RESOLUTION_SCOPE,
      id: root_scope,
      origin: { kind_id: NK_NODE_REF, unit_id: 0, node_id: 0 },
      parent: nil,
      kind: 1,
      span: nil
    },
    {
      kind_id: NK_RESOLUTION_SCOPE,
      id: FN_SCOPE,
      origin: { kind_id: NK_NODE_REF, unit_id: 0, node_id: 1 },
      parent: root_scope,
      kind: 4,
      span: nil
    },
    {
      kind_id: NK_RESOLUTION_SCOPE,
      id: SUB_SCOPE,
      origin: { kind_id: NK_NODE_REF, unit_id: 0, node_id: 2 },
      parent: FN_SCOPE,
      kind: 7,
      span: nil
    }
  ]

  entry_sig = make_sig([], slot(TY_INT, REP_I64, OWN_NONE))
  tail_sig = make_sig([slot(TY_INT, REP_I64, OWN_NONE), slot(TY_STRING, REP_STRING16, OWN_CONSUME)], slot(TY_STRING, REP_STRING16, OWN_OWNED), may_fail: false, allocates: false)

  # Function 0: exercises C HeyStr returns, C long calls, cleanup_frame, function_ref, and calls tail_str
  fn0_vals = [
    val_rec(0, TY_STRING, REP_STRING16, cleanup_slot: 0), # heap string16_constant -> hey_str_from_bytes
    val_rec(1, TY_INT, REP_I64),                          # slice start = 1
    val_rec(2, TY_INT, REP_I64),                          # slice len = 14
    val_rec(3, TY_STRING, REP_STRING16, owner: 0),        # borrow_slice -> hey_str_slice
    val_rec(4, TY_STRING, REP_STRING16, cleanup_slot: 2), # to_owned -> hey_str_to_owned
    val_rec(5, TY_STRING, REP_STRING16),                  # >12B static string -> hey_str_from_static
    val_rec(6, TY_STRING, REP_STRING16, cleanup_slot: 0), # append -> hey_llvm_string_append_owned
    val_rec(7, TY_INT, REP_I64),                          # elem = 2 (c_long boundary!)
    val_rec(8, TY_ARRAY, REP_ARRAY, cleanup_slot: 1),     # hey_llvm_json_array_literal_seed_value(c_long)
    val_rec(9, TY_INT, REP_I64),                          # hey_llvm_container_length_i64(ptr) -> c_long
    val_rec(10, TY_CALLABLE, REP_CALLABLE),               # function_ref -> HeyCallableEntry(ptr, c_long)
    val_rec(11, TY_STRING, REP_STRING16),                 # call @hey_fn_tail_str
    val_rec(12, TY_ARRAY, REP_ARRAY, cleanup_slot: 1)     # json_push_i64_owned(ptr, c_long)
  ]
  fn0_ops = [
    op_rec('constant', 0, [], make_contract([], REP_STRING16, [], OWN_OWNED, literal: { bytes: 'win64-sret-heap-probe'.bytes })),
    op_rec('constant', 1, [], make_contract([], REP_I64, [], OWN_NONE), value: 1),
    op_rec('constant', 2, [], make_contract([], REP_I64, [], OWN_NONE), value: 14),
    op_rec('borrow_slice', 3, [0, 1, 2], make_contract([REP_STRING16, REP_I64, REP_I64], REP_STRING16, [OWN_BORROW, OWN_NONE, OWN_NONE], OWN_BORROWED)),
    op_rec('to_owned', 4, [3, 0], make_contract([REP_STRING16, REP_STRING16], REP_STRING16, [OWN_BORROW, OWN_BORROW], OWN_OWNED, allocates: true)),
    op_rec('end_borrow', nil, [3, 0], make_contract([REP_STRING16, REP_STRING16], REP_VOID, [OWN_END_BORROW_VIEW, OWN_BORROW], OWN_NONE)),
    op_rec('drop', nil, [0], make_contract([REP_STRING16], REP_VOID, [OWN_CONSUME], OWN_NONE)),
    op_rec('constant', 5, [], make_contract([], REP_STRING16, [], OWN_OWNED, literal: { bytes: 'static-immortal-cross-abi-str'.bytes })),
    op_rec('reuse', 6, [4, 5], make_contract([REP_STRING16, REP_STRING16], REP_STRING16, [OWN_CONSUME, OWN_BORROW], OWN_OWNED, proof: { kind: PROOF_PERCEUS_REUSE }, may_fail: true, allocates: true, orig_op: 'binary').merge(result_type: TY_STRING), operator: OP_ADD),
    op_rec('drop', nil, [5], make_contract([REP_STRING16], REP_VOID, [OWN_CONSUME], OWN_NONE)),
    op_rec('constant', 7, [], make_contract([], REP_I64, [], OWN_NONE), value: 2),
    op_rec('array_seed', 8, [], make_contract([], REP_ARRAY, [], OWN_OWNED, may_fail: true, allocates: true, fresh: true), capacity: 4),
    op_rec('reuse', 12, [8, 7], make_contract([REP_ARRAY, REP_I64], REP_ARRAY, [OWN_CONSUME, OWN_NONE], OWN_OWNED, proof: { kind: PROOF_PERCEUS_REUSE }, may_fail: true, allocates: true, orig_op: 'container_push')),
    op_rec('length', 9, [12], make_contract([REP_ARRAY], REP_I64, [OWN_BORROW], OWN_NONE, may_fail: true).merge(c_long_mask: 65536)),
    op_rec('drop', nil, [12], make_contract([REP_ARRAY], REP_VOID, [OWN_CONSUME], OWN_NONE)),
    op_rec('function_ref', 10, [], make_contract([], REP_CALLABLE, [], OWN_OWNED, allocates: true), target: { unit: 0, id: 1 }),
    op_rec('drop', nil, [10], make_contract([REP_CALLABLE], REP_VOID, [OWN_CONSUME], OWN_NONE)),
    op_rec('call', 11, [9, 6], make_contract([REP_I64, REP_STRING16], REP_STRING16, [OWN_NONE, OWN_CONSUME], OWN_OWNED), target: { unit: 0, id: 1 }, signature: tail_sig),
    op_rec('drop', nil, [11], make_contract([REP_STRING16], REP_VOID, [OWN_CONSUME], OWN_NONE))
  ]
  cleanup_frame = {
    enabled: true,
    count: 3,
    kinds: 'SvS',
    slots: [
      { slot_id: 0, tag: 'S', representation: REP_STRING16 },
      { slot_id: 1, tag: 'v', representation: REP_ARRAY },
      { slot_id: 2, tag: 'S', representation: REP_STRING16 }
    ]
  }

  # Function 1: internal `[2 x i64]` (`string16`) `musttail` worker
  fn1_vals = [
    val_rec(0, TY_INT, REP_I64),
    val_rec(1, TY_STRING, REP_STRING16),
    val_rec(2, TY_INT, REP_I64),
    val_rec(3, TY_BOOL, REP_BOOL),
    val_rec(4, TY_STRING, REP_STRING16)
  ]
  fn1_b0_ops = [
    op_rec('constant', 2, [], make_contract([], REP_I64, [], OWN_NONE), value: 0),
    op_rec('binary', 3, [0, 2], make_contract([REP_I64, REP_I64], REP_BOOL, [OWN_NONE, OWN_NONE], OWN_NONE), operator: OP_LESS_EQUAL)
  ]
  fn1_b0_term = {
    op: mir_op_id('conditional_branch'),
    result: nil,
    operands: [3],
    attributes: { physical: make_contract([REP_BOOL], REP_VOID, [OWN_NONE], OWN_NONE) },
    edges: [
      { target: 1, arguments: [], representations: [], ownership: [] },
      { target: 2, arguments: [], representations: [], ownership: [] }
    ],
    origin: nil
  }
  fn1_b2_ops = [
    op_rec('call', 4, [2, 1], make_contract([REP_I64, REP_STRING16], REP_STRING16, [OWN_NONE, OWN_CONSUME], OWN_OWNED), target: { unit: 0, id: 1 }, signature: tail_sig, tail: 'musttail')
  ]

  MIR_ENVELOPE.merge(
    scopes: scopes,
    functions: [
      {
        scope: FN_SCOPE,
        target: { unit: 0, id: 0 },
        parameters: [],
        result_type: TY_INT,
        signature: entry_sig,
        cleanup_frame: cleanup_frame,
        values: fn0_vals,
        blocks: [
          { id: 0, scope: FN_SCOPE, parameters: [], operations: fn0_ops, terminator: ret_term([9], entry_sig) }
        ],
        entry: 0
      },
      {
        scope: FN_SCOPE,
        target: { unit: 0, id: 1 },
        linkage: LINK_LINKONCE_ODR,
        parameters: [0, 1],
        result_type: TY_STRING,
        signature: tail_sig,
        values: fn1_vals,
        blocks: [
          { id: 0, scope: FN_SCOPE, parameters: [], operations: fn1_b0_ops, terminator: fn1_b0_term },
          { id: 1, scope: SUB_SCOPE, parameters: [], operations: [], terminator: ret_term([1], tail_sig) },
          { id: 2, scope: SUB_SCOPE, parameters: [], operations: fn1_b2_ops, terminator: ret_term([4], tail_sig) }
        ],
        entry: 0
      }
    ],
    targets: [
      { target: { unit: 0, id: 0 }, symbol: 'hey_fn_cross_entry', signature: entry_sig },
      { target: { unit: 0, id: 1 }, symbol: 'hey_fn_tail_str', linkage: LINK_LINKONCE_ODR, signature: tail_sig }
    ],
    entry: { unit: 0, id: 0 },
    entry_returns_status: true
  )
end

# Minimal standalone MIR module with zero runtime allocations for pure PE32+ link verification
def build_minimal_entry_mir_module
  root_scope = { kind_id: NK_SCOPE_REF, unit_id: 0, scope_id: 0 }
  scopes = [
    {
      kind_id: NK_RESOLUTION_SCOPE,
      id: root_scope,
      origin: { kind_id: NK_NODE_REF, unit_id: 0, node_id: 0 },
      parent: nil,
      kind: 1,
      span: nil
    },
    {
      kind_id: NK_RESOLUTION_SCOPE,
      id: FN_SCOPE,
      origin: { kind_id: NK_NODE_REF, unit_id: 0, node_id: 1 },
      parent: root_scope,
      kind: 4,
      span: nil
    }
  ]
  entry_sig = make_sig([], slot(TY_INT, REP_I64, OWN_NONE), may_fail: false, allocates: false)
  MIR_ENVELOPE.merge(
    scopes: scopes,
    functions: [
      {
        scope: FN_SCOPE,
        target: { unit: 0, id: 0 },
        parameters: [],
        result_type: TY_INT,
        signature: entry_sig,
        values: [val_rec(0, TY_INT, REP_I64)],
        blocks: [
          {
            id: 0,
            scope: FN_SCOPE,
            parameters: [],
            operations: [op_rec('constant', 0, [], make_contract([], REP_I64, [], OWN_NONE), value: 0)],
            terminator: ret_term([0], entry_sig)
          }
        ],
        entry: 0
      }
    ],
    targets: [{ target: { unit: 0, id: 0 }, symbol: 'hey_fn_min_entry', signature: entry_sig }],
    entry: { unit: 0, id: 0 },
    entry_returns_status: true
  )
end

t_start = Process.clock_gettime(Process::CLOCK_MONOTONIC)

Dir.mktmpdir('hey-cross-target-profiles-', '/tmp') do |raw_tmp|
  tmp = File.realpath(raw_tmp)
  env = base_env(tmp)

  mir_path = File.join(tmp, 'cross_abi.mir.json')
  min_mir_path = File.join(tmp, 'min_entry.mir.json')
  File.write(mir_path, JSON.generate(build_cross_abi_mir_module))
  File.write(min_mir_path, JSON.generate(build_minimal_entry_mir_module))

  # ============================================================================
  # 1 & 2. HeyMirLlvm Target Catalog, Rejections & Multi-Target IR Emission
  #        (batched in a single hey invocation for <0.5s runtime)
  # ============================================================================
  batch_hey = File.join(tmp, 'emit_batch.hey')
  batch_json_path = File.join(tmp, 'batch_report.json')
  File.write(batch_hey, <<~HEY)
    import 'stdlib:Cli'
    import 'stdlib:Files'
    import 'stdlib:Json'
    import 'stdlib:HeyTargetProfile'
    import 'stdlib:HeyMirLlvm'

    program
      let args = Cli.args()
      let mir = Json.decode(Files.read_text(args[0]))
      let min_mir = Json.decode(Files.read_text(args[1]))
      let out_dir = args[2]
      let report_path = args[3]

      let supported = HeyTargetProfile.supported_targets()
      let specs = [
        'darwin-arm64',
        'darwin-x64',
        'linux-x64',
        'linux-arm64',
        'linux-musl-x64',
        'windows-x64',
        'x86_64-w64-windows-gnu'
      ]
      let profiles = {}
      let ir_files = {}
      for spec in specs
        let pr = HeyTargetProfile.resolve(spec)
        if !pr.ok
          fail 'resolve failed for ' + spec + ': ' + to_json(pr)
        end
        set profiles = put(profiles, spec, pr.value)
        let em = HeyMirLlvm.emit_module_for_target(mir, spec)
        if !em.ok
          fail 'emit_module_for_target failed for ' + spec + ': ' + to_json(em)
        end
        let ll_path = Files.join(out_dir, spec + '.ll')
        let wr = Files.write_atomic(ll_path, em.value)
        if !wr.ok
          fail 'failed writing ' + ll_path
        end
        set ir_files = put(ir_files, spec, ll_path)
      end

      let min_win = HeyMirLlvm.emit_module_for_target(min_mir, 'windows-x64')
      if !min_win.ok
        fail 'emit_module_for_target min_win failed: ' + to_json(min_win)
      end
      let min_win_ll = Files.join(out_dir, 'min_windows_x64.ll')
      let wr_min = Files.write_atomic(min_win_ll, min_win.value)
      if !wr_min.ok
        fail 'failed writing min_windows_x64.ll'
      end

      let bad_specs = [
        'x86_64-linux-gnux32',
        'aarch64_be-unknown-linux-gnu',
        'aarch64-pc-windows-msvc',
        'armv7-unknown-linux-gnueabihf',
        'bogus-target'
      ]
      let rejections = {}
      for bspec in bad_specs
        let br = HeyTargetProfile.resolve(bspec)
        set rejections = put(rejections, bspec, {ok: br.ok})
      end

      let report = {
        supported: supported,
        profiles: profiles,
        ir_files: ir_files,
        min_win_ll: min_win_ll,
        rejections: rejections
      }
      let wr_rep = Files.write_atomic(report_path, Json.encode(report) + "\\n")
      if !wr_rep.ok
        fail 'failed writing batch report'
      end
    end
  HEY

  out, err, rc = run_cmd(env, HEY_BIN, batch_hey, mir_path, min_mir_path, tmp, batch_json_path)
  check('HeyMirLlvm multi-target profile + IR batch succeeds', rc == 0, "rc=#{rc} err=#{err} out=#{out}")
  abort('cannot continue without batch report') unless File.exist?(batch_json_path)

  report = JSON.parse(File.read(batch_json_path))
  required_targets = %w[darwin-arm64 darwin-x64 linux-x64 linux-arm64 linux-musl-x64 windows-x64]
  required_targets.each do |t|
    check("HeyMirLlvm.supported_targets includes #{t}", report['supported'].include?(t))
  end

  expected_profiles = {
    'darwin-arm64' => ['arm64-apple-macosx13.0.0', 'aarch64', 'mach-o', 'apple-system', 64, 'aarch64-reg2', 'ld64.lld', 'e-m:o-'],
    'darwin-x64' => ['x86_64-apple-macosx13.0.0', 'sysv-x86_64', 'mach-o', 'apple-system', 64, 'sysv-reg2', 'ld64.lld', 'e-m:o-'],
    'linux-x64' => ['x86_64-unknown-linux-gnu', 'sysv-x86_64', 'elf', 'glibc', 64, 'sysv-reg2', 'ld.lld', 'e-m:e-'],
    'linux-arm64' => ['aarch64-unknown-linux-gnu', 'aarch64', 'elf', 'glibc', 64, 'aarch64-reg2', 'ld.lld', 'e-m:e-'],
    'linux-musl-x64' => ['x86_64-unknown-linux-musl', 'sysv-x86_64', 'elf', 'musl', 64, 'sysv-reg2', 'ld.lld', 'e-m:e-'],
    'windows-x64' => ['x86_64-pc-windows-msvc', 'windows-x86_64', 'coff', 'msvc', 32, 'win64-sret-indirect', 'lld-link', 'e-m:w-'],
    'x86_64-w64-windows-gnu' => ['x86_64-w64-windows-gnu', 'windows-x86_64', 'coff', 'mingw', 32, 'win64-sret-indirect', 'lld-link', 'e-m:w-']
  }

  expected_profiles.each do |spec, (triple, family, fmt, libc, clong, heystr_abi, linker, dl_prefix)|
    prof = report.dig('profiles', spec)
    check(
      "profile metadata for #{spec}",
      prof &&
        prof['triple'] == triple &&
        prof['family'] == family &&
        prof['object_format'] == fmt &&
        prof['libc'] == libc &&
        prof['c_long_bits'] == clong &&
        prof['heystr_c_abi'] == heystr_abi &&
        prof['linker_flavor'] == linker &&
        prof['data_layout'].to_s.start_with?(dl_prefix),
      prof.inspect
    )
  end

  report['rejections'].each do |bad_spec, res|
    check("fail-closed target ABI rejection for #{bad_spec}", res['ok'] == false, res.inspect)
  end

  # Verify LP64 / two-GPR `HeyStr` targets (`darwin-*`, `linux-*`)
  %w[darwin-arm64 darwin-x64 linux-x64 linux-arm64 linux-musl-x64].each do |spec|
    mod = LlvmIntrinsicAbi.probe_module(report.dig('ir_files', spec))
    prof = report.dig('profiles', spec)
    check("IR header triple + datalayout for #{spec}",
          mod.target_triple == prof['triple'] && mod.data_layout == prof['data_layout'])
    check("LP64 #{spec} uses direct [2 x i64] C HeyStr returns (zero sret)",
          mod.decl('hey_str_from_static')&.signature?('ptr', returns: '[2 x i64]') &&
            mod.decl('hey_str_slice')&.signature?('ptr', 'i64', 'i64', returns: '[2 x i64]') &&
            mod.decl('hey_str_to_owned')&.signature?('ptr', returns: '[2 x i64]') &&
            mod.decl('hey_llvm_string_append_owned')&.signature?('ptr', 'ptr', returns: '[2 x i64]') &&
            mod.decls.none?(&:any_sret?))
    entry_fn = mod.fn('__hey_callable_entry_hey_fn_tail_str')
    check("LP64 #{spec} uses i64 for C long runtime boundaries and HeyCallableEntry",
          mod.decl('hey_frame_cleanup_push')&.signature?('ptr', 'ptr', 'ptr', 'i64', returns: 'void') &&
            mod.decl('hey_llvm_json_array_literal_seed_value')&.signature?('i64', returns: 'ptr') &&
            mod.decl('hey_llvm_container_length_i64')&.signature?('ptr', returns: 'i64') &&
            entry_fn&.linkage == 'private' && entry_fn.signature?('ptr', 'i64', returns: 'ptr'))
    tail_fn = mod.fn('hey_fn_tail_str')
    check("LP64 #{spec} preserves [2 x i64] musttail internal calls",
          tail_fn&.linkage == 'linkonce_odr' &&
            tail_fn.signature?('i64', '[2 x i64]', returns: '[2 x i64]') &&
            tail_fn.calls?('hey_fn_tail_str', tail: 'musttail', return_type: '[2 x i64]'))
  end

  # Verify Win64 (`windows-x64` MSVC and `x86_64-w64-windows-gnu` MinGW) ABI lowering
  %w[windows-x64 x86_64-w64-windows-gnu].each do |spec|
    mod = LlvmIntrinsicAbi.probe_module(report.dig('ir_files', spec))
    prof = report.dig('profiles', spec)
    check("Win64 IR header triple + COFF datalayout for #{spec}",
          mod.target_triple == prof['triple'] && mod.data_layout == prof['data_layout'])
    sret_decl = ->(nm, *pts) { (d = mod.decl(nm)) && d.signature?(*pts, returns: 'void') && d.sret?(0, align: 8, type_includes: 'HeyStr') }
    check("Win64 #{spec} lowers C HeyStr returns via hidden ptr sret(%HeyStr) align 8",
          mod.inst?('alloca', align: 8, allocated_type_includes: 'HeyStr') &&
            sret_decl.call('hey_str_from_static', 'ptr', 'ptr') &&
            sret_decl.call('hey_str_slice', 'ptr', 'ptr', 'i64', 'i64') &&
            sret_decl.call('hey_str_to_owned', 'ptr', 'ptr') &&
            sret_decl.call('hey_llvm_string_append_owned', 'ptr', 'ptr', 'ptr') &&
            mod.calls?('hey_str_slice', return_type: 'void', sret_align: 8, sret_type_includes: 'HeyStr') &&
            mod.inst?('load', type: '[2 x i64]', align: 8) &&
            mod.decls.none? { |d| d.name.start_with?('hey_str_') && d.return_type == '[2 x i64]' })
    entry_fn = mod.fn('__hey_callable_entry_hey_fn_tail_str')
    check("Win64 #{spec} lowers LLP64 C long boundaries as i32 with trunc/sext around i64 SSA",
          mod.decl('hey_frame_cleanup_push')&.signature?('ptr', 'ptr', 'ptr', 'i32', returns: 'void') &&
            mod.calls?('hey_frame_cleanup_push', return_type: 'void') &&
            mod.decl('hey_llvm_json_array_literal_seed_value')&.signature?('i32', returns: 'ptr') &&
            mod.decl('hey_llvm_container_length_i64')&.signature?('ptr', returns: 'i32') &&
            mod.inst?('trunc', from: 'i64', to: 'i32') &&
            mod.inst?('sext', from: 'i32', to: 'i64') &&
            entry_fn&.linkage == 'private' && entry_fn.signature?('ptr', 'i32', returns: 'ptr'))
    tail_fn = mod.fn('hey_fn_tail_str')
    check("Win64 #{spec} preserves [2 x i64] SSA & musttail convention for internal Hey functions",
          tail_fn&.linkage == 'linkonce_odr' &&
            tail_fn.signature?('i64', '[2 x i64]', returns: '[2 x i64]') &&
            tail_fn.calls?('hey_fn_tail_str', tail: 'musttail', return_type: '[2 x i64]'))
  end

  # ============================================================================
  # 3. Real Native Object Codegen (`llc`) & Win64 C <-> Hey IR ABI Verification
  # ============================================================================
  check('LLVM llc available for clang-free object codegen verification', !LLC_BIN.nil?, 'llc not found')
  if LLC_BIN
    obj_checks = {
      'darwin-arm64' => [:macho64, 0x0100000c],
      'darwin-x64' => [:macho64, 0x01000007],
      'linux-x64' => [:elf64, 0x3e],
      'linux-arm64' => [:elf64, 0xb7],
      'linux-musl-x64' => [:elf64, 0x3e],
      'windows-x64' => [:coff_amd64, 0x8664],
      'x86_64-w64-windows-gnu' => [:coff_amd64, 0x8664]
    }

    obj_checks.each do |spec, (kind, expected_machine)|
      prof = report.dig('profiles', spec)
      ll_path = report.dig('ir_files', spec)
      obj_path = File.join(tmp, "#{spec}#{prof['obj_suffix']}")
      _, err_llc, rc_llc = run_cmd(env, LLC_BIN, "-mtriple=#{prof['triple']}", '-filetype=obj', '-O2', ll_path, '-o', obj_path)
      check("llc -O2 compiles #{spec} (#{prof['triple']}) IR cleanly", rc_llc == 0 && File.exist?(obj_path), err_llc)
      next unless File.exist?(obj_path)

      hdr = File.binread(obj_path, 24)
      case kind
      when :macho64
        magic, cputype = hdr.unpack('V2')
        check("Mach-O 64-bit magic + CPU header for #{spec}", magic == 0xfeedfacf && cputype == expected_machine,
              format('magic=0x%08x cpu=0x%08x', magic.to_i, cputype.to_i))
      when :elf64
        ei_mag = hdr.byteslice(0, 4)
        ei_class, ei_data = hdr.byteslice(4, 2).unpack('C2')
        e_machine = hdr.byteslice(18, 2).unpack1('v')
        check("ELF64 little-endian magic + e_machine for #{spec}",
              ei_mag == "\x7FELF".b && ei_class == 2 && ei_data == 1 && e_machine == expected_machine,
              format('class=%d data=%d machine=0x%x', ei_class.to_i, ei_data.to_i, e_machine.to_i))
      when :coff_amd64
        machine = hdr.unpack1('v')
        check("Win64 COFF IMAGE_FILE_MACHINE_AMD64 (0x8664) header for #{spec}",
              machine == expected_machine, format('machine=0x%04x', machine.to_i))
      end
    end
  end

  if CLANG_BIN
    c_probe = File.join(tmp, 'win64_c_abi_probe.c')
    c_probe_bc = File.join(tmp, 'win64_c_abi_probe.bc')
    File.write(c_probe, <<~C)
      #include <stdint.h>
      #include <stddef.h>
      typedef struct HeyStr { uint32_t length; char inline_bytes[4]; const char *ptr; } HeyStr;
      HeyStr hey_str_from_static(const char *s);
      void hey_frame_cleanup_push(void *f, void *const *s, const char *k, long count);
      HeyStr probe_call(const char *s, void *f, long n) {
        hey_frame_cleanup_push(f, 0, "S", n);
        return hey_str_from_static(s);
      }
    C
    _, _err_c, rc_c = run_cmd(env, CLANG_BIN, '-target', 'x86_64-pc-windows-msvc', '-O1', '-c', '-emit-llvm', c_probe, '-o', c_probe_bc)
    if rc_c == 0 && File.exist?(c_probe_bc)
      c_mod = LlvmIntrinsicAbi.probe_module(c_probe_bc)
      c_sret = c_mod.decl('hey_str_from_static')
      c_push = c_mod.decl('hey_frame_cleanup_push')
      check('Win64 C frontend agrees with HeyMirLlvm: HeyStr uses sret(%struct.HeyStr) align 8 and long is i32',
            c_sret&.signature?('ptr', 'ptr', returns: 'void') &&
              c_sret.sret?(0, align: 8, type_includes: 'HeyStr') &&
              c_push&.signature?('ptr', 'ptr', 'ptr', 'i32', returns: 'void'))
    end
  end

  # ============================================================================
  # 4. `tools/hey_toolchain.hey` & `tools/hey_selfc_pipeline.hey` `--target`
  # ============================================================================
  # Run hey_toolchain with PATH stripped of clang/cc so clang-free target-profile is proven
  minimal_sys_bin = File.join(tmp, 'sys-bin')
  FileUtils.mkdir_p(minimal_sys_bin)
  %w[env sh uname dirname basename pwd printf test mkdir cp mv rm cat chmod mktemp tr awk sed grep head shasum sha256sum].each do |util|
    real = find_tool(util, %w[/bin /usr/bin])
    File.symlink(real, File.join(minimal_sys_bin, util)) if real && !File.exist?(File.join(minimal_sys_bin, util))
  end
  clang_free_env = base_env(tmp, 'PATH' => minimal_sys_bin)

  out_tt, err_tt, rc_tt = run_cmd(clang_free_env, TOOLCHAIN_BIN, 'toolchain', '--target-table')
  check('hey-toolchain --target-table succeeds without clang on PATH', rc_tt == 0, err_tt)
  tt_doc = JSON.parse(out_tt)
  tt = tt_doc.fetch('targets')
  tt_names = tt.map { |r| r['name'] }
  %w[linux-x64 linux-arm64 linux-musl-x64 android-arm64-v8a android-x86_64].each do |t|
    check("hey-toolchain ELF --target-table includes #{t}", tt_names.include?(t))
  end
  check('hey-toolchain --target-table preserves exact hey-target-table-v1 + 8-key StdlibTargetArchive ELF schema',
        tt_doc['schema'] == 'hey-target-table-v1' &&
          tt.all? { |r| r.keys.sort == %w[elf_class elf_data elf_machine family llvm_triple name object_format triple] })

  out_ct, err_ct, rc_ct = run_cmd(clang_free_env, TOOLCHAIN_BIN, 'toolchain', '--cross-targets')
  check('hey-toolchain --cross-targets succeeds clang-free and includes all 6 primary targets',
        rc_ct == 0 && (required_targets - JSON.parse(out_ct).fetch('targets').map { |r| r['name'] }).empty?,
        err_ct)

  out_tp, err_tp, rc_tp = run_cmd(clang_free_env, TOOLCHAIN_BIN, 'toolchain', '--target-profile', '--target', 'windows-x64')
  check('hey-toolchain --target-profile --target windows-x64 succeeds clang-free', rc_tp == 0, err_tp)
  tp_win = JSON.parse(out_tp)
  check('clang-free --target-profile returns canonical 3-key Win64 JSON',
        tp_win.keys.sort == %w[data_layout family triple] &&
          tp_win['triple'] == 'x86_64-pc-windows-msvc' &&
          tp_win['family'] == 'windows-x86_64' &&
          tp_win['data_layout'].start_with?('e-m:w-'),
        tp_win.inspect)

  out_plan_musl, err_plan_musl, rc_plan_musl = run_cmd(
    clang_free_env, TOOLCHAIN_BIN, 'toolchain', '--cross-target-plan', '--target', 'linux-musl-x64'
  )
  out_plan_glibc, _, rc_plan_glibc = run_cmd(
    clang_free_env, TOOLCHAIN_BIN, 'toolchain', '--cross-target-plan', '--target', 'linux-x64'
  )
  check('hey-toolchain --cross-target-plan distinguishes musl vs glibc ELF cross targets',
        rc_plan_musl == 0 && rc_plan_glibc == 0 &&
          JSON.parse(out_plan_musl).dig('target', 'libc') == 'musl' &&
          JSON.parse(out_plan_musl).dig('target', 'zig_target') == 'x86_64-linux-musl' &&
          JSON.parse(out_plan_musl).dig('target', 'linker_flavor') == 'ld.lld' &&
          JSON.parse(out_plan_glibc).dig('target', 'libc') == 'glibc' &&
          JSON.parse(out_plan_glibc).dig('target', 'zig_target') == 'x86_64-linux-gnu',
        err_plan_musl)

  pipe_musl_ll = File.join(tmp, 'pipeline_musl.ll')
  _, err_pm, rc_pm = run_cmd(
    clang_free_env, PIPELINE_BIN, '--target=linux-musl-x64', 'emit-llvm', min_mir_path, pipe_musl_ll
  )
  musl_mod = rc_pm == 0 && File.exist?(pipe_musl_ll) ? LlvmIntrinsicAbi.probe_module(pipe_musl_ll) : nil
  check('hey_selfc_pipeline.hey --target=linux-musl-x64 emit-llvm writes musl target headers',
        !musl_mod.nil? &&
          musl_mod.target_triple == 'x86_64-unknown-linux-musl' &&
          musl_mod.data_layout.start_with?('e-m:e-'),
        err_pm)

  # ============================================================================
  # 5. Self-Contained Clang-Free `hey-compile --target` PE32+ Link & Poison `cc`
  # ============================================================================
  out_targets, _, rc_targets = run_cmd(clang_free_env, HEY_COMPILE, '--targets')
  listed_targets = out_targets.lines.map(&:strip)
  check('hey-compile --targets lists all 6 primary cross-compile targets',
        rc_targets == 0 && (required_targets - listed_targets).empty?, listed_targets.inspect)

  poison_marker = File.join(tmp, 'poison_cc_invoked')
  %w[cc gcc].each do |cc_name|
    wrapper = File.join(minimal_sys_bin, cc_name)
    File.write(wrapper, <<~SH)
      #!/bin/sh
      echo "#{cc_name} invoked: $@" >> "#{poison_marker}"
      exit 99
    SH
    File.chmod(0o755, wrapper)
  end

  stub_pipeline = File.join(tmp, 'stub-hey-selfc-pipeline')
  target_capture = File.join(tmp, 'captured_hey_target.txt')
  File.write(stub_pipeline, <<~SH)
    #!/bin/sh
    set -eu
    stage="$1"
    out="$3"
    printf '%s' "${HEY_TARGET:-}" > "#{target_capture}"
    if [ "$stage" = "verify-mir" ]; then
      cp "$2" "$out"
      exit 0
    fi
    if [ "$stage" = "compile-llvm" ] || [ "$stage" = "emit-llvm" ]; then
      cp "#{report['min_win_ll']}" "$out"
      exit 0
    fi
    if [ "$stage" = "check-source" ]; then
      printf '{"ok":true}\\n' > "$out"
      exit 0
    fi
    exit 2
  SH
  File.chmod(0o755, stub_pipeline)

  entry_src = File.join(tmp, 'hello_cross.hey')
  File.write(entry_src, "program\nend\n")

  check('lld-link available for clang-free Windows PE32+ executable link test', !LLD_LINK_BIN.nil?, 'lld-link not found')
  if LLC_BIN && LLD_LINK_BIN
    rt_shim_ll = File.join(tmp, 'win64_rt_shim.ll')
    rt_shim_obj = File.join(tmp, 'hey_runtime_win64.obj')
    File.write(rt_shim_ll, <<~LLVM)
      target datalayout = "e-m:w-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
      target triple = "x86_64-pc-windows-msvc"

      declare i32 @main(i32, ptr)

      define void @hey_runtime_init() {
        ret void
      }

      define void @hey_runtime_set_argv(i32 %argc, ptr %argv) {
        ret void
      }

      define i64 @hey_runtime_run_entry(ptr %thunk) {
        %rc = call i64 %thunk()
        ret i64 %rc
      }

      define void @hey_runtime_shutdown() {
        ret void
      }

      define i32 @mainCRTStartup() {
        %code = call i32 @main(i32 0, ptr null)
        ret i32 %code
      }
    LLVM
    _, err_rt, rc_rt = run_cmd(env, LLC_BIN, '-mtriple=x86_64-pc-windows-msvc', '-filetype=obj', '-O2', rt_shim_ll, '-o', rt_shim_obj)
    check('minimal Win64 COFF runtime object compiled via llc', rc_rt == 0 && File.exist?(rt_shim_obj), err_rt)

    pe_out = File.join(tmp, 'cross_app.exe')
    win_build_env = clang_free_env.merge(
      'HEY_PIPELINE_BIN' => stub_pipeline,
      'HEY_TARGET_RUNTIME_OBJECT' => rt_shim_obj,
      'HEY_TARGET_LLC' => LLC_BIN,
      'HEY_TARGET_LINKER' => LLD_LINK_BIN
    )
    _, err_build, rc_build = run_cmd(win_build_env, HEY_COMPILE, 'build', '--target', 'windows-x64', '--keep-ir', entry_src, '-o', pe_out)
    check('hey-compile build --target windows-x64 succeeds with ZERO clang/zig and poison cc on PATH',
          rc_build == 0 && File.exist?(pe_out) && !File.exist?(poison_marker),
          "rc=#{rc_build} err=#{err_build}")

    check('hey-compile forwards canonical HEY_TARGET=x86_64-pc-windows-msvc to pipeline',
          File.exist?(target_capture) && File.read(target_capture) == 'x86_64-pc-windows-msvc')
    check('hey-compile --keep-ir writes sidecar .ll for cross target', File.exist?("#{pe_out}.ll"))

    if File.exist?(pe_out)
      pe_bytes = File.binread(pe_out, 512)
      mz = pe_bytes.byteslice(0, 2)
      pe_off = pe_bytes.byteslice(0x3c, 4).unpack1('V')
      pe_sig = pe_bytes.byteslice(pe_off, 4)
      coff_machine = pe_bytes.byteslice(pe_off + 4, 2).unpack1('v')
      opt_magic = pe_bytes.byteslice(pe_off + 24, 2).unpack1('v')
      check('linked Windows output is a valid PE32+ AMD64 executable (MZ + PE\\0\\0 + 0x8664 + 0x020b)',
            mz == 'MZ'.b && pe_sig == "PE\x00\x00".b && coff_machine == 0x8664 && opt_magic == 0x020b,
            format('mz=%s pe=%s machine=0x%04x magic=0x%04x', mz.inspect, pe_sig.inspect, coff_machine.to_i, opt_magic.to_i))
    end

    receipt_file = "#{pe_out}.build-cache.json"
    check('cross build writes .build-cache.json with target_profile_identity = x86_64-pc-windows-msvc',
          File.exist?(receipt_file) && JSON.parse(File.read(receipt_file))['target_profile_identity'] == 'x86_64-pc-windows-msvc')
  end

  # Verify hey-phase --target forwarding
  phase_ll = File.join(tmp, 'phase_out.ll')
  _, err_ph, rc_ph = run_cmd(
    clang_free_env.merge('HEY_PIPELINE_BIN' => stub_pipeline),
    HEY_PHASE, 'llvm', '--target=linux-arm64', min_mir_path, '-o', phase_ll
  )
  check('hey-phase forwards --target=linux-arm64 via HEY_TARGET',
        rc_ph == 0 && %w[linux-arm64 aarch64-unknown-linux-gnu].include?(File.read(target_capture)), err_ph)

  # Negative fail-closed controls (Maintainer Ruling B3 exit code 2, never invoking poison host cc)
  _, err_bad_t, rc_bad_t = run_cmd(
    clang_free_env.merge('HEY_PIPELINE_BIN' => stub_pipeline),
    HEY_COMPILE, 'build', '--target', 'sparc64-unknown-linux', entry_src, '-o', File.join(tmp, 'bad1')
  )
  check('hey-compile rejects unknown target with exit 2', rc_bad_t == 2 && err_bad_t.include?('unsupported target'), "rc=#{rc_bad_t}")

  _, err_x32, rc_x32 = run_cmd(
    clang_free_env.merge('HEY_PIPELINE_BIN' => stub_pipeline),
    HEY_COMPILE, 'build', '--target', 'x86_64-linux-gnux32', entry_src, '-o', File.join(tmp, 'bad2')
  )
  check('hey-compile rejects 32-bit pointer ABI gnux32 with exit 2', rc_x32 == 2 && err_x32.include?('32-bit pointer'), "rc=#{rc_x32}")

  _, err_refuse_cc, rc_refuse_cc = run_cmd(
    clang_free_env.merge('HEY_PIPELINE_BIN' => stub_pipeline, 'HEY_TARGET_LLC' => LLC_BIN.to_s),
    HEY_COMPILE, 'build', '--target', 'linux-musl-x64', entry_src, '-o', File.join(tmp, 'bad_musl')
  )
  check('hey-compile refuses unconfigured host cc on cross target (exit 2, poison cc untouched)',
        rc_refuse_cc == 2 && err_refuse_cc.include?('refusing unconfigured host cc') && !File.exist?(poison_marker),
        "rc=#{rc_refuse_cc} err=#{err_refuse_cc}")

  # Verify linux-musl-arm64, ios-arm64, and tvos-arm64 explicit target classification & zig_target isolation
  stub_zig = File.join(tmp, 'stub-zig')
  zig_log = File.join(tmp, 'zig_invocations.log')
  File.write(stub_zig, <<~SH)
    #!/bin/sh
    printf '%s\\n' "$*" >> "#{zig_log}"
    exit 42
  SH
  File.chmod(0o755, stub_zig)

  [
    ['linux-musl-arm64', 'linux-musl-arm64', 'aarch64-unknown-linux-musl', 'aarch64-linux-musl'],
    ['aarch64-unknown-linux-musl', 'linux-musl-arm64', 'aarch64-unknown-linux-musl', 'aarch64-linux-musl'],
    ['aarch64-alpine-linux-musl', 'linux-musl-arm64', 'aarch64-alpine-linux-musl', 'aarch64-linux-musl'],
    ['arm64-unknown-linux-musl', 'linux-musl-arm64', 'arm64-unknown-linux-musl', 'aarch64-linux-musl'],
    ['ios-arm64', 'ios-arm64', 'arm64-apple-ios13.0', 'aarch64-ios'],
    ['arm64-apple-ios17.0', 'ios-arm64', 'arm64-apple-ios17.0', 'aarch64-ios'],
    ['arm64-apple-ios17.0-simulator', 'ios-arm64', 'arm64-apple-ios17.0-simulator', 'aarch64-ios-simulator'],
    ['tvos-arm64', 'tvos-arm64', 'arm64-apple-tvos13.0', 'aarch64-tvos'],
    ['arm64-apple-tvos17.0', 'tvos-arm64', 'arm64-apple-tvos17.0', 'aarch64-tvos'],
    ['arm64-apple-tvos17.0-simulator', 'tvos-arm64', 'arm64-apple-tvos17.0-simulator', 'aarch64-tvos-simulator']
  ].each do |spec_arg, expected_name, expected_triple, expected_zig_target|
    FileUtils.rm_f([target_capture, zig_log])
    _, err_cls, rc_cls = run_cmd(
      clang_free_env.merge('HEY_PIPELINE_BIN' => stub_pipeline),
      HEY_COMPILE, 'build', '--target', spec_arg, entry_src, '-o', File.join(tmp, "cls_#{expected_name}")
    )
    check(
      "hey-compile classifies #{spec_arg} as cross target #{expected_name} (#{expected_triple})",
      rc_cls == 2 &&
        File.exist?(target_capture) && File.read(target_capture) == expected_triple &&
        err_cls.include?("cross target '#{expected_name}' (#{expected_triple})") &&
        err_cls.include?("lib/hey/targets/#{expected_name}/hey_runtime.o"),
      "rc=#{rc_cls} captured=#{File.exist?(target_capture) ? File.read(target_capture) : 'nil'} err=#{err_cls}"
    )

    _, _err_zig, rc_zig = run_cmd(
      clang_free_env.merge('HEY_PIPELINE_BIN' => stub_pipeline, 'HEY_ZIG' => stub_zig),
      HEY_COMPILE, 'build', '--target', spec_arg, entry_src, '-o', File.join(tmp, "zig_#{expected_name}")
    )
    zig_args = File.exist?(zig_log) ? File.read(zig_log) : ''
    check(
      "hey-compile passes zig_target=#{expected_zig_target} (never darwin-arm64/glibc) for #{spec_arg}",
      rc_zig == 2 && zig_args.include?("-target #{expected_zig_target}"),
      "rc=#{rc_zig} zig_args=#{zig_args.inspect}"
    )
  end

  # Prove glibc lib/hey/targets/linux-arm64/hey_runtime.o never collides with linux-musl-arm64 discovery
  fake_sdk = File.join(tmp, 'fake-musl-collision-sdk')
  FileUtils.mkdir_p(File.join(fake_sdk, 'lib/hey/targets/linux-arm64'))
  FileUtils.mkdir_p(File.join(fake_sdk, 'stdlib'))
  FileUtils.mkdir_p(File.join(fake_sdk, 'build'))
  hey_driver_src = [File.join(ROOT, 'build/hey-driver'), File.join(BUILD_ROOT, 'build/hey-driver')].find { |p| File.executable?(p) }
  File.symlink(hey_driver_src, File.join(fake_sdk, 'build/hey-driver')) if hey_driver_src
  FileUtils.cp(File.join(ROOT, 'stdlib/Version.hey'), File.join(fake_sdk, 'stdlib/Version.hey'))
  File.write(File.join(fake_sdk, 'lib/hey/targets/linux-arm64/hey_runtime.o'), 'GLIBC_RT_SENTINEL')
  _, err_musl_rt, rc_musl_rt = run_cmd(
    clang_free_env.merge('HEY_ROOT' => fake_sdk, 'HEY_PIPELINE_BIN' => stub_pipeline),
    HEY_COMPILE, 'build', '--target', 'aarch64-unknown-linux-musl', entry_src, '-o', File.join(tmp, 'musl_no_collide')
  )
  check(
    'aarch64-unknown-linux-musl ignores glibc lib/hey/targets/linux-arm64/hey_runtime.o',
    rc_musl_rt == 2 && err_musl_rt.include?('lib/hey/targets/linux-musl-arm64/hey_runtime.o'),
    "rc=#{rc_musl_rt} err=#{err_musl_rt}"
  )
end

elapsed = Process.clock_gettime(Process::CLOCK_MONOTONIC) - t_start
puts format('Completed %d checks in %.3fs (%d failures)', $pass_count + $failures.size, elapsed, $failures.size)
exit($failures.empty? ? 0 : 1)
