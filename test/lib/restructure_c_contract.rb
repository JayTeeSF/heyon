#!/usr/bin/env ruby
# frozen_string_literal: true
# encoding: UTF-8

require 'fileutils'
require 'open3'
require 'optparse'
require 'pathname'
require 'shellwords'

DEFAULT_CFLAGS = '-O0 -g -Wall -Wextra -Werror -std=c11 -pthread'

options = {
  root: Pathname(__dir__).join('../..').expand_path,
  includes: [],
  defines: [],
  sources: [],
  objects: [],
  libraries: []
}

OptionParser.new do |parser|
  parser.banner = 'Usage: restructure_c_contract.rb --name NAME --output PATH [inputs]'
  parser.on('--root PATH') { |value| options[:root] = Pathname(value).expand_path }
  parser.on('--name NAME') { |value| options[:name] = value }
  parser.on('--output PATH') { |value| options[:output] = Pathname(value) }
  parser.on('--include PATH') { |value| options[:includes] << value }
  parser.on('--define VALUE') { |value| options[:defines] << value }
  parser.on('--source PATH') { |value| options[:sources] << value }
  parser.on('--object PATH') { |value| options[:objects] << value }
  parser.on('--library VALUE') { |value| options[:libraries] << value }
end.parse!

%i[name output].each do |key|
  abort "missing --#{key}" unless options[key]
end
abort 'at least one --source is required' if options[:sources].empty?

root = options.fetch(:root)
output = options.fetch(:output)
output = root.join(output) unless output.absolute?
log_dir = output.dirname
FileUtils.mkdir_p(log_dir)

resolve = lambda do |value|
  path = Pathname(value)
  path.absolute? ? path.to_s : root.join(path).to_s
end

compiler = Shellwords.split(ENV.fetch('CC', 'cc'))
abort 'CC resolved to an empty command' if compiler.empty?
cflags = Shellwords.split(ENV.fetch('JYT_CFLAGS', ENV.fetch('JYT_DEBUG_CFLAGS', DEFAULT_CFLAGS)))
tls_cflags = Shellwords.split(ENV.fetch('JYT_TLS_CFLAGS', ''))

tls_libs = if ENV.key?('JYT_TLS_LIBS')
  Shellwords.split(ENV.fetch('JYT_TLS_LIBS'))
else
  stdout, stderr, status = Open3.capture3(
    root.join('bin/subcmds/jayotee-openssl-flags').to_s,
    'libs',
    chdir: root.to_s
  )
  unless status.success?
    warn stderr unless stderr.empty?
    abort 'failed to resolve TLS linker flags through bin/subcmds/jayotee-openssl-flags'
  end
  Shellwords.split(stdout)
end

native_loader_libs = if ENV.key?('JYT_NATIVE_LOADER_LIBS')
  Shellwords.split(ENV.fetch('JYT_NATIVE_LOADER_LIBS'))
elsif RUBY_PLATFORM.include?('linux')
  ['-ldl']
else
  []
end

command = compiler + cflags + tls_cflags
command.concat(options.fetch(:defines).map { |value| "-D#{value}" })
command.concat(options.fetch(:includes).map { |value| "-I#{resolve.call(value)}" })
command.concat(options.fetch(:sources).map { |value| resolve.call(value) })
command.concat(options.fetch(:objects).map { |value| resolve.call(value) })
command.concat(tls_libs)
command.concat(native_loader_libs)
command.concat(options.fetch(:libraries))
command.concat(['-o', output.to_s])

command_path = log_dir.join("#{options.fetch(:name)}.command.txt")
stdout_path = log_dir.join("#{options.fetch(:name)}.stdout.log")
stderr_path = log_dir.join("#{options.fetch(:name)}.stderr.log")
command_path.binwrite(Shellwords.join(command) + "\n")

status = nil
File.open(stdout_path, 'wb') do |stdout_file|
  File.open(stderr_path, 'wb') do |stderr_file|
    pid = Process.spawn(*command, chdir: root.to_s, out: stdout_file, err: stderr_file)
    _, status = Process.wait2(pid)
  end
end

unless status.success?
  warn "C contract compile/link failed: #{options.fetch(:name)}"
  warn "command: #{command_path.binread.strip}"
  stdout = stdout_path.binread
  stderr = stderr_path.binread
  warn "--- stdout ---\n#{stdout}" unless stdout.empty?
  warn "--- stderr ---\n#{stderr}" unless stderr.empty?
  exit status.exitstatus || 1
end

puts "compiled_contract=#{options.fetch(:name)} output=#{output}"
puts "compile_command_log=#{command_path}"
