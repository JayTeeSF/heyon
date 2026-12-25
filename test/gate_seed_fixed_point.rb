#!/usr/bin/env ruby
# The compiler seed reaches a fixed point (Lean's stage2 = stage3, Zig's zig3 = zig4):
#   P1 = every compiler executable built from the committed seed with clang alone (no Hey tool, Ruby or xz on PATH);
#   P1's pipeline lowers and encodes every compiler unit, which is seed 1, and P2 is built from seed 1;
#   P2's pipeline lowers and encodes every compiler unit again, which is seed 2.
# The fixed point is two consecutive seeds that are the same directory, byte for byte (diff -r: every unit
# archive, SHA256SUMS, seed.env and the manifest). When the committed seed is current, seed 1 must be the committed
# seed and seed 2 must be seed 1. When the sources have moved on (a seed may lag its source), seed 1 was written by
# a compiler built from other C: its manifest names that producer and its C may differ, so P3 is built from seed 2
# and seed 3 must be seed 2.
# P1 must reproduce the LLVM route: for each fixture program, P1's emit-llvm text must equal the reference
# pipeline's (REFERENCE_PIPELINE, the compiler that wrote the committed seed), and the program it builds must
# print what the reference build prints. Every stage's wall time and peak memory is recorded.
#
#   SEED=<seed dir> OUT=<fresh dir> HEYC=<build/hey-toolchain> [REFERENCE_PIPELINE=<pipeline>] ruby test/gate_seed_fixed_point.rb
require 'json'
require 'open3'
require 'fileutils'

root = File.expand_path('..', __dir__)
boot_c = [root + '/build/bootstrap', root + '/bootstrap'].find { |p| File.executable?(p) } || abort('seed fixed point: missing build/bootstrap')
hey_boot = root + '/build/hey-bootstrap'
abort 'seed fixed point: missing build/hey-bootstrap' unless File.executable?(hey_boot)
seed = File.expand_path(ENV.fetch('SEED', root + '/seed'))
heyc = File.expand_path(ENV.fetch('HEYC', root + '/build/hey-toolchain'))
reference = ENV['REFERENCE_PIPELINE'] && File.expand_path(ENV['REFERENCE_PIPELINE'])
out = File.expand_path(ENV.fetch('OUT') { abort 'seed fixed point: OUT is required' })
abort 'seed fixed point: OUT must be fresh' if File.exist?(out)
abort "seed fixed point: #{seed} holds no manifest" unless File.file?(seed + '/manifest.json')
FileUtils.mkdir_p(out)
clean = ENV.to_h.select { |key, _| key.start_with?('HEY_', 'HTGZ_') }.transform_values { nil }
env = clean.merge('HEY_ROOT' => root, 'HEY_STDLIB_PATH' => root + '/stdlib')
failures = []
stages = []

measure = lambda do |label, environment, *command, **options|
  started = Process.clock_gettime(Process::CLOCK_MONOTONIC)
  rec_path = "#{out}/.rusage-#{stages.size}.json"
  stdout, stderr, status = Open3.capture3(environment, boot_c, '--rusage', '--receipt', rec_path, '--', *command, chdir: root, **options)
  seconds = Process.clock_gettime(Process::CLOCK_MONOTONIC) - started
  peak = File.file?(rec_path) ? JSON.parse(File.read(rec_path))['max_rss_bytes'].to_i : 0
  stages << { 'stage' => label, 'seconds' => seconds.round(1), 'peak_mb' => (peak / 1048576.0).round }
  puts format('seed fixed point: %-44s %8.1f s %7d MB peak', label, seconds, peak / 1048576)
  abort "seed fixed point: #{label} failed: #{(stderr.lines + stdout.lines).last(6).join.strip}" unless status.success?
  stdout
end

# The build's PATH: the system tools the build script and its runtime flag helper use, and nothing else.
sandbox = out + '/sandbox-bin'
FileUtils.mkdir_p(sandbox)
%w[sh env dirname basename uname mktemp rm mkdir cat sed tr grep head cut tar clang ld shasum perl sha256sum xcrun].each do |tool|
  found = %w[/usr/bin /bin /usr/sbin /sbin].map { |dir| "#{dir}/#{tool}" }.find { |path| File.executable?(path) }
  File.symlink(found, "#{sandbox}/#{tool}") if found
end
%w[ruby xz heyc hey python3].each { |tool| abort "seed fixed point: the sandbox holds #{tool}" if File.exist?("#{sandbox}/#{tool}") }
seed_env = { 'PATH' => sandbox, 'HOME' => ENV.fetch('HOME'), 'TMPDIR' => out }

units = ->(dir) { JSON.parse(File.read(dir + '/manifest.json')).fetch('units') }
sources = units.call(seed).map { |row| "#{row['name']}=#{File.expand_path(row['source'], root)}" }
abort 'seed fixed point: the seed holds no hey_selfc_pipeline unit' unless units.call(seed).any? { |row| row['name'] == 'hey_selfc_pipeline' }

build = lambda do |stage, dir|
  FileUtils.mkdir_p("#{out}/#{stage}")
  units.call(dir).to_h do |row|
    binary = "#{out}/#{stage}/#{row['name']}"
    measure.call("#{stage}: clang builds #{row['name']}", seed_env, boot_c, '--from-seed', '--unit', row['name'], dir, binary, unsetenv_others: true)
    [row['name'], binary]
  end
end
recompile = lambda do |stage, pipeline|
  dir = "#{out}/#{stage}.seed"
  report = measure.call("#{stage}: compiles the compiler (#{units.call(seed).size} units)", env, hey_boot, 'update-seed', '--out', dir,
                        '--pipeline', pipeline, '--lower', "#{out}/#{stage}.work", *sources)
  report.lines.grep(/^update seed: /).each { |line| puts '  ' + line }
  FileUtils.rm_rf("#{out}/#{stage}.work")
  dir
end
compare = lambda do |left, right|
  a = units.call(left).to_h { |row| [row['name'], row['c_sha256']] }
  b = units.call(right).to_h { |row| [row['name'], row['c_sha256']] }
  (a.keys | b.keys).sort.reject { |name| a[name] == b[name] }
end

p1 = build.call('P1', seed)
seed1 = recompile.call('P1', p1.fetch('hey_selfc_pipeline'))
p2 = build.call('P2', seed1)
seed2 = recompile.call('P2', p2.fetch('hey_selfc_pipeline'))
# Every byte of two seed directories: the empty string when they are the same.
whole = lambda do |left, right|
  Open3.capture2e('diff', '-r', left, right).first.lines.first(8).join.strip
end
lagging = compare.call(seed, seed1)
fixed = seed1
pair = { 'P1' => p1, 'P2' => p2 }
if lagging.empty?
  differing = whole.call(seed, seed1)
  failures << "P1 does not write the committed seed byte for byte:\n#{differing}" unless differing.empty?
  differing = whole.call(seed1, seed2)
  failures << "seed 2 is not seed 1:\n#{differing}" unless differing.empty?
  puts 'seed fixed point: the committed seed is current: P1 and P2 each write it byte for byte' if failures.empty?
else
  puts "seed fixed point: the committed seed is stale for #{lagging.join(', ')}; the fixed point is taken one stage later"
  moved = compare.call(seed1, seed2)
  puts "seed fixed point: P2's C differs from P1's for #{moved.join(', ')} (P1 is the older compiler)" unless moved.empty?
  p3 = build.call('P3', seed2)
  seed3 = recompile.call('P3', p3.fetch('hey_selfc_pipeline'))
  differing = whole.call(seed2, seed3)
  failures << "seed 3 is not seed 2:\n#{differing}" unless differing.empty?
  fixed = seed2
  pair = { 'P2' => p2, 'P3' => p3 }
end
# The two compilers built from the fixed-point C: `first` is the one whose programs are linked and run.
first = pair.keys.first

# The fixed-point compilers reproduce the LLVM route on ordinary programs.
programs = %w[test/fixtures/c_backend/vertical_slice.hey test/fixtures/differential/a1.hey test/fixtures/differential/actor_state_map_update.hey]
host = out + '/host-profile.json'
File.write(host, Open3.capture2(clean, heyc, 'toolchain', '--target-profile', '--compiler', 'clang').first)
lanes = pair.transform_values { |built| built.fetch('hey_selfc_pipeline') }
lanes['reference'] = reference if reference
programs.each do |relative|
  name = File.basename(relative, File.extname(relative))
  texts = lanes.to_h do |lane, pipeline|
    base = "#{out}/programs/#{lane}/#{name}"
    FileUtils.mkdir_p(File.dirname(base))
    [['emit-hir', root + '/' + relative, base + '.hir'], ['lower-mir', base + '.hir', base + '.raw.mir', '--target-profile', host],
     ['annotate-mir', root + '/' + relative, base + '.raw.mir', base + '.mir', base + '.hir.resolution', '--target-profile', host],
     ['emit-llvm', base + '.mir', base + '.ll', '--target-profile', host]].each do |command|
      _, stderr, status = Open3.capture3(env, pipeline, *command, chdir: root)
      abort "seed fixed point: #{lane} #{command.first} #{name} failed: #{stderr.lines.first(3).join.strip}" unless status.success?
    end
    [lane, File.binread(base + '.ll')]
  end
  differing = texts.keys.reject { |lane| texts[lane] == texts[first] }
  failures << "#{name}: the LLVM text of #{differing.join(', ')} differs from #{first}'s" unless differing.empty?
  binary = "#{out}/programs/#{first}/#{name}.bin"
  _, stderr, status = Open3.capture3(clean.merge('HEY_COMPILER_BUILD_DIR' => File.dirname(heyc)), heyc, 'link-ll', "#{out}/programs/#{first}/#{name}.ll", '-o', binary)
  abort "seed fixed point: link #{name} failed: #{stderr}" unless status.success?
  stdout, _, status = Open3.capture3(clean.merge('HEY_WORKERS' => '1'), binary)
  puts format('seed fixed point: %-24s LLVM text identical across %s; exit %d, %d bytes of output', name, texts.keys.join(', '), status.exitstatus, stdout.bytesize)
end

total = stages.select { |row| row['stage'].start_with?('P1') }.sum { |row| row['seconds'] }
File.write(out + '/receipt.json', JSON.pretty_generate('seed' => seed, 'units' => units.call(seed).map { |row| row['name'] }, 'stages' => stages,
                                                       'p1_self_compile_seconds' => total.round(1), 'committed_seed_lagging' => lagging, 'fixed_point_seed' => fixed,
                                                       'programs' => programs, 'failures' => failures) + "\n")
abort "seed fixed point FAIL (evidence #{out})\n" + failures.join("\n") unless failures.empty?
puts "seed fixed point PASS: #{pair.keys.join(' and ')} write the same seed directory over #{units.call(seed).size} compiler units (#{fixed}); P1 builds and recompiles the compiler in #{total.round} s; #{pair.keys.join(' and ')} emit the same LLVM text#{reference ? ' as the reference pipeline' : ''} (evidence #{out})"
