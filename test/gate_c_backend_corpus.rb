#!/usr/bin/env ruby
# Every program in test/fixtures/differential, and each of the largest example programs, that the LLVM route
# builds, built again through the portable C encoder from the same source, must build, and its C build must
# agree with its LLVM build: stdout, exit status and every HEY_ALLOC_STATS counter. Every build runs on one
# worker thread (HEY_WORKERS=1), which makes actor, worker and stream counters deterministic. The LLVM build
# runs three times; a field that still differs between those runs (a mailbox high-water mark, a stream stage
# timing, a node identity in stdout) is not compared for that program, and a counter the C build disagrees on
# is compared only if up to ten more LLVM runs never vary on it. Nothing falls back: a C refusal, a compile or
# link failure, or a disagreement is a mismatch.
#
#   [PIPELINE=build/hey-selfc-pipeline-product] [TOOLCHAIN=build/hey-toolchain] [OUT=<dir>] [JOBS=4] [EXAMPLES=37]
#   ruby test/gate_c_backend_corpus.rb [NAME|PATH ...]
require 'json'
require 'open3'
require 'fileutils'
require 'tmpdir'

root = File.expand_path('..', __dir__)
pipeline = File.expand_path(ENV.fetch('PIPELINE', root + '/build/hey-selfc-pipeline-product'))
# The native toolchain owner profiles and links; stage 0 (heyc) is deleted and is not an input.
toolchain = File.expand_path(ENV.fetch('TOOLCHAIN', root + '/build/hey-toolchain'))
{ 'pipeline' => pipeline, 'toolchain' => toolchain }.each { |name, tool| abort "c backend corpus: FAIL missing product #{name} #{tool} (run make)" unless File.executable?(tool) }
build_dir = File.dirname(toolchain)
out = File.expand_path(ENV.fetch('OUT') { Dir.mktmpdir('c-backend-corpus-') })
FileUtils.mkdir_p(out)
clean = ENV.to_h.select { |key, _| key.start_with?('HEY_', 'HTGZ_') }.transform_values { nil }
env = clean.merge('HEY_ROOT' => root, 'HEY_STDLIB_PATH' => root + '/stdlib')
link_env = clean.merge('HEY_COMPILER_BUILD_DIR' => build_dir)
dir = root + '/test/fixtures/differential'
# The default set is the corpus plus the largest example programs (EXAMPLES of them, by size): the example
# tree changes over time, so the selection is computed, not listed. A NAME argument is a corpus program or a
# path to any program.
largest = Integer(ENV.fetch('EXAMPLES', '37'))
examples = Dir.glob(root + '/examples/**/*.hey').sort_by { |path| [-File.size(path), path] }.first(largest)
programs = if ARGV.empty?
             Dir.glob(dir + '/*.hey').sort + examples
           else
             ARGV.map { |name| File.exist?(name) ? File.expand_path(name) : "#{dir}/#{name}.hey" }
           end
label_of = ->(path) { path.start_with?(dir + '/') ? File.basename(path, '.hey') : path.delete_prefix(root + '/').delete_suffix('.hey').tr('/', '_') }
run = ->(environment, *command) { Open3.capture3(environment, 'timeout', '300', *command, chdir: root) }
host, host_err, host_status = Open3.capture3(clean, toolchain, 'toolchain', '--target-profile', '--compiler', 'clang')
abort "c backend corpus: host target profile failed: #{host_err}" unless host_status.success?
first_error = ->(text) { text.lines.reject { |line| line.start_with?('  at ') }.grep(/error|refus|not migrated|fail/i).first.to_s.strip[0, 200] }
route = lambda do |source, base, lane|
  phase = lane == 'c' ? 'compile-c' : 'compile-llvm'
  dest = lane == 'c' ? "#{base}.c" : "#{base}.ll"
  stdout, stderr, status = run.call(env, pipeline, phase, source, dest)
  return "#{phase} failed: #{first_error.call(stdout + stderr)}" unless status.success?
  nil
end
build_c_route = lambda do |c_src, c_bin|
  c_ll = "#{c_src}.ll"
  out_c, err_c, st_c = run.call(clean, 'clang', '-std=c11', '-O1', '-S', '-emit-llvm', c_src, '-o', c_ll)
  return "c compile failed: #{first_error.call(out_c + err_c)}" unless st_c.success?
  out_l, err_l, st_l = run.call(link_env, toolchain, 'link-ll', c_ll, '-o', c_bin)
  return "c link failed: #{first_error.call(out_l + err_l)}" unless st_l.success?
  nil
end
native = lambda do |binary|
  stdout, stderr, status = run.call(clean.merge('HEY_ALLOC_STATS' => '1', 'HEY_WORKERS' => '1'), binary)
  stats = stderr[/HEY_ALLOC_STATS (\{.*\})/, 1]
  { stdout: stdout, exit: status.exitstatus, signal: status.termsig, stats: stats ? JSON.parse(stats).reject { |key, _| key == 'peak_rss_bytes' } : {} }
end
# Agreement is meaningful only after both lanes actually ran and supplied
# instrumentation. timeout's exit 124 and missing counters are never parity.
native_problem = lambda do |result|
  if result[:exit] == 124
    'execution timed out'
  elsif result[:signal] || result[:exit].nil?
    "execution terminated by signal #{result[:signal]}"
  elsif result[:stats].empty?
    'allocation counters missing'
  end
end
queue = Queue.new
programs.each { |path| queue << path }
results = Queue.new
Integer(ENV.fetch('JOBS', '4')).times.map do
  Thread.new do
    while (source = (queue.pop(true) rescue nil))
      name = label_of.call(source)
      llvm = "#{out}/#{name}.llvm"
      c = "#{out}/#{name}.c-route"
      if (why = route.call(source, llvm, 'llvm'))
        results << [name, 'not built by the LLVM route: ' + why, nil]
        next
      end
      _, stderr, status = run.call(link_env, toolchain, 'link-ll', llvm + '.ll', '-o', llvm + '.bin')
      if !status.success?
        results << [name, 'not linked by the LLVM route: ' + stderr.lines.first.to_s.strip[0, 200], nil]
        next
      end
      verdict = route.call(source, c, 'c')
      verdict ||= build_c_route.call(c + '.c', c + '.bin')
      unless verdict
        first = native.call(llvm + '.bin')
        second = native.call(llvm + '.bin')
        third = native.call(llvm + '.bin')
        candidate = native.call(c + '.bin')
        executions = [['LLVM first', first], ['LLVM second', second], ['LLVM third', third], ['C', candidate]]
        invalid = executions.find { |_, result| native_problem.call(result) }
        verdict = invalid[0] + ': ' + native_problem.call(invalid[1]) if invalid
        unless verdict
          stable = first[:stats].keys.select { |key| first[:stats][key] == second[:stats][key] && first[:stats][key] == third[:stats][key] }
          differing = stable.reject { |key| candidate[:stats][key] == first[:stats][key] }
          # A disagreement on a field that looked stable is settled by the LLVM build alone: if any of up to ten
          # more LLVM runs varies on it, it depends on scheduling. An encoder difference never reproduces there.
          10.times do
            break if differing.empty?
            again = native.call(llvm + '.bin')
            if (problem = native_problem.call(again))
              verdict = 'LLVM repeated execution: ' + problem
              break
            end
            differing = differing.select { |key| again[:stats][key] == first[:stats][key] }
          end
          verdict ||= if [second[:stdout], third[:stdout]].all?(first[:stdout]) && candidate[:stdout] != first[:stdout]
                      'stdout differs from the LLVM build'
                    elsif candidate[:exit] != first[:exit]
                      "exit #{candidate[:exit]}, LLVM build exit #{first[:exit]}"
                    elsif !differing.empty?
                      "counters differ from the LLVM build: #{differing.join(', ')}"
                    end
          verdict ||= [second[:stdout], third[:stdout]].all?(first[:stdout]) ? 'same' : 'same (stdout varies between LLVM runs; not compared)'
        end
      end
      %w[.hir .raw.mir .hir.resolution .hir.resolution.admitted.json .hir.resolution.levels .hir.resolution.warnings .raw.mir.warnings .o].each do |suffix|
        [llvm, c].each { |base| File.delete(base + suffix) if File.exist?(base + suffix) }
      end
      results << [name, verdict, true]
    end
  end
end.each(&:join)
rows = []
rows << results.pop until results.empty?
rows.sort_by!(&:first)
File.write(out + '/verdicts.tsv', rows.map { |name, verdict, _| "#{name}\t#{verdict}" }.join("\n") + "\n")
built = rows.select { |_, _, compared| compared }
mismatches = built.reject { |_, verdict, _| verdict.start_with?('same') }
# Named programs are required, not an optional subset of what currently builds.
# Zero compiled programs never establish native parity.
missing_requested = ARGV.empty? ? [] : rows.reject { |_, _, compared| compared }
failures = mismatches + missing_requested
rows.each { |name, verdict, _| puts format('%-60s %s', name, verdict) }
abort "c backend corpus FAIL: #{failures.size} missing/mismatched programs, #{built.size} built of #{rows.size} (evidence #{out})\n" + failures.map { |name, verdict, _| "#{name}: #{verdict}" }.join("\n") if !failures.empty? || built.empty?
puts "c backend corpus PASS: #{built.size} of #{rows.size} programs built by the LLVM route agree through the C route (evidence #{out})"
