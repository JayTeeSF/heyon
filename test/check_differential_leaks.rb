#!/usr/bin/env ruby
# Relink a corpus fixture's actual product LLVM output with exact test accounting.
require 'open3'
require 'shellwords'
require 'json'
work, name, marker, support = ARGV
prepare_only = (work == '--prepare')
if prepare_only
  work = name
  abort 'usage: check_differential_leaks.rb --prepare WORK' unless work
else
  abort 'usage: check_differential_leaks.rb WORK NAME MARKER [SUPPORT_BUILD_DIR]' unless marker
end
root = File.expand_path('..', __dir__)
support ||= File.join(root, 'build')
unless prepare_only
  marker_text = File.read(marker).strip
  if marker_text.start_with?('{')
    oracle = JSON.parse(marker_text)
    abort 'leak oracle requires only a String repeat and Integer factor' unless oracle.is_a?(Hash) && oracle.keys.sort == %w[factor repeat] && oracle['repeat'].is_a?(String) && oracle['factor'].is_a?(Integer)
    repeat = oracle.fetch('repeat')
    factor = oracle.fetch('factor')
  else
    repeat = ''
    factor = Integer(marker_text)
  end
end

def command!(*argv)
  output, status = Open3.capture2e(*argv)
  abort "#{argv.join(' ')} failed:\n#{output}" unless status.success?
  output
end
runtime = File.join(work, 'accounted-runtime.o')
accounting = File.join(work, 'allocation-accounting.o')
flags = Shellwords.split(command!(File.join(root, 'bin/subcmds/jayotee-openssl-flags'), 'cflags'))
libs = Shellwords.split(command!(File.join(root, 'bin/subcmds/jayotee-openssl-flags'), 'libs'))
compiler = Shellwords.split(ENV.fetch('CC', 'cc'))
abort 'CC must name a compiler' if compiler.empty?
unless File.file?(runtime)
  command!(*compiler, '-O3', '-DNDEBUG', '-std=c11', '-DHEY_RUNTIME_TEST_HOOKS=1', '-pthread', '-Wno-misleading-indentation',
           '-Dmalloc=hey_test_malloc', '-Dcalloc=hey_test_calloc', '-Drealloc=hey_test_realloc', '-Dfree=hey_test_free',
           '-I' + File.join(root, 'runtime'), *flags, '-c',
           File.join(root, 'test/fixtures/native/counted_string_contract/diagnostics_runtime.c'), '-o', runtime)
end
unless File.file?(accounting)
  command!(*compiler, '-O2', '-std=c11', '-DHEY_RUNTIME_TEST_HOOKS=1', '-DHEY_TEST_ALLOCATION_OWNER=1', '-pthread', '-Wall', '-Wextra', '-Werror', '-c',
           File.join(root, 'test/fixtures/native/allocation_accounting.c'), '-o', accounting)
end
exit 0 if prepare_only
llvm = File.join(work, name + '.bin.ll')
binary = File.join(work, name + '.accounted')
linux_libs = RUBY_PLATFORM.include?('linux') ? ['-ldl'] : []
command!('clang', '-Wno-override-module', '-O2', llvm, runtime, accounting,
         *libs, *linux_libs, '-pthread', '-lm', '-o', binary)
lanes = {
  'normal' => {'JYT_RC_ASSERT' => '1'},
  'forced-copy' => {'JYT_RC_COW_FORCE_SHARED' => '1', 'JYT_RC_ASSERT' => '1'}
}
reports = lanes.map do |lane, environment|
  samples = [0, 5000].map do |iterations|
    stdout, stderr, status = Open3.capture3(environment.merge('DIFF_LEAK_ITERATIONS' => format('%04d', iterations)), 'timeout', '120', binary)
    File.write(File.join(work, "#{name}.#{lane}.alloc-#{iterations}.log"), stderr)
    expected_stdout = repeat * iterations + "#{iterations * factor}\n"
    abort "#{name}/#{lane}: allocation run #{iterations} failed or answered #{stdout.inspect}" unless status.success? && stdout == expected_stdout
    match = stderr.match(/^DIFF_ALLOCATIONS (\d+) (\d+) (\d+)$/)
    abort "#{name}/#{lane}: allocation evidence missing" unless match && match[3].to_i > 0
    [match[1].to_i, match[2].to_i]
  end
  growth = samples[1].zip(samples[0]).map { |after, before| after - before }
  report = "#{name}/#{lane}: outstanding blocks/bytes #{samples.inspect}; growth #{growth.inspect}\n"
  File.write(File.join(work, "#{name}.#{lane}.leak.log"), report)
  abort "#{name}/#{lane}: leaked #{growth[0]} blocks / #{growth[1]} bytes over 5000 reads" if growth[0] > 0 || growth[1] > 0
  report
end
File.write(File.join(work, name + '.leak.log'), reports.join)
puts "#{name}: zero allocation growth over 5000 reads in normal and forced-copy lanes"
