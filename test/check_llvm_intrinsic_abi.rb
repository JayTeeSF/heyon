# frozen_string_literal: true
require 'fileutils'
require 'json'
require 'tmpdir'
require_relative 'support/llvm_header_abi'
root = File.expand_path('..', __dir__)
run = lambda do |work|
  FileUtils.mkdir_p(work)
  probe = LlvmHeaderAbi.new(root: root, work: work)
  module_text = <<~LLVM
    @puts_address = global ptr @puts
    declare i32 @puts(ptr)
    declare ptr @llvm.frameaddress.p0(i32)
    define ptr @frame() {
      %frame = call ptr @llvm.frameaddress.p0(i32 0)
      ret ptr %frame
    }
  LLVM
  probe.verify(module_text)
  receipt = JSON.parse(File.read(work + '/header-abi-1.ll.receipt.json'))
  File.write(work + '/positive-receipt.json', JSON.pretty_generate(receipt) + "\n")
  intrinsic = receipt.fetch('llvm_intrinsic_witness').fetch('intrinsics').fetch('llvm.frameaddress.p0')
  raise 'intrinsic admitted without actual LLVM registry identity' unless intrinsic.fetch('id').positive? && intrinsic.fetch('id') == intrinsic.fetch('lookup_id')
  puts 'PASS actual LLVM registry/verification owns the intrinsic; actual C headers own address-referenced puts'
  wrong_return = module_text.sub('declare ptr @llvm.frameaddress.p0', 'declare i64 @llvm.frameaddress.p0').sub('define ptr @frame()', 'define i64 @frame()').sub('call ptr @llvm.frameaddress.p0', 'call i64 @llvm.frameaddress.p0').sub('ret ptr %frame', 'ret i64 %frame')
  wrong_argument = module_text.gsub('@llvm.frameaddress.p0(i32', '@llvm.frameaddress.p0(i64')
  controls = {'wrong intrinsic result'=>wrong_return, 'wrong intrinsic argument'=>wrong_argument}
  %w[llvm.frameaddressx.p0 llvm.frameaddress.p0.near llvm.not_a_registered_intrinsic].each { |name| controls[name] = module_text.gsub('llvm.frameaddress.p0', name) }
  controls['intrinsic address in global'] = module_text + "@intrinsic_address = global ptr @llvm.frameaddress.p0\n"
  controls['unknown address in global'] = "declare ptr @llvm.not_a_registered_intrinsic(i32)\n@unknown_address = global ptr @llvm.not_a_registered_intrinsic\n"
  controls['unknown address returned for indirect call'] = "declare ptr @llvm.not_a_registered_intrinsic(i32)\ndefine ptr @indirect() {\n  ret ptr @llvm.not_a_registered_intrinsic\n}\n"
  controls['unknown alias'] = "declare ptr @llvm.not_a_registered_intrinsic(i32)\n@unknown_alias = alias ptr (i32), ptr @llvm.not_a_registered_intrinsic\n"
  controls['C ABI still checked'] = module_text.sub('declare i32 @puts(ptr)', 'declare i64 @puts(ptr)')
  controls['undeclared C symbol with valid intrinsic'] = module_text + "declare ptr @hey_nonexistent_runtime_export(ptr)\n@bad_address = global ptr @hey_nonexistent_runtime_export\n"
  controls.each_with_index do |(label, text), index|
    File.binwrite(work + '/control-' + index.to_s + '.ll', text)
    begin
      probe.verify(text)
      abort "#{label}: invalid declaration/use admitted"
    rescue LlvmHeaderAbi::Mismatch => error
      raise 'empty refusal' if error.message.empty?
      File.write(work + '/control-' + index.to_s + '.refusal', label + "\n" + error.message + "\n")
      puts "PASS #{label} refused"
    end
  end
  previous = ENV['LLVM_CONFIG']
  begin
    ENV['LLVM_CONFIG'] = work + '/missing-llvm-config'
    begin
      probe.verify(module_text)
      abort 'missing LLVM dependency used a cached or implicit substitute'
    rescue LlvmHeaderAbi::Mismatch => error
      raise unless error.message.include?('NOT RUN')
      File.write(work + '/missing-dependency.refusal', error.message + "\n")
      puts 'PASS missing LLVM registry dependency explicitly refuses; no fallback'
    end
  ensure
    previous ? ENV['LLVM_CONFIG'] = previous : ENV.delete('LLVM_CONFIG')
  end
end
if ENV['OUT']
  run.call(File.expand_path(ENV.fetch('OUT')))
else
  Dir.mktmpdir('llvm-intrinsic-abi-', &run)
end
