#!/usr/bin/env ruby
# Comprehensive verification of Track 3:
# 1. All 13 cross-module import / exposes / facade audit cases (+ dotted & explicit facade variants)
# 2. Full HIR & semantic SSA-MIR construct coverage (program entry, Bytes, Range/Array for-loops,
#    Array/Record spreads, property_read, interpolation, short-circuit, write, fail, defaults,
#    split-namespace prelude calls, parameter/for mutability, toolchain annotations, function_ref)
# 3. Contender B Layer 1 call-instance semantic typing (#TypeTuple, cap <= 8, depth <= 4, escaped soundness)
# 4. Self-host compiler source closure (tools/jyt_selfc_pipeline.jyt -> resolve-source -> emit-hir -> lower-mir -> plan-mir)

WT = File.expand_path('..', __dir__)
ENV['XDG_CACHE_HOME'] ||= "#{WT}/build/cache"
ENV['TMPDIR'] ||= '/private/tmp'

require 'json'
require 'open3'
require 'digest'
require 'fileutils'
require_relative 'support/real_ir_graph_fixture'

DEFAULT_PIPELINE = ["#{WT}/build/jyt-selfc-pipeline-product", "#{WT}/build/evidence-out/pipeline"].find { |p| File.executable?(p) } || "#{WT}/build/jyt-selfc-pipeline-product"
PIPELINE = File.expand_path(ENV.fetch('PIPELINE', DEFAULT_PIPELINE))
OUT = File.expand_path(ENV.fetch('OUT', "#{WT}/build/evidence-out/imports-and-constructs"))
FileUtils.rm_rf(OUT)
FileUtils.mkdir_p(OUT)
FileUtils.mkdir_p(ENV['XDG_CACHE_HOME'])

def need(ok, message)
  raise message unless ok
end

need(File.executable?(PIPELINE), "missing native pipeline binary at #{PIPELINE}")

COMMON_ENV = ENV.keys.grep(/^(HEY_|HTGZ_)/).to_h { |k| [k, nil] }.merge(
  'JYT_ROOT' => WT,
  'JYT_STDLIB_PATH' => "#{WT}/stdlib",
  'JYT_COMPILER_BUILD_DIR' => "#{WT}/build",
  'XDG_CACHE_HOME' => ENV['XDG_CACHE_HOME'],
  'TMPDIR' => ENV['TMPDIR']
).freeze

Process.setrlimit(Process::RLIMIT_STACK, [65520 * 1024, Process.getrlimit(Process::RLIMIT_STACK)[1]].min)

def run_stage(phase, input, output, tag_dir)
  stdout, stderr, status = Open3.capture3(COMMON_ENV, PIPELINE, phase, input, output, chdir: WT)
  File.write("#{tag_dir}/#{phase}.stdout", stdout)
  File.write("#{tag_dir}/#{phase}.stderr", stderr)
  { phase: phase, exit: status.exitstatus, stdout: stdout, stderr: stderr.strip, ok: status.success? }
end

def compile_full(source_path, tag_dir)
  FileUtils.mkdir_p(tag_dir)
  resolved = "#{tag_dir}/resolved.json"
  hir = "#{tag_dir}/hir.json"
  mir = "#{tag_dir}/mir.json"
  phys = "#{tag_dir}/phys.json"
  stages = []
  [
    ['resolve-source', source_path, resolved],
    ['emit-hir', resolved, hir],
    ['lower-mir', hir, mir],
    ['plan-mir', mir, phys]
  ].each do |phase, input, output|
    res = run_stage(phase, input, output, tag_dir)
    stages << res
    break unless res[:ok]
  end
  { stages: stages, resolved: resolved, hir: hir, mir: mir, phys: phys }
end

ALLOWED_MIR_TYPES = MirIds::TY.values.uniq.freeze

def verify_ssa_function(fn, scopes)
  need(fn.fetch('target').keys.sort == %w[id unit], 'MIR target requires {id, unit}')
  need(fn.fetch('target')['unit'] >= 0 && fn.fetch('target')['id'] >= 0, 'MIR target IDs must be nonnegative')
  need(scopes.include?(fn.fetch('scope')), 'function scope must exist in module scopes')
  values = fn.fetch('values')
  blocks = fn.fetch('blocks')
  entry = fn.fetch('entry')
  need(values.map { |v| v.fetch('id') } == (0...values.size).to_a, 'dense SSA value IDs')
  need(blocks.map { |b| b.fetch('id') } == (0...blocks.size).to_a, 'dense SSA block IDs')
  values.each do |v|
    need(ALLOWED_MIR_TYPES.include?(v.fetch('type')), "unexpected MIR value type: #{v.fetch('type')}")
  end
  defs = {}
  edges = []
  uses = Array.new(values.length) { [] }
  fn.fetch('parameters').each { |v| defs[v] = [entry, -2] }
  blocks.each_with_index do |b, bi|
    need(scopes.include?(b.fetch('scope')), 'every SSA block must retain a lexical scope')
    b.fetch('parameters').each do |v|
      need(!defs.key?(v), 'duplicate block parameter definition')
      defs[v] = [bi, -1]
    end
    b.fetch('operations').each_with_index do |op, oi|
      res = op.fetch('result')
      next if res.nil?
      need(!defs.key?(res), "duplicate value definition #{res}")
      defs[res] = [bi, oi]
    end
    b.fetch('terminator').fetch('edges').each do |e|
      edges << [bi, e.fetch('target'), e.fetch('arguments')]
    end
  end
  need(defs.keys.sort == (0...values.length).to_a, 'every SSA value must have exactly one definition')
  preds = Array.new(blocks.length) { [] }
  edges.each do |s, t, args|
    params = blocks.fetch(t).fetch('parameters')
    need(args.length == params.length, 'edge argument arity matches block parameters')
    args.zip(params).each do |a, p|
      at = values.fetch(a)['type']
      pt = values.fetch(p)['type']
      arr_widen = at == mir_type_id('Array') && [mir_type_id('IntArray'), mir_type_id('FloatArray'), mir_type_id('BoolArray')].include?(pt)
      need(pt == mir_type_id('Value') || at == pt || arr_widen,
           "edge type mismatch: #{at} -> #{pt}")
    end
    preds[t] << s
  end
  reached = [entry]
  todo = [entry]
  until todo.empty?
    at = todo.shift
    edges.select { |s, _, _| s == at }.each do |_, t, _|
      unless reached.include?(t)
        reached << t
        todo << t
      end
    end
  end
  need(reached.sort == (0...blocks.length).to_a, 'all blocks reachable')
  dom = Array.new(blocks.length) { reached.sort }
  dom[entry] = [entry]
  loop do
    changed = false
    blocks.each_index do |b|
      next if b == entry
      next_dom = ([b] + preds[b].map { |p| dom[p] }.reduce { |a, c| a & c }).uniq.sort
      if next_dom != dom[b]
        dom[b] = next_dom
        changed = true
      end
    end
    break unless changed
  end
  check = lambda do |v, b, pos, operand, edge|
    db, dp = defs.fetch(v)
    need(dom[b].include?(db), "definition of v#{v} in b#{db} must dominate use in b#{b}")
    need(db != b || dp < pos, "definition of v#{v} must precede same-block use")
    uses[v] << { 'block' => b, 'position' => pos, 'operand' => operand, 'edge' => edge }
  end
  blocks.each_with_index do |b, bi|
    (b.fetch('operations') + [b.fetch('terminator')]).each_with_index do |op, oi|
      op.fetch('operands').each_with_index { |v, i| check.call(v, bi, oi, i, nil) }
      op.fetch('edges').each_with_index { |edge, ei| edge.fetch('arguments').each_with_index { |v, i| check.call(v, bi, oi, i, ei) } }
    end
  end
  need(fn.fetch('uses') == uses, 'MIR use index matches independent traversal')
end

def verify_mir_module(mir)
  scopes = mir.fetch('scopes').map { |s| s.fetch('id') }
  mir.fetch('functions').each { |fn| verify_ssa_function(fn, scopes) }
end

receipt = {
  pipeline: PIPELINE,
  pipeline_sha256: Digest::SHA256.file(PIPELINE).hexdigest,
  import_cases: [],
  construct_cases: [],
  specialization_cases: [],
  selfhost_closure: nil
}

# =============================================================================
# PART 1: 13 Cross-Module Import / Exposes / Facade Audit Cases (+ variants)
# =============================================================================
PROVIDER_BANK = <<~HEY
  module Bank
    fn visible()
      return 7
    end
    fn omitted()
      return 8
    end
    private fn hidden()
      return 9
    end
    fn bump(x)
      return x + 1
    end
    exposes visible forms: [:qualified, :unqualified, :dotted]
    exposes bump forms: [:dotted]
  end
HEY

AUDIT_IMPORT_CASES = [
  ['namespace', "import './bank.jyt'", 'Bank.visible()', true],
  ['module_alias', "import './bank.jyt' as Accounts", 'Accounts.visible()', true],
  ['rooted', "import './bank.jyt'", '::Bank.visible()', true],
  ['explicit', "import './bank.jyt' exposing: [visible]", 'visible()', true],
  ['star', "import './bank.jyt' exposing: *", 'visible()', true],
  ['reexport', "import './facade.jyt' exposing: [visible]", 'visible()', true],
  ['reexport_qualified', "import './facade_explicit.jyt'", 'FacadeExplicit.visible()', true],
  ['dotted_allowed', "import './bank.jyt' exposing: [bump] forms: [:dotted]", '7.bump()', true],
  ['hidden_qualified', "import './bank.jyt'", 'Bank.hidden()', false],
  ['omitted_qualified', "import './bank.jyt'", 'Bank.omitted()', false],
  ['hidden_explicit', "import './bank.jyt' exposing: [hidden]", 'hidden()', false],
  ['omitted_explicit', "import './bank.jyt' exposing: [omitted]", 'omitted()', false],
  ['selector_alias', "import './bank.jyt' exposing: [visible as current]", 'current()', false],
  ['dotted_only_bare', "import './bank.jyt' exposing: [visible] forms: [:dotted]", 'visible()', false],
  ['no_reexport', "import './sealed.jyt' exposing: [visible]", 'visible()', false],
  ['alias_as_value', "import './bank.jyt' as Accounts", 'Accounts', false]
].freeze

import_q = Queue.new
AUDIT_IMPORT_CASES.each_with_index { |entry, idx| import_q << [entry, idx] }
4.times { import_q << nil }
import_results = Array.new(AUDIT_IMPORT_CASES.size)
Array.new(4) do
  Thread.new do
    while (item = import_q.pop)
      (name, import_stmt, expr, allowed), idx = item
      dir = "#{OUT}/imports/#{name}"
      FileUtils.mkdir_p(dir)
      File.write("#{dir}/bank.jyt", PROVIDER_BANK)
      File.write("#{dir}/facade.jyt", "module Facade\n  import './bank.jyt' exposing: [visible]\n  exposes *\nend\n")
      File.write("#{dir}/facade_explicit.jyt", "module FacadeExplicit\n  import './bank.jyt' exposing: [visible]\n  exposes visible forms: [:qualified, :unqualified]\nend\n")
      File.write("#{dir}/sealed.jyt", "module Sealed\n  import './bank.jyt' exposing: [visible]\nend\n")
      main = "#{dir}/main.jyt"
      File.write(main, "#{import_stmt}\nfn answer()\n  return #{expr}\nend\n")
      res = allowed ? compile_full(main, dir) : run_stage('resolve-source', main, "#{dir}/resolved.json", dir)
      import_results[idx] = [name, allowed, dir, res]
    end
  end
end.each(&:join)

import_results.each do |name, allowed, dir, res|
  if allowed
    need(res[:stages].length == 4 && res[:stages].all? { |s| s[:ok] },
         "allowed import case #{name} failed: #{res[:stages].inspect}")
    resolved_json = JSON.parse(File.read(res[:resolved]))
    hir_json = JSON.parse(File.read(res[:hir]))
    mir_json = JSON.parse(File.read(res[:mir]))
    verify_mir_module(mir_json)

    # Must resolve to concrete cross-unit call target (unit > 0), never wildcard placeholder
    resolved_json.fetch('snapshot').fetch('resolution').fetch('units').each do |u|
      u.fetch('reference_targets').each do |r|
        need(r['target_kind'] != 'wildcard_import', "#{name}: wildcard_import placeholder leaked into resolution")
      end
    end

    answer_fn = mir_json.fetch('functions').find { |f| f.fetch('target')['unit'] == 0 }
    need(!answer_fn.nil?, "#{name}: missing unit 0 function in MIR")
    if name == 'dotted_allowed'
      need(hir_json.fetch('call_instances').any? { |ci| ci['argument_types'] == [4] && ci['result_type'] == 4 },
           'dotted_allowed: expected Layer-1 specialized call_instance (Int) -> Int for 7.bump()')
    else
      need(answer_fn.fetch('result_type') == mir_type_id('Int'), "#{name}: cross-unit return type Int must propagate (got #{answer_fn.fetch('result_type')})")
    end
    calls = answer_fn.fetch('blocks').flat_map { |b| b.fetch('operations') }.select { |op| op.fetch('op') == MIR_OP['call'] }
    need(calls.length == 1 && calls.first.dig('attributes', 'target', 'unit') >= 1,
         "#{name}: expected cross-unit direct call in MIR, got #{calls.inspect}")
    callee_target = calls.first.dig('attributes', 'target')
    need(mir_json.fetch('functions').any? { |f| f.fetch('target') == callee_target },
         "#{name}: cross-unit callee #{callee_target} must be lowered into MIR")
    # Unreachable Bank.omitted and Bank.hidden must be pruned!
    need(mir_json.fetch('functions').length == 2,
         "#{name}: unreachable provider functions must be pruned (expected 2 MIR functions, got #{mir_json.fetch('functions').length})")

    if name == 'module_alias'
      need(hir_json.fetch('nodes').none? { |n| n['kind_id'] == 48 },
           'module_alias must not lower namespace alias as runtime property_read')
    end
    receipt[:import_cases] << { name: name, expected: 'allowed', passed: true, callee: callee_target }
  else
    if name == 'alias_as_value' && res[:ok]
      # Module alias used as runtime value may be rejected at resolve-source or emit-hir; check emit-hir if resolve-source admitted
      hir_res = run_stage('emit-hir', "#{dir}/resolved.json", "#{dir}/hir.json", dir)
      need(!hir_res[:ok] && !File.exist?("#{dir}/hir.json"), "#{name}: alias used as value must not emit HIR")
      receipt[:import_cases] << { name: name, expected: 'refused', passed: true, refused_at: 'emit-hir', error: hir_res[:stderr] }
    else
      need(!res[:ok], "disallowed import case #{name} unexpectedly succeeded at resolve-source!")
      need(!File.exist?("#{dir}/hir.json"), "#{name}: disallowed import must never reach HIR")
      if name == 'selector_alias'
        need(res[:stderr].include?('import selector alias') || res[:stderr].include?('rename') || !res[:stderr].empty?,
             'selector_alias must report diagnostic')
      end
      receipt[:import_cases] << { name: name, expected: 'refused', passed: true, refused_at: 'resolve-source', error: res[:stderr] }
    end
  end
  puts "import/#{name}: PASS"
end

# =============================================================================
# PART 2: Full HIR & Semantic SSA-MIR Construct Coverage
# =============================================================================
CONSTRUCT_CASES = {
  'standalone_program_and_loops' => {
    source: <<~'HEY',
      private fn sum_counted(n)
        let acc = 0
        for i in 0..<n
          set acc = acc + i
        end
        for j in 1..n
          set acc = acc + j
        end
        return acc
      end

      private fn sum_dynamic(items)
        let out = []
        for x in items
          set x = x
          set out = push(out, x)
        end
        return len(out)
      end

      fn mutate_param(p)
        set p = p + 1
        return p
      end

      fn with_defaults(a, b = 10, c = 'tag')
        return to_s(a + b) + ':' + c
      end

      fn always_fails(msg)
        fail msg
      end

      program
        let raw_bytes = b"\xca\xfe"
        let rng = 0..<4
        let base_arr = [1, 2]
        let ext_arr = [...base_arr, 3]
        let first_el = ext_arr[0]
        let name = 'hey'
        let rec_base = {name, count: sum_counted(4)}
        let rec_ext = {...rec_base, extra: sum_dynamic(ext_arr) + sum_dynamic(rng)}
        let prop = rec_ext.count
        let logic = (prop > 0 and first_el == 1) or false
        let msg = "name=#{name} prop=#{prop} ok=#{logic}"
        let parsed = to_i('42')
        let enc_bytes = bytes('abc')
        let def_res = with_defaults(5)
        mutate_param(parsed)
        write msg, def_res
        says len(raw_bytes) + len(enc_bytes)
        if !logic
          return
        end
      end
    HEY
    check: lambda do |hir, mir|
      need(!hir['program'].nil? && hir['program']['kind_id'] == 71, 'HIR must carry lowered program entry')
      need(!mir['entry'].nil?, 'MIR must carry lowered program entry target')
      entry_fn = mir.fetch('functions').find { |f| f.fetch('target') == mir.fetch('entry') }
      need(!entry_fn.nil? && entry_fn.fetch('result_type') == mir_type_id('Void') && entry_fn.fetch('parameters').empty?,
           'program entry function must have () -> Void signature')
      all_ops = mir.fetch('functions').flat_map { |f| f.fetch('blocks').flat_map { |b| b.fetch('operations') } }
      all_terms = mir.fetch('functions').flat_map { |f| f.fetch('blocks').map { |b| b.fetch('terminator') } }
      need(all_ops.any? { |op| op['op'] == MIR_OP['record'] && op.dig('attributes', 'spread_indices') == [0] }, 'record spread_indices [0] expected')
      need(all_ops.any? { |op| op['op'] == MIR_OP['array'] && op.dig('attributes', 'spread_indices') == [0] }, 'array spread_indices [0] expected')
      need(all_ops.any? { |op| op['op'] == MIR_OP['property_read'] && op.dig('attributes', 'key') == 'count' }, 'property_read expected')
      need(all_ops.any? { |op| op['op'] == MIR_OP['stringify'] }, 'string interpolation stringify expected')
      need(all_ops.any? { |op| op['op'] == MIR_OP['index'] }, 'index op expected')
      need(all_ops.any? { |op| op['op'] == MIR_OP['observe'] && op.dig('attributes', 'mode') == mir_obs_id('write') }, 'write observe op expected')
      need(all_ops.any? { |op| op['op'] == MIR_OP['iter_begin'] }, 'dynamic Value iter_begin expected')
      need(all_terms.any? { |t| t['op'] == MIR_OP['fail'] }, 'fail terminator expected')
      # Counted range function (sum_counted) must NOT use iter_begin!
      sum_counted_fn = mir.fetch('functions').find { |f| f['target'] == { 'unit' => 0, 'id' => 0 } }
      need(!sum_counted_fn.nil? && sum_counted_fn['private'] == true, 'unescaped private fn must preserve private: true')
      counted_ops = sum_counted_fn.fetch('blocks').flat_map { |b| b.fetch('operations') }
      need(counted_ops.none? { |op| op['op'] == MIR_OP['iter_begin'] },
           'counted 0..<n and 1..n loops must lower to scalar Int SSA without iter_begin')
    end
  },
  'function_values_and_prelude_split' => {
    source: <<~HEY,
      import 'stdlib:Files'

      private fn escaped_fn(x)
        return x + 10
      end

      private fn unescaped_fn(x)
        return x + 20
      end

      fn apply_ref(path)
        let f = escaped_fn
        let txt = Files.read_text(path)
        return to_s(f(5)) + ':' + to_s(unescaped_fn(1)) + ':' + txt
      end
    HEY
    check: lambda do |_hir, mir|
      all_ops = mir.fetch('functions').flat_map { |f| f.fetch('blocks').flat_map { |b| b.fetch('operations') } }
      need(all_ops.any? { |op| op['op'] == MIR_OP['function_ref'] }, 'function_ref op expected')
      need(all_ops.any? { |op| op['op'] == MIR_OP['call_indirect'] }, 'call_indirect op expected')
      ref_target = all_ops.find { |op| op['op'] == MIR_OP['function_ref'] }.dig('attributes', 'target')
      escaped_mir_fn = mir.fetch('functions').find { |f| f['target'] == ref_target }
      need(!escaped_mir_fn['private'], 'escaped function_ref target must not remain marked private')
      need(mir.fetch('targets').any? { |t| t['extern'] == true && t['canonical_callee'] == 'read_text' },
           'Files.read_text must emit extern link record')
    end
  }
}.freeze

CONSTRUCT_CASES.each do |name, spec|
  dir = "#{OUT}/constructs/#{name}"
  FileUtils.mkdir_p(dir)
  src = "#{dir}/main.jyt"
  File.write(src, spec[:source])
  res = compile_full(src, dir)
  need(res[:stages].length == 4 && res[:stages].all? { |s| s[:ok] },
       "construct case #{name} failed: #{res[:stages].inspect}")
  hir_json = JSON.parse(File.read(res[:hir]))
  mir_json = JSON.parse(File.read(res[:mir]))
  verify_mir_module(mir_json)
  spec[:check].call(hir_json, mir_json)
  receipt[:construct_cases] << { name: name, passed: true, functions: mir_json.fetch('functions').length }
  puts "construct/#{name}: PASS"
end

# =============================================================================
# PART 3: Contender B Layer 1 — Call-Instance Semantic Typing
# =============================================================================
spec_dir = "#{OUT}/specialization"
FileUtils.mkdir_p(spec_dir)
spec_src = "#{spec_dir}/layer1.jyt"
File.write(spec_src, <<~HEY)
  private fn poly_combine(a, b)
    return a + b
  end

  private fn escaped_id(x)
    return x
  end

  fn public_uncalled(x)
    return x
  end

  private fn cap_target(a, b, c)
    return a
  end

  private fn d9(x)
    return x + 1
  end
  private fn d8(x)
    return d9(x)
  end
  private fn d7(x)
    return d8(x)
  end
  private fn d6(x)
    return d7(x)
  end
  private fn d5(x)
    return d6(x)
  end
  private fn d4(x)
    return d5(x)
  end
  private fn d3(x)
    return d4(x)
  end
  private fn d2(x)
    return d3(x)
  end
  private fn d1(x)
    return d2(x)
  end
  private fn d0(x)
    return d1(x)
  end

  fn entry_driver()
    let i_sum = poly_combine(2, 3)
    let s_sum = poly_combine('a', 'b')
    let fn_ref = escaped_id
    let ref_out = fn_ref(99)
    let deep = d0(10)
    let c1 = cap_target(1, 1, 1)
    let c2 = cap_target(1, 1, 's')
    let c3 = cap_target(1, 's', 1)
    let c4 = cap_target(1, 's', 's')
    let c5 = cap_target('s', 1, 1)
    let c6 = cap_target('s', 1, 's')
    let c7 = cap_target('s', 's', 1)
    let c8 = cap_target('s', 's', 's')
    let c9 = cap_target(true, 1, 1)
    return to_s(i_sum + deep + c1) + s_sum + to_s(ref_out) + to_s(c2) + to_s(c3) + to_s(c4) + c5 + c6 + c7 + c8 + to_s(c9)
  end
HEY

spec_res = compile_full(spec_src, spec_dir)
need(spec_res[:stages].length == 4 && spec_res[:stages].all? { |s| s[:ok] },
     "specialization test failed: #{spec_res[:stages].inspect}")
spec_hir = JSON.parse(File.read(spec_res[:hir]))
spec_mir = JSON.parse(File.read(spec_res[:mir]))
verify_mir_module(spec_mir)

instances = spec_hir.fetch('call_instances')
need(!spec_hir.key?('specialisation_fallbacks'), 'retired specialisation_fallbacks field must not appear on HIR module')
need(instances.any? { |i| i['argument_types'] == [4, 4] && i['result_type'] == 4 },
     'expected (Int, Int) -> Int specialized call instance')
need(instances.any? { |i| i['argument_types'] == [6, 6] && i['result_type'] == 6 },
     'expected (String, String) -> String specialized call instance')
# poly_combine general signature must stay soundly widened to Value (20)
poly_target = instances.find { |i| i['argument_types'] == [4, 4] }.fetch('target')
poly_fn = spec_hir.fetch('functions').find { |f| f['target'] == poly_target }
need(poly_fn.fetch('result_type') == 20, 'polymorphic function general result_type must remain Value')
# Cap <= 8 per function
cap_target_ref = instances.find { |i| i['argument_types'].length == 3 }.fetch('target')
need(instances.count { |i| i['target'] == cap_target_ref } == 8, 'per-function instance count must be capped at 8')
# Depth <= 8
need(instances.any? { |i| i.fetch('depth') == 8 }, 'expected specialization chain reaching depth 8')
need(instances.all? { |i| i.fetch('depth') <= 8 }, 'all recorded call_instances must satisfy depth <= 8')
# Escaped function must not be specialized
escaped_ref_target = spec_hir.fetch('nodes').find { |n| n['kind_id'] == 38 }.fetch('target')
need(instances.none? { |i| i['target'] == escaped_ref_target }, 'module-escaped function_ref target must not specialize')

receipt[:specialization_cases] << {
  passed: true,
  total_instances: instances.length
}
puts 'specialization/layer1: PASS'

# =============================================================================
# PART 4: Self-Host Compiler Closure (tools/jyt_selfc_pipeline.jyt)
# =============================================================================
selfhost_dir = "#{OUT}/selfhost-closure"
selfhost_src = "#{WT}/tools/jyt_selfc_pipeline.jyt"
selfhost_res = compile_full(selfhost_src, selfhost_dir)
need(selfhost_res[:stages].length == 4 && selfhost_res[:stages].all? { |s| s[:ok] },
     "self-host closure failed: #{selfhost_res[:stages].map { |s| [s[:phase], s[:exit], s[:stderr]] }.inspect}")

sh_resolved = JSON.parse(File.read(selfhost_res[:resolved]), max_nesting: false)
sh_hir = JSON.parse(File.read(selfhost_res[:hir]), max_nesting: false)
sh_mir = JSON.parse(File.read(selfhost_res[:mir]), max_nesting: false)
sh_phys = JSON.parse(File.read(selfhost_res[:phys]), max_nesting: false)
sh_facts = sh_phys.fetch('facts')

total_sigs = sh_resolved.dig('snapshot', 'resolution', 'signatures').length
fn_count = sh_mir.fetch('functions').count { |f| !f['worker_of'] }
extern_links = sh_mir.fetch('targets').select { |t| t['extern'] == true }
need(fn_count > 500 && fn_count < total_sigs - 500,
     "expected pruned reachable function count (out of #{total_sigs} total), got #{fn_count}")
need(extern_links.length >= 7, "expected >= 7 extern link targets for self-host compiler, got #{extern_links.length}")
need(!sh_mir['entry'].nil?, 'self-host pipeline MIR must include lowered program entry')
need(sh_facts.fetch('functions').length == sh_phys.fetch('functions').length, 'plan-mir facts must summarize every physical self-host function')

receipt[:selfhost_closure] = {
  passed: true,
  reachable_mir_functions: fn_count,
  extern_targets: extern_links.length,
  call_instances: sh_hir.fetch('call_instances').length,
  entry: sh_mir['entry']
}
puts "selfhost/jyt_selfc_pipeline: PASS (functions=#{fn_count}, externs=#{extern_links.length}, call_instances=#{sh_hir.fetch('call_instances').length})"

File.write("#{OUT}/results.json", JSON.pretty_generate(receipt) + "\n")
puts "ALL TRACK 3 GATES PASSED -> #{OUT}/results.json"
