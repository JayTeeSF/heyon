# frozen_string_literal: true

require 'open3'
require 'tmpdir'

# An unused declaration bank may evolve independently. A changed body or a
# declaration used by a call, global initializer, alias, or function pointer may
# not disappear from the independent C-vs-Hey oracle.
root = File.expand_path('..', __dir__)
hey_bin = File.executable?(File.join(root, 'build/jayotee')) ? File.join(root, 'build/jayotee') : File.join(root, 'bin/jayotee')
checker = File.expand_path('../tools/check_llvm_parity.jyt', __dir__)
baseline = <<~LLVM
  @callback = global ptr @consume
  @alias = alias i64 (i64), ptr @consume
  declare i64 @consume(i64)
  declare i64 @consume_extra(i64)
  declare ptr @unused(ptr)
  define i64 @main() {
    %answer = call i64 @consume(i64 42)
    ret i64 %answer
  }
LLVM

cases = [
  ['identical', baseline, true],
  ['unused-only drift', baseline.sub("declare ptr @unused(ptr)\n", "declare void @other_unused()\n"), true],
  ['token-exact references', baseline.sub("declare i64 @consume_extra(i64)\n", ''), true],
  ['used signature', baseline.sub('declare i64 @consume(i64)', 'declare i64 @consume(ptr)'), false],
  ['used declaration removal', baseline.sub("declare i64 @consume(i64)\n", ''), false],
  ['body operation', baseline.sub('ret i64 %answer', 'ret i64 0'), false],
  ['constant', baseline.sub('i64 42', 'i64 7'), false],
  ['duplicate declaration', baseline + "declare i64 @consume(i64)\n", false]
]

# The pointer/alias control must exercise a reference outside calls on BOTH sides.
pointer_only = baseline.sub('  %answer = call i64 @consume(i64 42)', '  %answer = add i64 40, 2')

Dir.mktmpdir('llvm-parity-') do |work|
  left = File.join(work, 'hey.ll')
  right = File.join(work, 'native.ll')
  cases.each do |label, text, want|
    File.write(left, baseline)
    File.write(right, text)
    stdout, stderr, status = Open3.capture3(hey_bin, checker, left, right)
    abort "FAIL #{label}: expected success=#{want}, got #{status.exitstatus}: #{stdout}#{stderr}" unless status.success? == want
    puts "PASS #{label}"
  end
  ['@callback = global ptr @consume', '@alias = alias i64 (i64), ptr @consume'].each do |reference|
    # Keep just one non-call reference, so either independently protects the ABI.
    source = pointer_only.lines.reject { |line| line.start_with?('@') && !line.start_with?(reference) }.join
    File.write(left, source)
    File.write(right, source.sub('declare i64 @consume(i64)', 'declare ptr @consume(i64)'))
    stdout, stderr, status = Open3.capture3(hey_bin, checker, left, right)
    abort "FAIL #{reference}: changed ABI accepted: #{stdout}#{stderr}" if status.success?
    puts "PASS #{reference}"
  end
  prefix_source = "@callback = global ptr @consume_extra\ndeclare i64 @consume(i64)\ndeclare i64 @consume_extra(i64)\n"
  File.write(left, prefix_source)
  File.write(right, prefix_source.sub("declare i64 @consume(i64)\n", ''))
  stdout, stderr, status = Open3.capture3(hey_bin, checker, left, right)
  abort "FAIL symbol prefix: unused declaration retained: #{stdout}#{stderr}" unless status.success?
  puts 'PASS symbol prefix'
end
