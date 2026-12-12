#!/usr/bin/env ruby
# frozen_string_literal: true

# Regression gate for all 8 Linux Scorecard failure families (F1..F8) and
# correlated stdlib/builtin/template examples on the single 8-stage native
# HIR -> MIR -> LLVM compiler pipeline under JYT_RC_ASSERT=1.

require 'fileutils'
require 'open3'

ROOT = File.expand_path('..', __dir__)
TMP_BASE = File.join(ROOT, 'build/tmp')
FileUtils.mkdir_p(TMP_BASE)

PIPELINE_CANDIDATES = [
  ENV['JYT_PIPELINE_BIN'],
  File.join(ROOT, 'build/jyt-selfc-pipeline'),
  File.join(ROOT, 'build/jyt-selfc-pipeline-product'),
  File.join(ROOT, 'libexec/hey/hey-selfc-pipeline'),
  File.join(ROOT, 'build/jyt-selfc-pipeline-stage1')
].compact

PIPELINE_BIN = PIPELINE_CANDIDATES.find { |p| File.executable?(p) }
unless PIPELINE_BIN
  warn "FAIL: no compiled hey-selfc-pipeline binary found among #{PIPELINE_CANDIDATES.inspect}"
  exit 1
end

HEY_COMPILE = File.join(ROOT, 'bin/subcmds/jayotee-compile')

$checks = 0
$failures = []

def check(label, ok, detail = nil)
  $checks += 1
  if ok
    puts "PASS: #{label}"
  else
    msg = detail ? "#{label} -- #{detail}" : label
    warn "FAIL: #{msg}"
    $failures << msg
  end
end

def base_env(work_dir, extra = {})
  scrubbed = ENV.keys.grep(/\A(HEY_|HTGZ_)/).to_h { |k| [k, nil] }
  scrubbed.merge(
    'PATH' => "/opt/homebrew/bin:/usr/bin:/bin:/usr/sbin:/sbin:#{ENV.fetch('PATH', '')}",
    'TMPDIR' => work_dir,
    'XDG_CACHE_HOME' => File.join(work_dir, 'cache'),
    'JYT_CACHE_HOME' => File.join(work_dir, 'cache/hey'),
    'JYT_BUILD_CACHE' => File.join(work_dir, 'cache/hey-build'),
    'JYT_ROOT' => ROOT,
    'JYT_STDLIB_PATH' => File.join(ROOT, 'stdlib'),
    'JYT_COMPILER_BUILD_DIR' => File.join(ROOT, 'build'),
    'JYT_PIPELINE_BIN' => PIPELINE_BIN,
    'JYT_RC_ASSERT' => '1'
  ).merge(extra)
end

def compile_batch(entries, work_dir)
  q = Queue.new
  entries.each_with_index { |item, i| q << [item, i] }
  4.times { q << nil }
  results = Array.new(entries.size)
  Array.new(4) do
    Thread.new do
      while (pair = q.pop)
        (rel, out_bin), idx = pair
        _o, err, st = compile_hey(rel, out_bin, work_dir)
        results[idx] = [rel, out_bin, err, st]
      end
    end
  end.each(&:join)
  results
end

def compile_hey(src_rel_or_abs, out_bin, work_dir)
  src = File.expand_path(src_rel_or_abs, ROOT)
  Open3.capture3(base_env(work_dir), HEY_COMPILE, 'build', src, '-o', out_bin, chdir: ROOT)
end

def run_bin(bin_path, work_dir, args: [], env: {}, chdir: ROOT)
  Open3.capture3(base_env(work_dir, env), bin_path, *args, chdir: chdir)
end

def extract_expected_stdout(src_path)
  text = File.read(src_path)
  m = text.match(/expect stdout ("(?:\\.|[^"\\])*")/)
  raise "no expect stdout in #{src_path}" unless m

  undump = m[1]
  undump.gsub(/\\[nrt"\\]/) do |esc|
    case esc
    when '\n' then "\n"
    when '\r' then "\r"
    when '\t' then "\t"
    when '\"' then '"'
    when '\\\\' then '\\'
    else esc
    end
  end[1..-2]
end

work = File.join(TMP_BASE, "scorecard-examples-gate-#{Process.pid}")
FileUtils.rm_rf(work)
FileUtils.mkdir_p([work, File.join(work, 'bin'), File.join(work, 'build')])

begin
  # Sample station input for F1 / F8 1BRC programs
  sample_1brc = File.join(work, 'measurements_sample.txt')
  File.write(sample_1brc, <<~TXT)
     Hamburg;12.0
    Bulawayo;8.9
    Palembang;38.8
    Hamburg;24.2
    Bulawayo;11.1
    Palembang;31.2
  TXT
  # Trim leading space on first line so station names are exact
  File.write(sample_1brc, File.read(sample_1brc).sub(/\A /, ''))

  # F1: one_brc_single.jyt + scheduler_stream_profile.jyt
  b_f1 = File.join(work, 'bin/one_brc_single')
  f1_out = File.join(work, 'f1_result.txt')
  _o, err, st = compile_hey('examples/one_brc_single.jyt', b_f1, work)
  check('F1 compile examples/one_brc_single.jyt', st.success?, err)
  if st.success?
    ro, re, rst = run_bin(b_f1, work, args: [sample_1brc, '0', f1_out])
    f1_txt = File.file?(f1_out) ? File.read(f1_out) : ''
    check('F1 run examples/one_brc_single.jyt under JYT_RC_ASSERT=1',
          rst.success? && f1_txt.include?('Bulawayo=8.9/10.0/11.1') && f1_txt.include?('Hamburg=12.0/18.1/24.2'),
          "exit=#{rst.exitstatus} out=#{ro.inspect} file=#{f1_txt.inspect} err=#{re}")
  end

  b_f1b = File.join(work, 'bin/scheduler_stream_profile')
  _o, err, st = compile_hey('test/fixtures/workloads/scheduler_stream_profile.jyt', b_f1b, work)
  check('F1 compile test/fixtures/workloads/scheduler_stream_profile.jyt', st.success?, err)

  # F2: map_interproc_update_ksweep.jyt
  b_f2 = File.join(work, 'bin/map_interproc_update_ksweep')
  _o, err, st = compile_hey('test/fixtures/workloads/map_interproc_update_ksweep.jyt', b_f2, work)
  check('F2 compile test/fixtures/workloads/map_interproc_update_ksweep.jyt', st.success?, err)
  if st.success?
    ro, re, rst = run_bin(b_f2, work, args: ['100', '5'])
    check('F2 run map_interproc_update_ksweep.jyt under JYT_RC_ASSERT=1',
          rst.success? && ro.include?('keys=100'), "exit=#{rst.exitstatus} out=#{ro.inspect} err=#{re}")
  end

  # F3: station_summary.jyt + station_summary_escapes.jyt
  [
    ['test/fixtures/regions/station_summary.jyt', '636024'],
    ['test/fixtures/regions/station_summary_escapes.jyt', '40']
  ].each_with_index do |(rel, expected), idx|
    b = File.join(work, "bin/f3_#{idx}")
    _o, err, st = compile_hey(rel, b, work)
    check("F3 compile #{rel}", st.success?, err)
    next unless st.success?

    ro, re, rst = run_bin(b, work)
    check("F3 run #{rel} under JYT_RC_ASSERT=1", rst.success? && ro.strip == expected, "out=#{ro.inspect} err=#{re}")
  end

  # F4: w6_fannkuch.jyt (compile untouched benchmark + run n=7 copy verifying checksum & maxflips)
  b_f4 = File.join(work, 'bin/w6_fannkuch')
  _o, err, st = compile_hey('test/fixtures/workloads/w6_fannkuch.jyt', b_f4, work)
  check('F4 compile untouched test/fixtures/workloads/w6_fannkuch.jyt (verify-mir loan & owner phi gate)', st.success?, err)

  fannkuch_n7 = File.join(work, 'w6_fannkuch_n7.jyt')
  File.write(fannkuch_n7, File.read(File.join(ROOT, 'test/fixtures/workloads/w6_fannkuch.jyt')).sub('let n = 11', 'let n = 7'))
  b_f4_run = File.join(work, 'bin/w6_fannkuch_n7')
  _o, err7, st7 = compile_hey(fannkuch_n7, b_f4_run, work)
  check('F4 compile w6_fannkuch (n=7)', st7.success?, err7)
  if st7.success?
    ro, re, rst = run_bin(b_f4_run, work)
    check('F4 run w6_fannkuch (n=7 -> "228 16") under JYT_RC_ASSERT=1',
          rst.success? && ro == "228 16\n",
          "exit=#{rst.exitstatus} out=#{ro.inspect} err=#{re}")
  end

  # F5..F7: batch compile scaling, stdlib-algos, wordfreq, fast_server, and actor fixtures across 4 threads
  batch_items = [
    ['F5', 'test/fixtures/workloads/ops.jyt', 'f5_0'],
    ['F5', 'test/fixtures/workloads/sconcat_scaling.jyt', 'f5_1'],
    ['F5', 'test/fixtures/workloads/map_merge_shapes.jyt', 'f5_2'],
    ['F6', 'test/fixtures/workloads/w10_wordfreq.jyt', 'f6_0'],
    ['F6', 'test/fixtures/workloads/a1_unionfind.jyt', 'f6_1'],
    ['F6', 'test/fixtures/workloads/a2_avl.jyt', 'f6_2'],
    ['F6', 'test/fixtures/workloads/fast_server.jyt', 'f6_3'],
    ['F7', 'test/fixtures/workloads/actor_capacity.jyt', 'f7_0'],
    ['F7', 'test/fixtures/workloads/actors/ring.jyt', 'f7_1'],
    ['F7', 'test/fixtures/actors/containment/fail_ends_actor.jyt', 'f7_2'],
    ['F7', 'test/fixtures/actors/containment/sibling_survives.jyt', 'f7_3']
  ]
  compile_batch(batch_items.map { |_, rel, tag| [rel, File.join(work, "bin/#{tag}")] }, work).each_with_index do |(rel, _b, err, st), idx|
    fam = batch_items[idx][0]
    check("#{fam} compile #{rel}", st.success?, err)
  end

  # F8: one_brc_actors.jyt + scheduler profiles
  b_f8 = File.join(work, 'bin/one_brc_actors')
  f8_out = File.join(work, 'f8_result.txt')
  _o, err, st = compile_hey('examples/one_brc_actors.jyt', b_f8, work)
  check('F8 compile examples/one_brc_actors.jyt', st.success?, err)
  if st.success?
    ro, re, rst = run_bin(b_f8, work, args: [sample_1brc, '2', '0', f8_out])
    f8_txt = File.file?(f8_out) ? File.read(f8_out) : ''
    check('F8 run examples/one_brc_actors.jyt under JYT_RC_ASSERT=1',
          rst.success? && f8_txt.include?('Bulawayo=8.9/10.0/11.1') && f8_txt.include?('Hamburg=12.0/18.1/24.2'),
          "exit=#{rst.exitstatus} out=#{ro.inspect} file=#{f8_txt.inspect} err=#{re}")
  end

  f8_rels = %w[
    test/fixtures/workloads/scheduler_job_profile.jyt
    test/fixtures/workloads/scheduler_actor_profile.jyt
    test/fixtures/workloads/scheduler_worker_profile.jyt
  ]
  compile_batch(f8_rels.each_with_index.map { |rel, idx| [rel, File.join(work, "bin/f8_#{idx}")] }, work).each do |rel, _b, err, st|
    check("F8 compile #{rel}", st.success?, err)
  end

  # Correlated examples/*.jyt (structured runtime ABIs + Ehy template HIR lowering)
  ex_rels = %w[
    examples/binary_packet.jyt
    examples/bytes_codecs.jyt
    examples/bytes_strings.jyt
    examples/collection_iteration_and_json_codec.jyt
    examples/io_modes_async.jyt
    examples/shapes_data_model.jyt
    examples/supervisor_process_tree.jyt
    examples/ehy_templating.jyt
  ]
  compile_batch(ex_rels.each_with_index.map { |rel, idx| [rel, File.join(work, "bin/ex_#{idx}")] }, work).each do |rel, b, err, st|
    expected_out = extract_expected_stdout(File.join(ROOT, rel))
    check("example compile #{rel}", st.success?, err)
    next unless st.success?

    ro, re, rst = run_bin(b, work)
    check("example run #{rel} stdout & JYT_RC_ASSERT=1",
          rst.success? && ro == expected_out,
          "exit=#{rst.exitstatus} expected=#{expected_out.inspect} got=#{ro.inspect} err=#{re}")
  end

  # Ehy control-flow spanning tags (<% for ... %> ... <% end %>)
  ehy_loop_src = File.join(work, 'ehy_loop_check.jyt')
  File.write(ehy_loop_src, <<~HEY)
    import 'stdlib:Ehy'

    program
      let tpl = "<% for x in items -%>\\n[<%= x %>]<% if x == 'b' %>*<% end %><% end -%>"
      says Ehy.result_with(tpl, {items: ['a', 'b', 'c']})
    end
  HEY
  b_ehy_loop = File.join(work, 'bin/ehy_loop_check')
  _o, err_loop, st_loop = compile_hey(ehy_loop_src, b_ehy_loop, work)
  check('ehy control-flow template compiles cleanly', st_loop.success?, err_loop)
  if st_loop.success?
    ro, re, rst = run_bin(b_ehy_loop, work)
    check('ehy control-flow template runs under JYT_RC_ASSERT=1',
          rst.success? && ro == "[a][b]*[c]\n",
          "exit=#{rst.exitstatus} out=#{ro.inspect} err=#{re}")
  end
ensure
  FileUtils.rm_rf([File.join(ROOT, 'build/io_modes.txt'), File.join(ROOT, 'build/io_modes_obj.txt'), work])
end

if $failures.empty?
  puts "linux_scorecard_and_examples_gate_test: ALL #{$checks} CHECKS PASSED"
  exit 0
else
  warn "linux_scorecard_and_examples_gate_test: #{$failures.size}/#{$checks} CHECKS FAILED"
  exit 1
end
