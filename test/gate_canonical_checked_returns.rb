#!/usr/bin/env ruby
# frozen_string_literal: true
# Dynamic boxed returns, scalar identity returns, non-extern return-annotation refusal,
# and COW uniqueness/alias preservation across the Pure-IR native pipeline.
require 'fileutils'
require 'json'
require 'open3'
require 'tmpdir'
require_relative 'lib/structured_native'
require_relative 'support/llvm_intrinsic_abi'

keep_out = ENV.key?('OUT')
out_dir = File.expand_path(ENV.fetch('OUT') { Dir.mktmpdir('canonical-checked-returns-') })
at_exit { FileUtils.rm_rf(out_dir) unless keep_out }
ENV['OUT'] = out_dir

route = StructuredNative.new('canonical-checked-returns')

dynamic_cases = [
  ['bool', 'true', 'true'],
  ['int', '7', '7'],
  ['float-int', '7.0', '7.0'],
  ['string', "'hello'", 'hello'],
  ['float', '2.5', '2.5']
]

dynamic_cases.each_with_index do |(label, expr, want), index|
  %w[forwarded direct].each do |shape|
    name = "dyn-#{label}-#{index}-#{shape}"
    src_path = File.join(route.out, "#{name}.hey")
    dynamic_fn = "fn dynamic(v, select)\n  if select\n    return v\n  end\n  return nil\nend\n"
    body = if shape == 'forwarded'
      "fn pass_through(v)\n  return v\nend\nprogram\n  says pass_through(dynamic(#{expr}, true))\nend\n"
    else
      "fn pull_value()\n  return dynamic(#{expr}, true)\nend\nprogram\n  says pull_value()\nend\n"
    end
    File.write(src_path, dynamic_fn + body)
    built = route.build(name, src_path)
    abort "#{name}: build failed at #{built[:phase]}: #{built[:log]}" unless built[:ok]
    mod_facts = LlvmIntrinsicAbi.probe_module(File.join(built[:dir], 'program.ll'))
    abort "#{name}: missing main entry" unless mod_facts.fn('main')
    stdout, stderr, status = route.capture([built[:app]], route.clean.merge('HEY_RC_ASSERT' => '1'))
    abort "#{name}: runtime failed (#{status.exitstatus}): #{stderr}" unless status.success?
    abort "#{name}: expected #{(want + "\n").inspect}, got #{stdout.inspect}" unless stdout == want + "\n"
  end
end

{ 'bool' => ['true', 'true'], 'int' => ['7', '7'], 'string' => ["'hello'", 'hello'] }.each do |label, (expr, want)|
  name = "scalar-#{label}"
  src_path = File.join(route.out, "#{name}.hey")
  File.write(src_path, "fn identity(v)\n  return v\nend\nprogram\n  says identity(#{expr})\nend\n")
  stdout, stderr, status = route.run(name, src_path, 'HEY_RC_ASSERT' => '1')
  abort "#{name}: runtime failed (#{status.exitstatus}): #{stderr}" unless status.success?
  abort "#{name}: expected #{(want + "\n").inspect}, got #{stdout.inspect}" unless stdout == want + "\n"
end

# Non-extern return type annotations in user source must be refused at admission.
%w[Bool String].each do |kind|
  name = "annotated-#{kind.downcase}-refused"
  src_path = File.join(route.out, "#{name}.hey")
  File.write(src_path, "fn checked(v) -> #{kind}\n  return v\nend\nprogram\n  says checked(7)\nend\n")
  refused = route.build(name, src_path)
  abort "#{name}: annotated user function was unexpectedly admitted" if refused[:ok]
  abort "#{name}: missing annotation refusal diagnostic: #{refused[:log]}" unless refused[:log].include?('a program does not write types')
end

# Alias-preserving COW collection behavior under both normal and forced-shared execution.
{ 'inplace_acc' => "99\n1\n", 'take_put' => "2\n1\n" }.each do |fixture, expected|
  src_path = File.join(route.root, 'test/fixtures/compiler', "#{fixture}_falsification.hey")
  built = route.build("#{fixture}-cow", src_path)
  abort "#{fixture}: build failed at #{built[:phase]}: #{built[:log]}" unless built[:ok]

  out_normal, err_normal, st_normal = route.capture([built[:app]], route.clean.merge('HEY_RC_ASSERT' => '1'))
  abort "#{fixture}-normal failed: #{err_normal}" unless st_normal.success? && out_normal == expected

  out_shared, err_shared, st_shared = route.capture([built[:app]], route.clean.merge('HEY_RC_ASSERT' => '1', 'HEY_RC_COW_FORCE_SHARED' => '1'))
  abort "#{fixture}-shared failed: #{err_shared}" unless st_shared.success? && out_shared == expected
end

puts "PASS canonical return & COW uniqueness controls"
