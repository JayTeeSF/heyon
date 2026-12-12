# frozen_string_literal: true
# Thin Ruby test-harness adapter over pure-Hey tools/llvm_header_abi.jyt.
require 'fileutils'
require 'json'
require 'open3'
require 'tmpdir'

class LlvmHeaderAbi
  class Mismatch < StandardError; end

  ROOT = File.expand_path('../..', __dir__)
  TOOL = File.join(ROOT, 'tools/llvm_header_abi.jyt')

  def self.hey_bin
    cand = File.join(ROOT, 'build/jayotee')
    return cand if File.executable?(cand)
    File.join(ROOT, 'bin/jayotee')
  end

  def self.declaration_abi_from_ir(ir_text, name = nil, work: nil)
    runner = lambda do |dir|
      FileUtils.mkdir_p(dir)
      ir_file = File.join(dir, 'decl-abi-input.ll')
      File.binwrite(ir_file, ir_text)
      cmd = [hey_bin, TOOL, '--decl-abi', ir_file, '--work', dir]
      cmd.push('--name', name) if name
      out, err, status = Open3.capture3(*cmd)
      raise Mismatch, err.strip.empty? ? 'header ABI check failed' : err.strip unless status.success?
      JSON.parse(out)
    end
    return runner.call(work) if work
    Dir.mktmpdir('header-abi-ir-', &runner)
  rescue JSON::ParserError => error
    raise Mismatch, error.message
  end

  def initialize(root:, work:)
    @root, @work, @serial = root, work, 0
  end

  def verify(text)
    @serial += 1
    FileUtils.mkdir_p(@work)
    ir_file = File.join(@work, "header-abi-input-#{@serial}.ll")
    File.binwrite(ir_file, text)
    cmd = [self.class.hey_bin, TOOL, '--verify', ir_file, '--root', @root, '--work', @work, '--serial', @serial.to_s]
    _out, err, status = Open3.capture3(*cmd)
    raise Mismatch, err.strip.empty? ? 'header ABI verify failed' : err.strip unless status.success?
    true
  end
end
