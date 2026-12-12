#!/usr/bin/env ruby
# frozen_string_literal: true
# Canonical native JSON stringify: scalar types round-trip with exact representations,
# and non-finite float values fail closed on both ordinary `hey build` and the Pure-IR pipeline.
require 'fileutils'
require 'json'
require 'open3'
require 'tmpdir'
require_relative 'lib/structured_native'
require_relative 'support/llvm_intrinsic_abi'

keep_out = ENV.key?('OUT')
out_dir = File.expand_path(ENV.fetch('OUT') { Dir.mktmpdir('canonical-json-stringify-') })
at_exit { FileUtils.rm_rf(out_dir) unless keep_out }
ENV['OUT'] = out_dir

route = StructuredNative.new('canonical-json-stringify')
hey_bin = File.join(route.root, 'bin/jayotee')
abort "missing #{hey_bin} (run make)" unless File.executable?(hey_bin)

cases = [
  ['scalars', 'json_scalar_stringify.jyt', "42\n0.1\ntrue\n\"hello\"\n{\"name\":\"Ada\"}\n", nil, true],
  ['nonfinite', 'json_nonfinite_rejected.jyt', '', /JSON cannot encode a non-finite float|JSON float out of range|infinity or NaN; Hey Floats are always finite/, false]
]

cases.each do |name, fixture, expected_out, expected_err, should_succeed|
  source = File.join(route.root, 'test/fixtures/compiler', fixture)

  # 1. Ordinary `hey build` product path
  ordinary_bin = File.join(route.out, "#{name}-ordinary.native")
  b_out, b_err, b_st = route.capture([hey_bin, 'build', source, '-o', ordinary_bin])
  abort "#{name}-ordinary-build failed: #{b_out}#{b_err}" unless b_st.success?

  r_out, r_err, r_st = route.capture([ordinary_bin], route.clean.merge('JYT_RC_ASSERT' => '1'))
  if should_succeed
    abort "#{name}-ordinary-native failed (#{r_st.exitstatus}): #{r_err}" unless r_st.success?
    abort "#{name}-ordinary-native stdout mismatch: #{r_out.inspect}" unless r_out == expected_out
  else
    abort "#{name}-ordinary-native unexpectedly succeeded" if r_st.success?
    abort "#{name}-ordinary-native stdout not empty: #{r_out.inspect}" unless r_out.empty?
    abort "#{name}-ordinary-native stderr mismatch: #{r_err.inspect}" unless expected_err.match?(r_err)
  end

  # 2. Structured Pure-IR pipeline + LLVM-C module verification + independent link
  built = route.build(name, source)
  abort "#{name}-pipeline failed at #{built[:phase]}: #{built[:log]}" unless built[:ok]
  ir_file = File.join(built[:dir], 'program.ll')
  mod_facts = LlvmIntrinsicAbi.probe_module(ir_file)
  abort "#{name}-pipeline missing main entry in LLVM module" unless mod_facts.fn('main')

  p_out, p_err, p_st = route.capture([built[:app]], route.clean.merge('JYT_RC_ASSERT' => '1'))
  if should_succeed
    abort "#{name}-pipeline-native failed (#{p_st.exitstatus}): #{p_err}" unless p_st.success?
    abort "#{name}-pipeline-native stdout mismatch: #{p_out.inspect}" unless p_out == expected_out
  else
    abort "#{name}-pipeline-native unexpectedly succeeded" if p_st.success?
    abort "#{name}-pipeline-native stdout not empty: #{p_out.inspect}" unless p_out.empty?
    abort "#{name}-pipeline-native stderr mismatch: #{p_err.inspect}" unless expected_err.match?(p_err)
  end

  # 3. RED control: corrupted MIR without targets must be refused by verify-mir and emit-llvm
  verified_path = File.join(built[:dir], 'program.verified')
  corrupted = JSON.parse(File.read(verified_path), max_nesting: false)
  corrupted.delete('targets')
  corrupted.delete('executable_verified')
  bad_mir = File.join(route.out, "#{name}-missing-targets.mir")
  bad_ll = File.join(route.out, "#{name}-missing-targets.ll")
  sentinel = "previous complete output\n"
  File.write(bad_mir, JSON.generate(corrupted))
  File.write(bad_ll, sentinel)
  _, _, v_st = route.phase('verify-mir', bad_mir, File.join(route.out, "#{name}-rejected.verified"))
  abort "#{name}: verify-mir accepted MIR without targets" if v_st.success?
  _, _, e_st = route.phase('emit-llvm', bad_mir, bad_ll)
  abort "#{name}: emit-llvm accepted MIR without targets" if e_st.success?
  abort "#{name}: rejected emit-llvm overwrote sentinel output" unless File.binread(bad_ll) == sentinel
end

puts "PASS canonical JSON stringify native + Pure-IR controls"
