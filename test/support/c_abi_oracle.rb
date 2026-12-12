# frozen_string_literal: true
# The C-side ABI oracle a gate uses instead of grepping clang's LLVM text for a declaration's lowering.
#
# A gate that asks "is this runtime entry's result a fixed 64-bit integer on every target" or "is its
# count parameter a C long (32 bits on Windows, 64 elsewhere)" asks clang's own declaration types through
# test/support/c_abi_types.rb (clang -ast-dump=json plus -dM -E widths, schema hey-c-abi-types-v1) over
# the REAL runtime header, per target. No prototype is copied out of the header by hand and no IR text
# is read. Cross targets whose C library is absent parse with two stub headers (setjmp.h, string.h) that
# stand in only for what the runtime header includes; the runtime's own types come from the header.
#
# Every assertion carries its own RED control: the same predicate is applied to a copy of the type in
# which the asserted property is changed (bits, kind), and the assertion refuses if that copy still
# passes, so a predicate that stopped discriminating cannot pass a gate.
require 'fileutils'
require 'json'
require File.expand_path('c_abi_types', __dir__)

module CAbiOracle
  # The Hey targets every runtime declaration is checked on (the C-side half of the ABI conformance).
  TARGETS = %w[arm64-apple-darwin aarch64-unknown-linux-gnu x86_64-unknown-linux-gnu x86_64-pc-windows-msvc].freeze
  class Failed < StandardError; end

  module_function

  def stubs(out)
    dir = File.join(out, 'c-abi-stub')
    FileUtils.mkdir_p(dir)
    File.write(File.join(dir, 'setjmp.h'), "typedef long jmp_buf[64];\nint setjmp(jmp_buf);\nvoid longjmp(jmp_buf, int);\n")
    File.write(File.join(dir, 'string.h'), "void *memcpy(void *, const void *, __SIZE_TYPE__);\nvoid *memset(void *, int, __SIZE_TYPE__);\nint memcmp(const void *, const void *, __SIZE_TYPE__);\n")
    dir
  end

  # The runtime header's declarations on TARGET, validated. `out` receives the stub headers and the record.
  def describe(target, root:, out:, cc: ENV.fetch('JYT_LLVM_CC', 'clang'), header: 'runtime/jyt_runtime.h')
    record = CAbiTypes.describe(cc: cc, target: target, header: File.join(root, header),
                                includes: [File.join(root, 'runtime'), File.join(root, 'compiler/generated')],
                                flags: ['-nostdlibinc', '-isystem', stubs(out)])
    CAbiTypes.validate!(record)
    FileUtils.mkdir_p(out)
    File.write(File.join(out, "c-abi-#{target}.json"), JSON.pretty_generate(record) + "\n")
    record
  end

  def function(record, name)
    record.fetch('functions').fetch(name) { raise Failed, "#{record['target']}: #{name} is not declared by the runtime header" }
  end

  # The TYPE record at WHERE: :result, or a parameter index.
  def type_at(record, name, where)
    row = function(record, name)
    return row.fetch('result') if where == :result
    row.fetch('parameters').fetch(where) { raise Failed, "#{record['target']}: #{name} has no parameter #{where}" }
  end

  def c_long_bits(record)
    record.fetch('sizes').fetch('long') * 8
  end

  def integer!(record, name, where, bits:, label: nil)
    type = type_at(record, name, where)
    ok = ->(t) { t['kind'] == 'integer' && t['bits'] == bits }
    raise Failed, "#{label || name}: #{record['target']} #{where} is #{type.inspect}, not a #{bits}-bit integer" unless ok.call(type)
    red!(name, where) if ok.call(type.merge('bits' => bits * 2)) || ok.call(type.merge('kind' => 'pointer'))
    type
  end

  def pointer!(record, name, where, label: nil)
    type = type_at(record, name, where)
    ok = ->(t) { %w[pointer function_pointer].include?(t['kind']) }
    raise Failed, "#{label || name}: #{record['target']} #{where} is #{type.inspect}, not a pointer" unless ok.call(type)
    red!(name, where) if ok.call(type.merge('kind' => 'integer'))
    type
  end

  def float!(record, name, where, bits:, label: nil)
    type = type_at(record, name, where)
    ok = ->(t) { t['kind'] == 'float' && t['bits'] == bits }
    raise Failed, "#{label || name}: #{record['target']} #{where} is #{type.inspect}, not a #{bits}-bit float" unless ok.call(type)
    red!(name, where) if ok.call(type.merge('bits' => bits * 2))
    type
  end

  # A C `long` count parameter: 32 bits on Windows targets, 64 elsewhere, and clang's own width agrees.
  def c_long!(record, name, where, label: nil)
    expected = record.fetch('target').include?('windows') ? 32 : 64
    raise Failed, "#{record['target']}: clang says long is #{c_long_bits(record)} bits, expected #{expected}" unless c_long_bits(record) == expected
    integer!(record, name, where, bits: expected, label: label)
  end

  def red!(name, where)
    raise Failed, "RED control: the #{name} #{where} predicate does not discriminate"
  end
end
