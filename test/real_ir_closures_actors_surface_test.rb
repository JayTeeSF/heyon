#!/usr/bin/env ruby
# End-to-end 7-stage native verification suite for Closures/Callables, Actors/Workers/Jobs,
# Failure Isolation, Borrowed-View Escape Promotion, Surface Constructs & Region Fixtures:
#   resolve-source -> emit-hir -> lower-mir -> plan-mir -> own-mir -> verify-mir -> emit-llvm
#   -> clang -x ir -Werror -> native arm64 Mach-O execution with JYT_RC_ASSERT=1.

require 'json'
require 'open3'
require 'digest'
require 'fileutils'
require_relative 'support/llvm_intrinsic_abi'

ROOT = File.expand_path('..', __dir__)
ENV['XDG_CACHE_HOME'] ||= File.join(ROOT, 'build', 'cache')
ENV['TMPDIR'] = '/private/tmp'
ENV['JYT_ROOT'] = ROOT
ENV['JYT_STDLIB_PATH'] = File.join(ROOT, 'stdlib')
FileUtils.mkdir_p(ENV['XDG_CACHE_HOME'])

Process.setrlimit(Process::RLIMIT_STACK, [65520 * 1024, Process.getrlimit(Process::RLIMIT_STACK)[1]].min)

DRIVER = File.expand_path(
  ENV.fetch('LLVM_PIPELINE',
    ENV.fetch('VERIFY_PIPELINE',
      [
        File.join(ROOT, 'build', 'hey-selfc-pipeline-product'),
        File.join(ROOT, 'build', 'pipeline'),
        File.join(ROOT, 'build', 'evidence-out', 'pipeline')
      ].find { |p| File.exist?(p) } || File.join(ROOT, 'build', 'hey-selfc-pipeline-product')
    )
  )
)

OUT = File.expand_path(ENV.fetch('OUT', File.join(ROOT, 'build', 'evidence-out', "closures-actors-surface-#{Process.pid}")))
FileUtils.rm_rf(OUT)
FileUtils.mkdir_p(OUT)

def need(ok, message)
  raise message unless ok
end

need(File.executable?(DRIVER), "missing native pipeline binary at #{DRIVER}")

COMMON_ENV = ENV.keys.grep(/^(HEY_|HTGZ_)/).to_h { |k| [k, nil] }.merge(
  'JYT_ROOT' => ROOT,
  'JYT_STDLIB_PATH' => File.join(ROOT, 'stdlib'),
  'JYT_COMPILER_BUILD_DIR' => File.join(ROOT, 'build'),
  'XDG_CACHE_HOME' => ENV['XDG_CACHE_HOME'],
  'TMPDIR' => '/private/tmp'
).freeze

OPENSSL_CFLAGS = `#{File.join(ROOT, 'bin/subcmds/jayotee-openssl-flags')} cflags`.strip.split
OPENSSL_LIBS   = `#{File.join(ROOT, 'bin/subcmds/jayotee-openssl-flags')} libs`.strip.split

DEFAULT_RUNTIME_OBJ = File.exist?(File.join(ROOT, 'build', 'hey_runtime.o')) ? File.join(ROOT, 'build', 'hey_runtime.o') : File.join(ROOT, 'build', 'evidence-out', 'hey_runtime.o')
RUNTIME_OBJ = File.expand_path(ENV.fetch('RUNTIME_OBJ', DEFAULT_RUNTIME_OBJ))
unless File.exist?(RUNTIME_OBJ)
  FileUtils.mkdir_p(File.dirname(RUNTIME_OBJ))
  cmd = [
    'clang', '-std=c11', '-O2', '-g', '-fno-common', '-ffunction-sections', '-fdata-sections',
    '-DHEY_RUNTIME_TEST_HOOKS=1', "-I#{File.join(ROOT, 'runtime')}", *OPENSSL_CFLAGS,
    '-c', File.join(ROOT, 'runtime/jyt_runtime_bundle.c'), '-o', RUNTIME_OBJ
  ]
  out_c, err_c, st_c = Open3.capture3(*cmd)
  raise "failed to compile jyt_runtime_bundle.c: #{out_c}\n#{err_c}" unless st_c.success?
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
  Open3.capture3(COMMON_ENV, DRIVER, phase, input_path, output_path, chdir: ROOT)
end

def compile_8_stages_to_macho(name, hey_path)
  dir = File.join(OUT, name)
  FileUtils.mkdir_p(dir)
  adm = File.join(dir, "#{name}.admitted.json")
  hir = File.join(dir, "#{name}.hir.json")
  mir = File.join(dir, "#{name}.mir.json")
  phy = File.join(dir, "#{name}.phys.json")
  own = File.join(dir, "#{name}.own.json")
  ver = File.join(dir, "#{name}.verified.json")
  ll  = File.join(dir, "#{name}.ll")
  obj = File.join(dir, "#{name}.o")
  bin = File.join(dir, "#{name}.bin")

  [
    ['resolve-source', hey_path, adm],
    ['emit-hir',       adm,      hir],
    ['lower-mir',      hir,      mir],
    ['plan-mir',       mir,      phy],
    ['own-mir',        phy,      own],
    ['verify-mir',     own,      ver],
    ['emit-llvm',      ver,      ll]
  ].each do |phase, inp, outp|
    out_s, err_s, st_s = run_phase(phase, inp, outp)
    need(st_s.success?, "#{name} failed at #{phase}:\nstdout: #{out_s}\nstderr: #{err_s}")
  end

  out_c, err_c, st_c = Open3.capture3('clang', '-x', 'ir', '-Werror', '-Wno-override-module', '-O1', '-c', ll, '-o', obj)
  need(st_c.success?, "clang -x ir -Werror failed for #{name}:\n#{out_c}\n#{err_c}")

  dead_strip_flag = RUBY_PLATFORM.include?('darwin') ? '-Wl,-dead_strip' : '-Wl,--gc-sections'
  out_l, err_l, st_l = Open3.capture3('clang', obj, RUNTIME_OBJ, *EXTRA_RUNTIME_OBJS, dead_strip_flag, *OPENSSL_LIBS, '-lm', '-lpthread', '-o', bin)
  need(st_l.success?, "link failed for #{name}:\n#{out_l}\n#{err_l}")

  {
    bin: bin,
    ll: ll,
    facts_path: phy,
    own_path: own,
    ver_path: ver
  }
end

def run_native(bin, *args, extra_env: {})
  env = COMMON_ENV.merge('JYT_RC_ASSERT' => '1').merge(extra_env)
  Open3.capture3(env, bin, *args, chdir: ROOT)
end

rows = []

def record_case(rows, name)
  t0 = Process.clock_gettime(Process::CLOCK_MONOTONIC)
  row = { name: name, passed: false }
  begin
    yield row
    row[:passed] = true
    row[:elapsed_s] = (Process.clock_gettime(Process::CLOCK_MONOTONIC) - t0).round(3)
    puts "PASS #{name} (#{row[:elapsed_s]}s)"
  rescue => e
    row[:elapsed_s] = (Process.clock_gettime(Process::CLOCK_MONOTONIC) - t0).round(3)
    row[:error] = e.message
    puts "FAIL #{name} (#{row[:elapsed_s]}s):\n#{e.message}\n"
  end
  $stdout.flush
  rows << row
end

# =============================================================================
# 1. Closures, Callables, Worker References, Reflection & Escape Promotion
# =============================================================================
record_case(rows, 'closures_callables_reflection_and_escape') do |row|
  mod_dir = File.join(OUT, 'closures_src')
  FileUtils.mkdir_p(mod_dir)
  File.write(File.join(mod_dir, 'closure_mod.jyt'), <<~'HEY')
    module ClosureMod
      fn scale_add(factor, base, x)
        return factor * x + base
      end
      exposes scale_add forms: [:qualified, :unqualified]
    end
  HEY

  main_hey = File.join(mod_dir, 'main.jyt')
  File.write(main_hey, <<~'HEY')
    import 'stdlib:Reflection'
    import './closure_mod.jyt'

    private fn secret_offset(bias, x)
      return x + bias
    end

    fn tag_string(prefix, suffix)
      return prefix + ':' + suffix
    end

    fn keep_identity(v)
      return v
    end

    worker TripleWorker(n)
      return n * 3
    end

    fn make_escaped_slice_closure(seed)
      let big = 'prefix-0123456789-escaped-borrowed-slice-' + to_s(seed)
      let view = slice(big, 7, 26)
      return bind(tag_string, view)
    end

    fn make_escaped_field_closure(seed)
      let holder = {label: 'field-borrowed-payload-value-' + to_s(seed), count: seed}
      return bind(tag_string, holder.label)
    end

    fn call_indirect_with_borrowed_slice(f, seed)
      let big = ' indirect-borrowed-slice-payload-' + to_s(seed)
      return f(slice(big, 1, 24))
    end

    program
      # Direct & private & cross-module function values + Reflection
      let f_priv = secret_offset
      let f_mod = ClosureMod.scale_add
      says Reflection.arity(f_priv)
      says Reflection.function_name(f_priv)
      says Reflection.arity(f_mod)
      let src_info = Reflection.source(f_mod)
      says type(src_info) == 'string' and len(src_info) > 0

      # Single & chained bind(...) closures + indirect calls via bindings, arrays, objects & expressions
      let plus10 = bind(f_priv, 10)
      let lin = bind(bind(f_mod, 3), 5)
      let ops = [plus10, lin]
      let pipeline = {transform: lin, fallback: bind(secret_offset, 1)}
      says plus10(32)
      says ops[0](7)
      says ops[1](10)
      says pipeline.transform(20)
      says bind(secret_offset, 99)(1)

      # Worker value invoked as first-class callable
      let w_local = TripleWorker
      says w_local(14)

      # Borrowed-view escape safety (JYT_STR_BORROWED > 12 bytes & borrowed Object field)
      let esc1 = make_escaped_slice_closure(77)
      let esc2 = make_escaped_field_closure(88)
      says esc1('tail')
      says esc2('done')
      let kept = call_indirect_with_borrowed_slice(keep_identity, 99)
      says kept
    end
  HEY

  built = compile_8_stages_to_macho('closures_main', main_hey)
  out, err, st = run_native(built[:bin])
  need(st.success?, "closures_main failed (#{st.exitstatus}):\n#{out}\n#{err}")
  expected_lines = [
    '2',
    'secret_offset',
    '3',
    'true',
    '42',
    '17',
    '35',
    '65',
    '100',
    '42',
    '0123456789-escaped-borrowe:tail',
    'field-borrowed-payload-value-88:done',
    'indirect-borrowed-slice-'
  ]
  need(out.lines.map(&:chomp) == expected_lines, "closures_main output mismatch:\ngot: #{out.lines.map(&:chomp).inspect}\nexpected: #{expected_lines.inspect}")
  row[:ll_sha256] = Digest::SHA256.file(built[:ll]).hexdigest
end

record_case(rows, 'closures_fixtures_record_and_alias') do |_row|
  b1 = compile_8_stages_to_macho('record_holds_function', File.join(ROOT, 'test/fixtures/fnref_field/record_holds_function.jyt'))
  o1, e1, s1 = run_native(b1[:bin])
  need(s1.success? && o1 == "1\n", "record_holds_function failed: #{o1} #{e1}")

  b2 = compile_8_stages_to_macho('callable_alias', File.join(ROOT, 'test/fixtures/statement_effects/callable_alias.jyt'))
  o2, e2, s2 = run_native(b2[:bin])
  exp2 = File.read(File.join(ROOT, 'test/fixtures/statement_effects/callable_alias.expected'))
  need(s2.success? && o2 == exp2, "callable_alias mismatch: got #{o2.inspect}, expected #{exp2.inspect} (#{e2})")
end

record_case(rows, 'specs_950_955_callable_product_lanes_and_negative_bounds') do |_row|
  positive_specs = {
    '950_callable_local_shadowing'    => "integer\n41\nactor\nAda\n",
    '950_callable_values_and_dispatch' => "callable\n42\n20\n42\n42\n",
    '951_callable_actor_transport'    => "42\nactor_definition\n42\n",
    '952_bound_callable_closure'      => "callable\n42\n42\n",
    '955_callable_jobs_payload'       => "42\n"
  }
  positive_specs.each do |stem, exp_out|
    b = compile_8_stages_to_macho("spec_#{stem}", File.join(ROOT, 'specs/language', "#{stem}.jyt"))
    o, e, s = run_native(b[:bin])
    need(s.success? && o == exp_out, "#{stem} mismatch (exit=#{s.exitstatus}): got #{o.inspect}, expected #{exp_out.inspect} (#{e})")
  end

  negative_specs = {
    '953_callable_arity_negative' => 'expects 1 arguments',
    '954_callable_bind_negative'  => 'cannot bind an argument to a zero-arity callable'
  }
  negative_specs.each do |stem, exp_err|
    b = compile_8_stages_to_macho("spec_#{stem}", File.join(ROOT, 'specs/language', "#{stem}.jyt"))
    o, e, s = run_native(b[:bin])
    need([1, 70].include?(s.exitstatus), "#{stem} expected exit 1, got #{s.exitstatus} (out=#{o.inspect}, err=#{e.inspect})")
    need(e.include?(exp_err), "#{stem} expected stderr #{exp_err.inspect}, got #{e.inspect}")
  end
end

record_case(rows, 'specs_956_958_async_readiness_reactor_cancel_timeout') do |_row|
  reactor_specs = {
    '956_async_readiness_reactor'      => "ready\n1\nfalse\n",
    '957_async_readiness_cancellation' => "cancelled\n",
    '958_async_readiness_timeout'      => "timeout\n0\ntrue\n"
  }
  reactor_specs.each do |stem, exp_out|
    b = compile_8_stages_to_macho("spec_#{stem}", File.join(ROOT, 'specs/language', "#{stem}.jyt"))
    o, e, s = run_native(b[:bin])
    need(s.success? && o == exp_out, "#{stem} mismatch (exit=#{s.exitstatus}): got #{o.inspect}, expected #{exp_out.inspect} (#{e})")
  end
end

# =============================================================================
# 2. Actors, Supervision, Failure Isolation & Borrowed-View Publication
# =============================================================================
ACTOR_CONTAINMENT_FIXTURES = %w[
  fail_ends_actor
  sibling_survives
  main_error_exits
  supervisor_restarts
  supervisor_limit
  link_propagates
  actor_param_persists_across_messages
  actor_param_failure_cleanup
  failed_turns_release
].freeze

ACTOR_CONTAINMENT_FIXTURES.each do |fname|
  record_case(rows, "actor_containment_#{fname}") do |_row|
    hey_path = File.join(ROOT, 'test/fixtures/actors/containment', "#{fname}.jyt")
    exp_path = File.join(ROOT, 'test/fixtures/actors/containment', "#{fname}.expected")
    built = compile_8_stages_to_macho("containment_#{fname}", hey_path)
    out, err, st = run_native(built[:bin])
    expected = File.read(exp_path)
    if fname == 'main_error_exits'
      need([1, 70].include?(st.exitstatus), "#{fname} exited #{st.exitstatus} (expected 1): #{out}\n#{err}")
    else
      need(st.exitstatus == 0, "#{fname} exited #{st.exitstatus} (expected 0): #{out}\n#{err}")
    end
    need(out == expected, "#{fname} output mismatch:\ngot:\n#{out}\nexpected:\n#{expected}")
  end
end

record_case(rows, 'actor_fixtures_churn_boxleak_call_await_isolation') do |_row|
  # supervisor_metadata
  b_sup = compile_8_stages_to_macho('supervisor_metadata', File.join(ROOT, 'test/fixtures/statement_effects/supervisor_metadata.jyt'))
  o_sup, e_sup, s_sup = run_native(b_sup[:bin])
  exp_sup = File.read(File.join(ROOT, 'test/fixtures/statement_effects/supervisor_metadata.expected'))
  need(s_sup.success? && o_sup == exp_sup, "supervisor_metadata failed: #{o_sup.inspect} vs #{exp_sup.inspect} (#{e_sup})")

  # actor_local_call (Actor.call & Actor.reply)
  b_call = compile_8_stages_to_macho('actor_local_call', File.join(ROOT, 'test/fixtures/compiler/actor_local_call.jyt'))
  o_call, e_call, s_call = run_native(b_call[:bin])
  need(s_call.success? && o_call.lines.map(&:chomp) == %w[2 5 actor_call_from_actor actor_unavailable],
       "actor_local_call failed: #{o_call.inspect} (#{e_call})")

  # await timeout + actor_await_state (await flushes state & ends turn; io_completion resumes)
  b_to = compile_8_stages_to_macho('await_timeout', File.join(ROOT, 'test/fixtures/compiler/admitted_hir_boundary/await/timeout.jyt'))
  o_to, e_to, s_to = run_native(b_to[:bin])
  need(s_to.success? && o_to == "tick\n", "await_timeout failed: #{o_to.inspect} (#{e_to})")

  b_aw = compile_8_stages_to_macho('actor_await_state', File.join(ROOT, 'test/fixtures/compiler/actor_await_state.jyt'))
  o_aw, e_aw, s_aw = run_native(b_aw[:bin])
  need(s_aw.success? && o_aw == "tick1 after 1\ntick2 after 2\n",
       "actor_await_state failed: #{o_aw.inspect} (#{e_aw})")

  # io/await_actor (pipe readiness reactor completion)
  b_io = compile_8_stages_to_macho('io_await_actor', File.join(ROOT, 'test/fixtures/io/await_actor.jyt'))
  o_io, e_io, s_io = run_native(b_io[:bin])
  need(s_io.success? && o_io == "true\ntrue\ntrue\n",
       "io/await_actor failed: #{o_io.inspect} (#{e_io})")

  # actor_churn & actor_box_leak with JYT_RC_ASSERT=1
  b_ch = compile_8_stages_to_macho('actor_churn', File.join(ROOT, 'test/fixtures/actors/actor_churn.jyt'))
  o_ch, e_ch, s_ch = run_native(b_ch[:bin], '200')
  ch_lines = o_ch.lines.map(&:chomp)
  need(s_ch.success? && ch_lines[0] == 'spawned=200' && ch_lines[1] =~ /\Aseen=\d+\z/, "actor_churn failed: #{o_ch.inspect} (#{e_ch})")

  b_bl = compile_8_stages_to_macho('actor_box_leak', File.join(ROOT, 'test/fixtures/actor_box_leak/actor_box_leak.jyt'))
  o_bl, e_bl, s_bl = run_native(b_bl[:bin], '40')
  need(s_bl.success? && o_bl == "collected 160\ndone\n", "actor_box_leak failed: #{o_bl.inspect} (#{e_bl})")

  # value_semantics_guard_boundaries
  b_vs = compile_8_stages_to_macho('value_semantics_guard', File.join(ROOT, 'test/fixtures/compiler/value_semantics_guard_boundaries.jyt'))
  o_vs, e_vs, s_vs = run_native(b_vs[:bin])
  need(s_vs.success? && !o_vs.lines.any? { |l| l.chomp == 'false' },
       "value_semantics_guard_boundaries failed:\n#{o_vs}\n#{e_vs}")
end

record_case(rows, 'actors_surface_first_class_named_and_borrowed_views') do |_row|
  act_hey = File.join(OUT, 'actors_surface.jyt')
  File.write(act_hey, <<~'HEY')
    import 'stdlib:Actor'
    import 'stdlib:Text'

    actor OneShot(sink, greeting)
      receive _go
      send sink, 'oneshot:' + greeting
      exit
    end

    actor PreInitNoState(sink)
      receive msg
      let tag = 'turn-prefix'
      send sink, tag + ':' + msg
      exit
    end

    actor AccActor(seed)
      state total = seed
      receive req
      if has?(req, 'reply_id')
        let src = 'actor-reply-borrowed-slice-' + to_s(total)
        _ = Actor.reply(req.reply_id, slice(src, 6, len(src) - 6) + ':' + req.body.note)
      elsif has?(req, 'sink')
        let src = 'actor-reply-borrowed-slice-' + to_s(total)
        send req.sink, slice(src, 6, len(src) - 6) + ':' + req.note
      else
        if req.kind == 'add'
          set total += req.delta
        elsif req.kind == 'sub'
          set total -= req.delta
        elsif req.kind == 'mul'
          set total *= req.delta
        elsif req.kind == 'mod'
          set total %= req.delta
        elsif req.kind == 'quit'
          exit
        end
      end
    end

    actor ZeroAccActor
      state total = 20
      receive req
      if has?(req, 'reply_id')
        let src = 'actor-reply-borrowed-slice-' + to_s(total)
        _ = Actor.reply(req.reply_id, slice(src, 6, len(src) - 6) + ':' + req.body.note)
      elsif has?(req, 'sink')
        let src = 'actor-reply-borrowed-slice-' + to_s(total)
        send req.sink, slice(src, 6, len(src) - 6) + ':' + req.note
      else
        if req.kind == 'add'
          set total += req.delta
        elsif req.kind == 'quit'
          exit
        end
      end
    end

    actor NamedEcho
      receive req
      if type(req) == 'object' and has?(req, 'reply_id')
        _ = Actor.reply(req.reply_id, 'named:' + req.body)
      elsif type(req) == 'object' and has?(req, 'sink')
        send req.sink, 'named:' + req.body
      end
    end

    actor SinkCollector
      state items = []
      receive msg
      if type(msg) == 'object' and has?(msg, 'reply_id')
        _ = Actor.reply(msg.reply_id, Text.join(items, '|'))
        exit
      else
        set items = push(items, msg)
      end
    end

    fn send_borrowed_views(acc, sink)
      let raw = '0123456789-borrowed-actor-message-payload'
      let holder = {text: 'holder-borrowed-field-for-actor-call'}
      send sink, slice(raw, 11, 22)
      let res = Actor.call(acc, {kind: 'ask', note: holder.text}, 2000)
      return res.value
    end

    program
      let sink = spawn SinkCollector

      # One-shot actor with borrowed slice spawn arg
      let spawn_raw = 'xxx-borrowed-spawn-greeting-value-zzz'
      let os = spawn OneShot(sink, slice(spawn_raw, 4, 23))
      send os, 'go'
      join os

      # Pre-receive statements with 0 state slots
      let pi = spawn PreInitNoState(sink)
      send pi, 'ok'
      join pi

      # First-class actor_definition value for spawn & supervise + parameterized spawn/supervise + mailbox ceiling + compound state updates (+=/-=/*=/%=)
      let def_val = ZeroAccActor
      says type(def_val)
      let a1 = spawn AccActor(10, mailbox: 8)
      let a2 = spawn def_val
      let sup_dyn = supervise def_val max 2
      let sup_param = supervise AccActor(5) max 2

      let p1 = pid(a1)
      let looked = actor_by_pid(p1)
      _ = send_pid(p1, {kind: 'add', delta: 7})
      send looked, {kind: 'sub', delta: 2}
      send looked, {kind: 'mul', delta: 3}
      send looked, {kind: 'mod', delta: 23}
      send a2, {kind: 'add', delta: 22}
      send sup_dyn, {kind: 'add', delta: 4}
      send sup_param, {kind: 'add', delta: 4}

      says type(sup_dyn)
      says len(actors()) >= 5

      let r1 = send_borrowed_views(a1, sink)
      let r2 = Actor.call(a2, {kind: 'ask', note: 'two'}, 2000)
      says r1
      says r2.value

      let sup_sink = spawn SinkCollector
      send sup_dyn, {sink: sup_sink, note: 'sup-dyn'}
      sleep 20
      send sup_param, {sink: sup_sink, note: 'sup'}
      sleep 20

      # monitor_to delivers down notification to an actor mailbox
      let mon_watcher = spawn SinkCollector
      _ = monitor_to(a1, mon_watcher)
      send a1, {kind: 'quit'}
      join a1
      sleep 20

      # spawn_named & supervise_named
      let sn = spawn_named('NamedEcho')
      let svn = supervise_named('NamedEcho', 2)
      let rn1 = Actor.call(sn, 'alpha', 2000)
      says rn1.value
      send svn, {sink: sup_sink, body: 'beta'}
      sleep 20

      let sup_collected = Actor.call(sup_sink, 'dump', 2000)
      says sup_collected.value

      let collected = Actor.call(sink, 'dump', 2000)
      says collected.value

      stop a2
      stop sup_dyn
      stop sup_param
      stop mon_watcher
      stop sn
      stop svn
    end
  HEY

  built = compile_8_stages_to_macho('actors_surface', act_hey)
  out, err, st = run_native(built[:bin])
  need(st.success?, "actors_surface failed (#{st.exitstatus}):\n#{out}\n#{err}")
  expected_lines = [
    'actor_definition',
    'actor',
    'true',
    'reply-borrowed-slice-22:holder-borrowed-field-for-actor-call',
    'reply-borrowed-slice-42:two',
    'named:alpha',
    'reply-borrowed-slice-24:sup-dyn|reply-borrowed-slice-9:sup|named:beta',
    'oneshot:borrowed-spawn-greeting|turn-prefix:ok|borrowed-actor-message'
  ]
  need(out.lines.map(&:chomp) == expected_lines,
       "actors_surface output mismatch:\ngot: #{out.lines.map(&:chomp).inspect}\nexpected: #{expected_lines.inspect}")
end

# =============================================================================
# 3. Workers, Jobs, Failure Isolation & Root `let` Global Slots
# =============================================================================
record_case(rows, 'workers_jobs_fixtures_retries_and_remote_contract') do |_row|
  b1 = compile_8_stages_to_macho('job_attempt_retries', File.join(ROOT, 'test/fixtures/actors/containment/job_attempt_retries.jyt'))
  o1, e1, s1 = run_native(b1[:bin])
  exp1 = File.read(File.join(ROOT, 'test/fixtures/actors/containment/job_attempt_retries.expected'))
  need(s1.success? && o1 == exp1, "job_attempt_retries failed: #{o1.inspect} vs #{exp1.inspect} (#{e1})")

  b2 = compile_8_stages_to_macho('distributed_jobs_contract', File.join(ROOT, 'test/fixtures/distributed_jobs/contract.jyt'))
  o2, e2, s2 = run_native(b2[:bin])
  need(s2.success?, "distributed_jobs/contract.jyt failed (#{s2.exitstatus}):\n#{o2}\n#{e2}")

  b3 = compile_8_stages_to_macho('job_decl_fixture', File.join(ROOT, 'test/fixtures/compiler/runtime_constructor_calls/job_decl.jyt'))
  o3, e3, s3 = run_native(b3[:bin])
  need(s3.success? && o3 == "0\n", "job_decl.jyt failed: #{o3.inspect} (#{e3})")
end

record_case(rows, 'workers_jobs_globals_partitions_and_borrowed_views') do |_row|
  wj_hey = File.join(OUT, 'workers_jobs_globals.jyt')
  File.write(wj_hey, <<~'HEY')
    import 'stdlib:Actor'
    import 'stdlib:Jobs'

    let GLOBAL_PREFIX = 'gslot-prefix-' + to_s(77)

    fn read_global_in_fn(x)
      return GLOBAL_PREFIX + ':' + x
    end

    fn pick_partition(payload)
      if type(payload) == 'object' and has?(payload, 'key')
        return payload.key
      end
      return 'p0'
    end

    worker TaggedWorker(msg)
      if msg == 'boom'
        fail 'worker-boom-isolated'
      end
      return GLOBAL_PREFIX + '|' + msg
    end

    worker PartWorker(msg)
      return msg.key + '=' + to_s(msg.val)
    end

    actor GlobalReaderActor
      receive req
      _ = Actor.reply(req.reply_id, GLOBAL_PREFIX + '/' + req.body)
      exit
    end

    job TopTaggedJob
      worker TaggedWorker
      count: 2
      capacity: 16
      result_capacity: 16
    end

    program
      # Root let global slot read from fn, actor, and worker!
      says read_global_in_fn('fn')
      let ga = spawn GlobalReaderActor
      let gr = Actor.call(ga, 'act', 2000)
      says gr.value
      join ga

      # Raw workers(...) pool + borrowed-view enqueue + worker failure isolation
      let pool = workers(TaggedWorker, count: 2, capacity: 8)
      let raw_s = 'zzz-borrowed-worker-slice-payload-999'
      let ok_enq = pool.enqueue(slice(raw_s, 4, 21))
      _ = pool.enqueue('boom')
      let ok_enq2 = pool.enqueue('after-boom')
      says ok_enq
      says ok_enq2
      let waits = 0
      let pst = pool.status()
      while pst.completed < 3 and waits < 400
        sleep 5
        set pst = pool.status()
        set waits = waits + 1
      end
      says pst.completed == 3
      says pst.enqueued == 3
      _ = pool.stop()

      # Top-level job declaration + borrowed-view enqueue
      let jraw = 'aaa-borrowed-job-slice-payload-bbb'
      let rec1 = TopTaggedJob.enqueue(slice(jraw, 4, 26))
      let res1 = Jobs.result(TopTaggedJob, rec1, 2000)
      says res1.status
      says res1.value

      # Local job declaration with retries + dead_letters
      job LocalFailJob
        worker TaggedWorker
        count: 1
        capacity: 8
        retries: 1
        backoff_ms: 1
        dead_letter_capacity: 4
        result_capacity: 8
      end
      let bad_rec = LocalFailJob.enqueue('boom')
      let bad_res = Jobs.result(LocalFailJob, bad_rec, 2000)
      says bad_res.status
      says bad_res.attempts
      says len(Jobs.dead_letters(LocalFailJob)) == 1
      _ = LocalFailJob.stop()

      # Partitioned Jobs.define with partition_by callable + test clock controls
      let pjob = Jobs.define('PartJob', PartWorker, partition_by: pick_partition, partitions: 2, capacity: 8, result_capacity: 8, idempotency_capacity: 8)
      let prec = pjob.enqueue({key: 'acct-1', val: 42})
      let pres = Jobs.result(pjob, prec, 2000)
      says pres.value
      _ = Jobs.cancel(pjob, prec)
      _ = pjob.stop()
      _ = TopTaggedJob.stop()
      says Jobs.test_clock_set(1000)
      says Jobs.test_clock_advance(50)
    end
  HEY

  built = compile_8_stages_to_macho('workers_jobs_globals', wj_hey)
  out, err, st = run_native(built[:bin])
  need(st.success?, "workers_jobs_globals failed (#{st.exitstatus}):\n#{out}\n#{err}")
  expected_exact = [
    'gslot-prefix-77:fn',
    'gslot-prefix-77/act',
    'true',
    'true',
    'true',
    'true',
    'completed',
    'gslot-prefix-77|borrowed-job-slice-payload',
    'failed',
    '2',
    'true',
    'acct-1=42',
    '1000',
    '1050'
  ]
  need(out.lines.map(&:chomp) == expected_exact,
       "workers_jobs_globals mismatch:\ngot: #{out.lines.map(&:chomp).inspect}\nexpected: #{expected_exact.inspect}")
end

# =============================================================================
# 4. Surface Constructs & Region Fixtures
# =============================================================================
record_case(rows, 'surface_interpolation_compound_until_discard_io_implicit_ret') do |_row|
  b_imp = compile_8_stages_to_macho('implicit_function_return', File.join(ROOT, 'test/fixtures/compiler/implicit_function_return.jyt'))
  o_imp, e_imp, s_imp = run_native(b_imp[:bin])
  need(s_imp.success? && o_imp == "nil\n", "implicit_function_return failed: #{o_imp.inspect} (#{e_imp})")

  log_path = File.join(OUT, 'surface_log_out.txt')
  write_path = File.join(OUT, 'surface_write_out.txt')
  surf_hey = File.join(OUT, 'surface_constructs.jyt')
  File.write(surf_hey, <<~HEY)
    import 'stdlib:Files'

    fn touch_and_return(v)
      return v + 10
    end

    fn implicit_nil_after_work(s)
      let copy = 'work:' + s
      if len(copy) == 0
        return
      end
    end

    fn sum_bounded_region_records()
      let acc = 0
      let i = 0
      while i < 25
        let s = 'item-' + to_s(i)
        set acc = acc + len(s)
        set i = i + 1
      end
      return acc
    end

    program
      # String interpolation & to_s alias safety with JYT_RC_ASSERT=1
      let owned_name = 'antigravity-long-dynamic-string'
      let long_src = '0123456789-interpolated-borrowed-slice-end'
      let arr = [1, 2]
      let obj = {k: 'v'}
      let msg = "name=\#{owned_name}|alias=\#{to_s(owned_name)}|n=\#{40 + 2}|ok=\#{true}|arr=\#{arr}|obj=\#{obj}|sl=\#{slice(long_src, 11, 27)}"
      says msg
      says owned_name

      # Local rebind + until loop + for range loop + discard (_ = expr) + bounded loop region placement
      let acc = 10
      set acc = acc + 5
      set acc = acc - 3
      set acc = acc * 4
      set acc = acc % 10
      let steps = 0
      until steps >= 4
        set acc = acc + steps
        set steps = steps + 1
      end
      for k in 0..<4
        set acc = acc + k - k
      end
      _ = touch_and_return(acc)
      says acc
      says sum_bounded_region_records()

      # Implicit return nil + bare return + print/warn/write/log/sleep
      says implicit_nil_after_work(owned_name)
      print 'P1-'
      says 'P2'
      warn 'surface-warn-line'
      write '#{write_path}', 'written-payload'
      write '#{log_path}', ''
      log '#{log_path}', {event: 'logged', value: acc}
      sleep 1
      says Files.read('#{write_path}')
      says len(Files.read('#{log_path}')) > 0
    end
  HEY

  built = compile_8_stages_to_macho('surface_constructs', surf_hey)
  surf_mod = LlvmIntrinsicAbi.probe_module(built[:ll])
  need(surf_mod.calls?('jyt_region_push') && surf_mod.calls?('jyt_region_pop'),
       'expected bounded loop in surface_constructs to emit @jyt_region_push/@jyt_region_pop in LLVM IR')
  out, err, st = run_native(built[:bin])
  need(st.success?, "surface_constructs failed (#{st.exitstatus}):\n#{out}\n#{err}")
  expected_lines = [
    'name=antigravity-long-dynamic-string|alias=antigravity-long-dynamic-string|n=42|ok=true|arr=[1,2]|obj={"k":"v"}|sl=interpolated-borrowed-slice',
    'antigravity-long-dynamic-string',
    '14',
    '165',
    'nil',
    'P1-P2',
    'written-payload',
    'true'
  ]
  need(out.lines.map(&:chomp) == expected_lines,
       "surface_constructs stdout mismatch:\ngot: #{out.lines.map(&:chomp).inspect}\nexpected: #{expected_lines.inspect}")
  need(err.include?('surface-warn-line'), "expected warn output on stderr, got: #{err.inspect}")
end

REGION_FIXTURES = [
  ['word_records',         true],
  ['word_records_escapes', false],
  ['json_document',        true],
  ['json_document_escapes', false]
].freeze

region_built = {}
region_mu = Mutex.new
REGION_FIXTURES.map do |rname, _expect_candidates|
  Thread.new do
    hey_path = File.join(ROOT, 'test/fixtures/regions', "#{rname}.jyt")
    b = compile_8_stages_to_macho("region_#{rname}", hey_path)
    region_mu.synchronize { region_built[rname] = b }
  end
end.each(&:join)

REGION_FIXTURES.each do |rname, expect_candidates|
  record_case(rows, "region_fixture_#{rname}") do |row|
    exp_path = File.join(ROOT, 'test/fixtures/regions', "#{rname}.expected")
    built = region_built.fetch(rname)
    reg_mod = LlvmIntrinsicAbi.probe_module(built[:ll])
    has_region = reg_mod.calls?('jyt_region_push') && reg_mod.calls?('jyt_region_pop')
    facts_doc = JSON.parse(File.read(built[:facts_path]))
    fn_facts = (facts_doc.dig('facts', 'functions') || facts_doc['functions'] || [])
    cand_count = fn_facts.sum { |f| (f['region_candidates'] || []).size }
    if expect_candidates
      need(cand_count > 0, "expected #{rname} to produce loop region_candidates in facts.json")
    else
      need(!has_region, "escaping fixture #{rname} must NOT emit @jyt_region_push/@jyt_region_pop")
    end
    out, err, st = run_native(built[:bin])
    expected = File.read(exp_path)
    need(st.success?, "#{rname} exited #{st.exitstatus}:\n#{out}\n#{err}")
    need(out.strip == expected.strip, "#{rname} output mismatch: got #{out.strip.inspect}, expected #{expected.strip.inspect}")
    row[:region_candidates] = cand_count
    row[:region_placed] = has_region
  end
end

# await emit-hir boundary refusals (outside_actor, in_function, not_last)
record_case(rows, 'await_emit_hir_refusal_boundaries') do |_row|
  await_dir = File.join(ROOT, 'test/fixtures/compiler/admitted_hir_boundary/await')
  {
    'outside_actor' => 'await is only allowed in an actor, after receive',
    'in_function'   => 'await is only allowed in an actor, after receive',
    'not_last'      => 'await ends the turn, so nothing can follow it in the same block'
  }.each do |bad, expected_msg|
    adm = File.join(OUT, "await_#{bad}.adm.json")
    hir = File.join(OUT, "await_#{bad}.hir.json")
    _, err_r, st_r = run_phase('resolve-source', File.join(await_dir, "#{bad}.jyt"), adm)
    need(st_r.success?, "resolve-source unexpectedly failed for #{bad}: #{err_r}")
    out_h, err_h, st_h = run_phase('emit-hir', adm, hir)
    need(!st_h.success?, "expected emit-hir to refuse invalid await case #{bad}")
    combined = "#{out_h}\n#{err_h}"
    need(combined.include?(expected_msg), "expected refusal #{expected_msg.inspect} for #{bad}, got: #{combined.inspect}")
  end
end

summary = {
  pipeline: DRIVER,
  pipeline_sha256: Digest::SHA256.file(DRIVER).hexdigest,
  runtime_obj_sha256: Digest::SHA256.file(RUNTIME_OBJ).hexdigest,
  case_count: rows.size,
  all_passed: rows.all? { |r| r[:passed] },
  cases: rows
}
File.write(File.join(OUT, 'results.json'), JSON.pretty_generate(summary) + "\n")
if summary[:all_passed]
  puts "ALL #{rows.size} CASES PASSED! results=#{File.join(OUT, 'results.json')}"
  exit 0
else
  failed = rows.reject { |r| r[:passed] }.map { |r| r[:name] }
  warn "FAILED (#{failed.size}/#{rows.size}): #{failed.join(', ')} — results=#{File.join(OUT, 'results.json')}"
  exit 1
end
