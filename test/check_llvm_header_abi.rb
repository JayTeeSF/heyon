# frozen_string_literal: true
require 'fileutils'
require 'tmpdir'
require_relative 'support/llvm_header_abi'

root = File.expand_path('..', __dir__)
FileUtils.mkdir_p(File.join(root, 'build'))

Dir.mktmpdir('header-abi-', File.join(root, 'build')) do |work|
  abi_of = lambda do |ir, name = nil|
    LlvmHeaderAbi.declaration_abi_from_ir(ir, name, work: work)
  end

  # Linux Clang 22's group leaves this residual after the existing policy keys
  # are removed. CPU tuning and noundef must not alter physical ABI facts.
  [
    ["declare void @hey_runtime_init() #0\nattributes #0 = { \"tune-cpu\"=\"generic\" }\n",
     "declare void @hey_runtime_init()\n"],
    ["declare i32 @puts(ptr noundef) #0\nattributes #0 = { \"tune-cpu\"=\"generic\" }\n",
     "declare i32 @puts(ptr)\n"]
  ].each do |tuned_ir, plain_ir|
    abort 'CPU tuning changed physical ABI' unless abi_of.call(tuned_ir) == abi_of.call(plain_ir)
  end
  puts 'PASS Linux Clang CPU tuning preserves runtime-init and puts ABI'

  # Ignoring tuning policy must not hide an unknown string/enum function attribute
  # or erase a physical ABI distinction in a declaration.
  base_void = abi_of.call("declare void @f()\n")
  ['"unknown-abi-key"="value"', '"tune-cpu-extra"="generic"', '"unknown_abi_attribute"', 'cold'].each do |attribute|
    ir = "declare void @f() #0\nattributes #0 = { \"tune-cpu\"=\"generic\" #{attribute} }\n"
    abort "lost #{attribute}" if abi_of.call(ir) == base_void
  end

  [
    ["declare signext i8 @f() #0\nattributes #0 = { \"tune-cpu\"=\"generic\" }\n", "declare i8 @f()\n"],
    ["declare zeroext i8 @f() #0\nattributes #0 = { \"tune-cpu\"=\"generic\" }\n", "declare i8 @f()\n"],
    ["declare fastcc void @f(ptr) #0\nattributes #0 = { \"tune-cpu\"=\"generic\" }\n", "declare void @f(ptr)\n"]
  ].each do |with_abi, without_abi|
    abort "lost ABI with tuning: #{with_abi.strip}" if abi_of.call(with_abi) == abi_of.call(without_abi)
  end

  ['i8 signext', 'i8 zeroext', 'i32 inreg', 'ptr byval(i64)', 'ptr sret(i64)', 'ptr addrspace(1)'].each do |argument|
    plain_ty = argument.split.first
    tuned = "declare void @f(#{argument}) #0\nattributes #0 = { \"tune-cpu\"=\"generic\" }\n"
    plain = "declare void @f(#{argument})\n"
    erased = "declare void @f(#{plain_ty})\n"
    abort "tuning corrupted #{argument}" unless abi_of.call(tuned) == abi_of.call(plain)
    abort "lost #{argument} with tuning" if abi_of.call(tuned) == abi_of.call(erased)
  end
  puts 'PASS tuning normalization preserves unknown attributes and physical ABI'

  module_text = <<~LLVM
    declare i32 @puts(ptr)
    declare void @hey_runtime_init()
    define i32 @main() {
      call void @hey_runtime_init()
      %r = call i32 @puts(ptr null)
      ret i32 0
    }
  LLVM
  probe = LlvmHeaderAbi.new(root: root, work: work)
  probe.verify(module_text)
  puts 'PASS actual C headers agree with used runtime ABI'

  helper_text = <<~LLVM
    declare ptr @hey_llvm_json_record_seed_value(ptr, i64)
    declare ptr @hey_llvm_json_get_index_borrowed_value(ptr, i64)
    define ptr @helper_probe(ptr %collection, ptr %keys) {
      %record = call ptr @hey_llvm_json_record_seed_value(ptr %keys, i64 1)
      %element = call ptr @hey_llvm_json_get_index_borrowed_value(ptr %collection, i64 0)
      ret ptr %element
    }
  LLVM
  probe.verify(helper_text)
  puts 'PASS actual runtime C headers witness published helper ABI'

  [helper_text.sub('seed_value(ptr, i64)', 'seed_value(ptr, i32)'),
   helper_text.sub('declare ptr @hey_llvm_json_get_index_borrowed_value', 'declare i64 @hey_llvm_json_get_index_borrowed_value'),
   helper_text.sub('seed_value(ptr, i64)', 'seed_value(ptr byval(i64), i64)')].each do |wrong|
    begin
      probe.verify(wrong)
      abort 'wrong runtime helper ABI accepted'
    rescue LlvmHeaderAbi::Mismatch
      # Independent physical contracts, even before native execution.
    end
  end
  puts 'PASS runtime helper argument width, result width and byval mutations refused'

  begin
    probe.verify(module_text.sub('declare i32 @puts(ptr)', 'declare i64 @puts(ptr)'))
    abort 'wrong puts return accepted'
  rescue LlvmHeaderAbi::Mismatch
    puts 'PASS wrong puts return refused independently of output'
  end

  %w[signext zeroext inreg].each do |attribute|
    abort "lost #{attribute}" if abi_of.call("declare void @f(i8 #{attribute})\n") == abi_of.call("declare void @f(i8)\n")
  end
  ['ptr byval(i64)', 'ptr sret(i64)', 'ptr addrspace(1)'].each do |arg|
    abort "lost #{arg}" if abi_of.call("declare void @f(#{arg})\n") == abi_of.call("declare void @f(ptr)\n")
  end
  abort 'lost calling convention' if abi_of.call("declare fastcc void @f(ptr)\n") == abi_of.call("declare void @f(ptr)\n")
  abort 'lost variadic contract' if abi_of.call("declare i32 @printf(ptr, ...)\n") == abi_of.call("declare i32 @printf(ptr)\n")
  named_a = "%record.noundef = type { i64 }\ndeclare %record.noundef @f()\n"
  named_b = "%record.plain = type { i64 }\ndeclare %record.plain @f()\n"
  abort 'normalized a named LLVM type' if abi_of.call(named_a) == abi_of.call(named_b)
  puts 'PASS ABI attributes, widths, calling convention and varargs preserved'
end
