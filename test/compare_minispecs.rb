#!/usr/bin/env ruby
# Run the same minispecs, source-loaded, against two trees and compare their
# complete results (exit status, stdout, stderr), with each tree's own paths
# normalized. Prints one line per spec and a summary; writes every capture.
#
#   ruby test/compare_minispecs.rb <baseline-tree> <candidate-tree> <evidence-dir> <spec>...
require 'fileutils'
require 'json'
require_relative 'hey_gate_process'
HEY_RUN_BIN = ENV.fetch('HEY_RUN', File.expand_path('../build/jayotee', __dir__))

baseline, candidate, work = ARGV.shift(3).map { |path| File.expand_path(path) }
specs = ARGV
FileUtils.mkdir_p(work)
run = lambda do |tree, label, spec|
  dir = File.join(work, label, File.basename(spec, '.jyt'))
  FileUtils.mkdir_p(dir)
  env = ENV.to_h.reject { |name, _| name.start_with?('HEY_') }
  ENV.keys.grep(/\AHEY_/).each { |name| env[name] = nil }
  env.merge!('JYT_ROOT' => tree, 'JYT_STDLIB_PATH' => tree + '/stdlib', 'JYT_COMPILER_BUILD_DIR' => dir + '/host-build',
             'JYT_CACHE_HOME' => dir + '/cache', 'JYT_PARSER_CACHE_DIR' => dir + '/parser')
  stdout, stderr, status = JytGateProcess.capture(env, [HEY_RUN_BIN, spec, dir + '/out.ll'], directory: tree, timeout: 600)
  normalize = ->(text) { text.gsub(tree, '<TREE>').gsub(dir, '<WORK>') }
  result = { status: status, stdout: normalize.call(stdout), stderr: normalize.call(stderr) }
  File.write(dir + '/result.json', JSON.pretty_generate(result))
  result
end
rows = specs.map do |spec|
  base = run.call(baseline, 'baseline', spec)
  cand = run.call(candidate, 'candidate', spec)
  same = base == cand
  summary = ->(r) { "exit=#{r[:status]} #{(r[:stdout] + r[:stderr]).lines.grep(/passed|failed|error/).last.to_s.strip}" }
  puts "#{same ? 'same' : 'DIFF'} #{spec} | baseline #{summary.call(base)} | candidate #{summary.call(cand)}"
  $stdout.flush
  { spec: spec, same: same }
end
File.write(File.join(work, 'summary.json'), JSON.pretty_generate(rows))
puts "compared=#{rows.length} different=#{rows.count { |row| !row[:same] }}"
