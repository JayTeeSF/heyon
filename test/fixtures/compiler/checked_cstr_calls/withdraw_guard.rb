#!/usr/bin/env ruby
require 'json'
require 'open3'
require 'shellwords'
require 'fileutils'
root, out = ARGV.first(2).map { |p| File.expand_path(p) }
source = File.join(out, 'closure/runtime/jyt_runtime_bundle.c')
text = File.read(source)
needle = "long hey_llvm_raw_string_preflight_borrow_i64(JytValue *value) {\n"
raise 'missing exact shared preflight owner' unless text.scan(needle).length == 1
mutant = File.join(out, 'guard-withdrawn-runtime.c')
File.write(mutant, text.sub(needle, needle + "  return 1; /* test-only source withdrawal */\n"))
cc = ENV.fetch('JYT_LLVM_CC', 'clang')
san = Shellwords.split(ENV.fetch('HEY_CSTR_SANITIZERS', '-fsanitize=address,undefined -fno-omit-frame-pointer'))
flags, status = Open3.capture2(File.join(root, 'bin/subcmds/jayotee-openssl-flags'), 'cflags')
raise 'OpenSSL cflags' unless status.success?
libs, status = Open3.capture2(File.join(root, 'bin/subcmds/jayotee-openssl-flags'), 'libs')
raise 'OpenSSL libs' unless status.success?
object = File.join(out, 'guard-withdrawn-runtime.o')
raise 'withdrawn Runtime compile' unless system(cc, '-O0', '-g', '-std=c11', '-pthread', *san, *Shellwords.split(flags), '-I' + File.join(out, 'closure/runtime'), '-c', mutant, '-o', object)
fixture = ARGV[2] ? File.expand_path(ARGV[2]) : File.join(root, 'test/fixtures/compiler/checked_cstr_calls')
binary = File.join(out, 'guard-withdrawn-probe.bin')
dl = RUBY_PLATFORM.include?('linux') ? ['-ldl'] : []
raise 'withdrawn Runtime link' unless system(cc, '-O0', '-g', '-pthread', *san, '-I' + File.join(out, 'closure/runtime'), File.join(fixture, 'cases_probe.c'), File.join(out, 'cases.ll'), object, File.join(out, 'nodes.o'), *Shellwords.split(libs), *dl, '-lm', '-o', binary)
env = ENV.to_h.reject { |key, _| key.start_with?('HEY_') }.merge('JYT_RC_ASSERT' => '1', 'JYT_ALLOC_STATS' => '1')
diagnostic = "hey error: raw String ABI: embedded NUL cannot cross a C-string boundary\n"
observe = lambda do |program|
  stdout, stderr, result = Open3.capture3(env, program, 'direct', 'nul', 'probe', unsetenv_others: true)
  ledger = stdout.lines.find { |line| line.start_with?('LEDGER ') } or raise 'preflight control has no owner ledger'
  stats = JSON.parse(ledger.delete_prefix('LEDGER '))
  { status: result.exitstatus, stdout: stdout, stderr: stderr,
    diagnostic: stderr.lines.reject { |line| line.start_with?('JYT_ALLOC_STATS ') }.join,
    boxes_live: stats.fetch('boxes_live') }
end
kept = observe.call(File.join(out, 'cases-probe.bin'))
lost = observe.call(binary)
# b51bdc12ad made raw String materialization retain the counted SDS value,
# including NUL bytes (hey_runtime.c:hey_llvm_value_to_raw_string_cstr).
# With this boundary's pure preflight withdrawn there is no fallback conversion
# diagnostic: the invalid value reaches the callee without an error. Keep that
# strict causal outcome, rather than accepting either historical error count.
reproduced = lost[:status] == 0 && lost[:stdout].start_with?("CALLEE\nRESULT 41 ERROR 0\n") && lost[:diagnostic] == '' && lost[:boxes_live] == 0
rows = [{ original_defect_reproduced: reproduced, kept: kept, withdrawn: lost }]
File.write(File.join(out, 'guard-withdrawal-cases.json'), JSON.pretty_generate(rows) + "\n")
raise 'kept preflight did not stop the boundary once with clean owners' unless kept[:status] == 0 && kept[:stdout].start_with?("RESULT 0 ERROR 1\n") && kept[:diagnostic] == diagnostic && kept[:boxes_live] == 0
raise 'guard withdrawal failed to restore the original erroneous callee effect' unless reproduced
puts '1/1 shared preflight source withdrawal controls restored the original defect'
