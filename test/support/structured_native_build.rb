#!/usr/bin/env ruby
# Builds one program on the structured route and decodes what its physical MIR decided for its actors. The route
# itself (emit-hir, lower-mir, annotate-mir, emit-llvm, link-ll) is test/lib/structured_route.sh, the one definition
# every gate uses; this file adds the decoding a Ruby gate needs.
#   OUTPUT                          the native program
#   WORK/<stem>.*                   the route's evidence: .hir, .ordered.json, .physical.json, .ll and a log per phase.
#                                   WORK (default OUTPUT.work; STRUCTURED_WORK for the command line) also holds the
#                                   runtime object link-ll compiles once, so a gate building several programs passes one WORK.
#   OUTPUT.actor_operations.json    one row per actor operation: kind, runtime symbol, whether it supervises
#
#   [PIPELINE=build/hey-selfc-pipeline-product] [TOOLCHAIN=build/hey-toolchain] ruby test/support/structured_native_build.rb SOURCE OUTPUT
#
# PIPELINE is a declared prerequisite of every gate that uses this (make build/hey-selfc-pipeline-product; the
# restructure ratchet builds it first). A refusal at any phase fails the build with that phase named; nothing falls back.
require 'json'; require 'open3'; require 'fileutils'

module StructuredNativeBuild
  ROOT = File.expand_path('../..', __dir__)

  # Returns [ok, failed_phase_or_nil, physical_path_or_message]; on success OUTPUT is the program.
  def self.build(source, output, work: nil, pipeline: ENV.fetch('PIPELINE', ROOT + '/build/hey-selfc-pipeline-product'))
    source = File.expand_path(source); output = File.expand_path(output)
    return [false, 'pipeline', "no pipeline at #{pipeline}; it is a declared prerequisite: make build/hey-selfc-pipeline-product"] unless File.executable?(pipeline)
    work = File.expand_path(work || output + '.work'); FileUtils.mkdir_p(work)
    prefix = work + '/' + File.basename(source, '.hey')
    env = { 'PIPELINE' => File.expand_path(pipeline) }
    stdout, _, status = Open3.capture3(env, 'sh', ROOT + '/test/lib/structured_build.sh', ROOT, source, prefix, chdir: ROOT)
    unless status.success?
      phase = stdout.strip.empty? ? 'route' : stdout.strip
      log = File.exist?("#{prefix}.#{phase}.log") ? File.read("#{prefix}.#{phase}.log") : ''
      return [false, phase, log.lines.reject { |l| l.start_with?('  at ') }.join(' ').strip[0, 400]]
    end
    FileUtils.cp(prefix + '.native', output)
    [true, nil, prefix + '.physical.json']
  end

  # Every record that carries an actor operation also carries the runtime ABI the MIR chose for it.
  def self.actor_operations(physical_path)
    operations = []
    walk = lambda do |node|
      case node
      when Hash
        if node['actor_operation'].is_a?(Hash)
          operation = node['actor_operation']
          operations << { 'kind' => operation['kind'], 'symbol' => node.dig('abi', 'symbol'), 'supervises' => operation.key?('restart_limit'),
                          'actor' => operation['actor_label'], 'line' => operation.dig('origin', 'span', 'line') }
        elsif node['op'] == 32
          sym = node.dig('attributes', 'actor_target') ? 'hey_llvm_actor_spawn_record_values' : 'hey_llvm_actor_spawn_definition_values'
          operations << { 'kind' => 'actor_spawn', 'symbol' => sym, 'supervises' => false,
                          'actor' => node.dig('attributes', 'actor_name'), 'line' => node.dig('origin', 'span', 'line') }
        elsif node['op'] == 33
          sym = node.dig('attributes', 'actor_target') ? 'hey_llvm_actor_supervise_record' : 'hey_llvm_actor_supervise_definition_values'
          operations << { 'kind' => 'actor_supervise', 'symbol' => sym, 'supervises' => true,
                          'actor' => node.dig('attributes', 'actor_name'), 'line' => node.dig('origin', 'span', 'line') }
        end
        node.each_value { |value| walk.(value) }
      when Array then node.each { |value| walk.(value) }
      end
    end
    walk.(JSON.parse(File.read(physical_path)))
    operations
  end
end

if $PROGRAM_NAME == __FILE__
  source, output = ARGV
  abort 'usage: SOURCE OUTPUT' unless output
  ok, phase, detail = StructuredNativeBuild.build(source, output, work: ENV['STRUCTURED_WORK'])
  abort "structured route: #{phase} failed: #{detail}" unless ok
  operations = StructuredNativeBuild.actor_operations(detail)
  File.write(File.expand_path(output) + '.actor_operations.json', JSON.pretty_generate(operations) + "\n")
  puts "structured_native_build=ok output=#{File.expand_path(output)} physical=#{detail} actor_operations=#{operations.length}"
end
