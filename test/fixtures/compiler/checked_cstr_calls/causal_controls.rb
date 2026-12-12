#!/usr/bin/env ruby
# frozen_string_literal: true
# Two causal controls for checked raw String conversion, each withdrawn independently from the emitted LLVM:
# - owned materialization: the frame releases the owned raw copy it made for the call. Withdrawn, the copy's
#   bytes stay live under the exact allocation ledger (the box-count matrix cannot see raw bytes).
# - last-consumer retirement: a held argument box is released right after its conversion, before the callee
#   runs. Withdrawn, the callee observes exactly one more live box (frame cleanup still releases it later).
require 'json'
require 'open3'
require 'shellwords'
root, out = ARGV.first(2).map { |p| File.expand_path(p) }
fixture = File.join(root, 'test/fixtures/compiler/checked_cstr_calls')
cc = ENV.fetch('JYT_LLVM_CC', 'clang')
san = Shellwords.split(ENV.fetch('HEY_CSTR_SANITIZERS', '-fsanitize=address,undefined -fno-omit-frame-pointer'))
flags, status = Open3.capture2(File.join(root, 'bin/subcmds/jayotee-openssl-flags'), 'cflags')
raise 'OpenSSL cflags' unless status.success?
libs, status = Open3.capture2(File.join(root, 'bin/subcmds/jayotee-openssl-flags'), 'libs')
raise 'OpenSSL libs' unless status.success?
dl = RUBY_PLATFORM.include?('linux') ? ['-ldl'] : []
include_dir = '-I' + File.join(out, 'closure/runtime')
macros = %w[-Dmalloc=hey_test_malloc -Dcalloc=hey_test_calloc -Drealloc=hey_test_realloc -Dfree=hey_test_free]
ledger_runtime = File.join(out, 'ledger-runtime.o')
# This malloc/free ledger cannot see the small allocator's mmap blocks, and
# its deliberately retained heap/bitmap metadata is not an owned temporary.
# Use the existing allocator-off diagnostic for this object only: no baseline
# subtraction. runtime.o and all ordinary native/sanitizer/retirement cells keep
# the default allocator that ships.
raise 'ledger Runtime compile' unless system(cc, '-O0', '-g', '-std=c11', '-DHEY_RUNTIME_TEST_HOOKS=1', '-DHEY_SMALL_CACHE_OFF', '-pthread', *san, *Shellwords.split(flags), *macros, include_dir, '-c', File.join(out, 'closure/runtime/jyt_runtime_bundle.c'), '-o', ledger_runtime)
link = lambda do |name, probe, ll, runtime, extra = []|
  binary = File.join(out, name + '.bin')
  raise "#{name} link" unless system(cc, '-O0', '-g', '-pthread', *san, *extra, include_dir, '-Wno-override-module', probe, ll, runtime, File.join(out, 'nodes.o'), *Shellwords.split(libs), *dl, '-lm', '-o', binary)
  binary
end
environment = ENV.to_h.reject { |key, _| key.start_with?('HEY_') }
run = lambda do |binary, arguments|
  env = environment.merge('JYT_RC_ASSERT' => '1', 'JYT_ALLOC_STATS' => '1')
  stdout, stderr, result = Open3.capture3(env, binary, *arguments, unsetenv_others: true)
  { arguments: arguments, status: result.exitstatus, stdout: stdout, stderr: stderr }
end
withdraw = lambda do |text, function, pattern, replacement|
  body = text[/^define [^\n]*@#{function}\(.*?\n\}\n/m] or raise "#{function} missing"
  raise "#{function}: withdrawal anchor not unique" unless body.scan(pattern).length == 1
  text.sub(body) { body.sub(pattern, replacement) }
end
rows = []
# Owned materialization authority, under the byte ledger.
cases = File.read(File.join(out, 'cases.ll'))
# Binding ids are globally reserved by MIR; the materialization's owner is not
# necessarily b1. Withdraw only its release at the SSA-valued success return,
# preserving the separate failure-return cleanup. The byte ledger below proves
# that this exact withdrawal loses the owned materialization.
materialization_site = /  (%t\d+) = load ptr, ptr %(b\d+)\.addr\n  call void @jyt_llvm_release_string_ptr\(ptr \1\)\n  ret i64 (%t\d+)\n/
direct = cases[/^define [^\n]*@gate_direct\(.*?\n\}\n/m] or raise 'gate_direct missing'
sites = direct.scan(materialization_site)
raise 'owned materialization success release is not unique' unless sites.length == 1
slot = sites.fetch(0).fetch(1)
raise 'materialization owner is not registered for frame cleanup' unless direct.scan(/  store ptr %#{slot}\.addr, ptr %frame\.slot\.\d+\n/).length == 1
raise 'materialization owner does not hold the raw conversion result' unless direct.scan(/  (%t\d+) = call ptr @hey_llvm_value_to_raw_string_cstr\([^\n]*\)\n  store ptr \1, ptr %#{slot}\.addr\n/).length == 1
failure_cleanup = /  (%t\d+) = load ptr, ptr %#{slot}\.addr\n  call void @jyt_llvm_release_string_ptr\(ptr \1\)\n  call void @hey_llvm_raw_string_preflight_error\(\)\n  ret i64 0\n/
raise 'failure materialization cleanup missing' unless direct.scan(failure_cleanup).length == 1
withdrawn = withdraw.call(cases, 'gate_direct', materialization_site, '  ret i64 \3' + "\n")
changed_direct = withdrawn[/^define [^\n]*@gate_direct\(.*?\n\}\n/m]
raise 'withdrawal changed failure cleanup' unless changed_direct.include?(direct[failure_cleanup])
File.write(File.join(out, 'materialization-withdrawal-site.json'), JSON.pretty_generate({ slot: slot, before: direct, withdrawn: changed_direct }) + "\n")
File.write(File.join(out, 'materialization-withdrawn.ll'), withdrawn)
# The probe frees Runtime-allocated text, so it is compiled against the same ledger allocator.
ledger_probe = File.join(out, 'ledger-cases-probe.o')
raise 'ledger probe compile' unless system(cc, '-O0', '-g', '-pthread', *san, *macros, include_dir, '-c', File.join(fixture, 'cases_probe.c'), '-o', ledger_probe)
accounting = [File.join(root, 'test/fixtures/native/allocation_accounting.c')]
positive = link.call('materialization-positive', ledger_probe, File.join(out, 'cases.ll'), ledger_runtime, accounting)
negative = link.call('materialization-withdrawn', ledger_probe, File.join(out, 'materialization-withdrawn.ll'), ledger_runtime, accounting)
live = ->(row) { row[:stderr][/DIFF_ALLOCATIONS (\d+) \d+ \d+\n\z/, 1]&.to_i || -1 }
kept = run.call(positive, %w[direct plain probe])
lost = run.call(negative, %w[direct plain probe])
rows << { control: 'materialization', runtime_configuration: 'transparent malloc/free ledger with existing JYT_SMALL_CACHE_OFF; not product/performance evidence', positive: kept, withdrawn: lost }
raise "materialization positive is not clean: #{kept.inspect}" unless kept[:status].zero? && kept[:stdout].start_with?("CALLEE\nRESULT 41 ERROR 0\n") && live.call(kept).zero?
raise "materialization withdrawal escaped its leak oracle: #{lost.inspect}" unless lost[:status].zero? && live.call(lost).positive?
# Last-consumer retirement, observed from inside the callee.
retire = File.read(File.join(out, 'retire-observe.ll'))
unretired = withdraw.call(retire, 'gate_retire_subject', /  (%t\d+) = load ptr, ptr %(b\d+)\.obj\n  call void @jyt_llvm_release_value_ptr\(ptr \1\)\n  store ptr null, ptr %\2\.obj\n/, '')
File.write(File.join(out, 'retire-withdrawn.ll'), unretired)
runtime = File.join(out, 'runtime.o')
positive = link.call('retire-positive', File.join(fixture, 'retire_probe.c'), File.join(out, 'retire-observe.ll'), runtime)
negative = link.call('retire-withdrawn', File.join(fixture, 'retire_probe.c'), File.join(out, 'retire-withdrawn.ll'), runtime)
kept = run.call(positive, [])
lost = run.call(negative, [])
rows << { control: 'retirement', positive: kept, withdrawn: lost }
observed = ->(row) { row[:status].zero? && row[:stdout] =~ /\A(\d+)RESULT 41\n\z/ ? Integer(Regexp.last_match(1), 10) : nil }
raise "retirement controls did not run: #{kept.inspect} #{lost.inspect}" unless observed.call(kept) && observed.call(lost)
raise "retirement withdrawal escaped its oracle: #{kept[:stdout].inspect} vs #{lost[:stdout].inspect}" unless observed.call(lost) == observed.call(kept) + 1
File.write(File.join(out, 'causal-controls.json'), JSON.pretty_generate(rows) + "\n")
puts '2/2 owned materialization and last-consumer retirement controls restored their defects'
