# frozen_string_literal: true
# Thin Ruby test-harness adapter over pure-Hey tools/llvm_intrinsic_abi.hey.
require 'fileutils'
require 'json'
require 'open3'
require 'tmpdir'

class LlvmIntrinsicAbi
  class Invalid < StandardError; end
  class Unavailable < Invalid; end

  ROOT = File.expand_path('../..', __dir__)
  TOOL = File.join(ROOT, 'tools/llvm_intrinsic_abi.hey')

  def self.hey_bin
    roots = [ROOT]
    roots << File.expand_path(ENV['HEY_ROOT']) if ENV['HEY_ROOT'] && !ENV['HEY_ROOT'].empty?
    roots.uniq.each do |r|
      [File.join(r, 'build/heyon'), File.join(r, 'bin/heyon')].each do |cand|
        return cand if File.executable?(cand)
      end
    end
    File.join(ROOT, 'bin/heyon')
  end

  class FunctionFacts
    attr_reader :raw

    def initialize(raw)
      @raw = raw
    end

    def name = @raw.fetch('name')
    def linkage = @raw.fetch('linkage', 'external')
    def used? = @raw['used'] == true
    def return_type = @raw.fetch('return_type')
    def params = @raw.fetch('params', [])
    def param_types = params.map { |p| p.fetch('type') }
    def fn_attributes = @raw.fetch('fn_attributes', [])
    def return_attributes = @raw.fetch('return_attributes', [])

    def signature?(*expected_params, returns:)
      return_type == returns && param_types == expected_params
    end

    def param_attr?(index, attr_name, value: nil, type_includes: nil)
      param = params[index]
      return false unless param
      param.fetch('attributes', []).any? do |a|
        a['name'] == attr_name &&
          (value.nil? || a['value'] == value) &&
          (type_includes.nil? || a['type'].to_s.include?(type_includes))
      end
    end

    def sret?(index = 0, align: nil, type_includes: nil)
      param_attr?(index, 'sret', type_includes: type_includes) &&
        (align.nil? || param_attr?(index, 'align', value: align))
    end

    def any_sret?
      params.each_index.any? { |i| param_attr?(i, 'sret') }
    end

    def fn_attr?(attr_name, memory_mode: nil)
      fn_attributes.any? do |a|
        a['name'] == attr_name && (memory_mode.nil? || a['memory_mode'] == memory_mode)
      end
    end

    def calls = @raw.fetch('calls', [])
    def called_symbols = calls.map { |c| c['callee'].to_s }.reject(&:empty?).uniq

    def calls?(callee, tail: nil, return_type: nil, sret_align: nil, sret_type_includes: nil)
      calls.any? do |c|
        p0_attrs = c.fetch('param0_attributes', [])
        sret_ok = if sret_align || sret_type_includes
                    p0_attrs.any? { |a| a['name'] == 'sret' && (sret_type_includes.nil? || a['type'].to_s.include?(sret_type_includes)) } &&
                      (sret_align.nil? || p0_attrs.any? { |a| a['name'] == 'align' && a['value'] == sret_align })
                  else
                    true
                  end
        c['callee'] == callee &&
          (tail.nil? || c['tail'] == tail) &&
          (return_type.nil? || c['return_type'] == return_type) &&
          sret_ok
      end
    end

    def icmps = @raw.fetch('icmps', [])

    def icmp?(predicate, type = nil)
      icmps.any? { |ic| ic['predicate'] == predicate && (type.nil? || ic['type'] == type) }
    end

    def insts = @raw.fetch('insts', [])

    def inst?(op, type: nil, from: nil, to: nil, align: nil, allocated_type_includes: nil)
      insts.any? do |ins|
        ins['op'] == op &&
          (type.nil? || ins['type'] == type) &&
          (from.nil? || ins['from'] == from) &&
          (to.nil? || ins['to'] == to) &&
          (align.nil? || ins['align'] == align) &&
          (allocated_type_includes.nil? || ins['allocated_type'].to_s.include?(allocated_type_includes))
      end
    end
  end

  class ModuleFacts
    attr_reader :raw, :decls, :defs

    def initialize(raw)
      @raw = raw
      @decls = raw.fetch('declarations', []).map { |d| FunctionFacts.new(d) }
      @defs = raw.fetch('definitions', []).map { |d| FunctionFacts.new(d) }
      @decl_map = @decls.to_h { |d| [d.name, d] }
      @def_map = @defs.to_h { |d| [d.name, d] }
    end

    def target_triple = @raw.fetch('target_triple', '')
    def data_layout = @raw.fetch('data_layout', '')
    def globals = @raw.fetch('globals', [])
    def decl(name) = @decl_map[name]
    def fn(name) = @def_map[name]
    def symbol_names = (@decls.map(&:name) + @defs.map(&:name) + globals).uniq
    def called_symbols = @defs.flat_map(&:called_symbols).uniq
    def calls?(callee, **kwargs) = @defs.any? { |f| f.calls?(callee, **kwargs) }
    def inst?(op, **kwargs) = @defs.any? { |f| f.inst?(op, **kwargs) }
  end

  def self.default_work_dir
    if @default_work_dir.nil? || !File.directory?(@default_work_dir)
      dir = Dir.mktmpdir('hey-llvm-abi-probe-')
      @default_work_dir = dir
      at_exit { FileUtils.rm_rf(dir) }
    end
    @default_work_dir
  end

  def self.probe_module(path, work: nil)
    parsed = new(work: work || default_work_dir).inspect_file(path).fetch(:parsed)
    ModuleFacts.new(parsed)
  end

  def initialize(work:)
    @work = work
  end

  def run_tool(*args)
    out, err, status = Open3.capture3(self.class.hey_bin, TOOL, *args, '--work', @work)
    unless status.success?
      msg = err.strip.empty? ? 'LLVM intrinsic verifier failed' : err.strip
      raise Unavailable, msg if status.exitstatus == 2 || msg.include?('NOT RUN')
      raise Invalid, msg
    end
    out
  end

  def inspect_file(path)
    out = run_tool('--inspect', path)
    {parsed: JSON.parse(out)}
  rescue JSON::ParserError => error
    raise Invalid, "invalid LLVM intrinsic witness JSON: #{error.message}"
  end

  def referenced_ir_file(path)
    run_tool('--referenced-ir', path)
  end

  def verify(text)
    FileUtils.mkdir_p(@work)
    path = File.join(@work, 'intrinsic-input.ll')
    File.binwrite(path, text)
    JSON.parse(run_tool('--verify', path))
  rescue JSON::ParserError => error
    raise Invalid, "invalid LLVM intrinsic witness JSON: #{error.message}"
  end
end
