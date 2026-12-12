# Launcher selection only. The driver's source graph and cache policies are unchanged.
require 'digest'
require 'json'
require 'open3'
require 'rbconfig'

class AdmittedHirCacheTools
  SOURCES = {'driver'=>'hey_selfc.jyt', 'resolver'=>'jyt_resolve_program.jyt', 'pipeline'=>'jyt_selfc_pipeline.jyt'}.freeze
  KEYS = SOURCES.keys.to_h { |role| [role, 'HEY_ADMITTED_CACHE_TOOL_' + role.upcase] }.freeze
  class ConfigurationError < StandardError; end
  attr_reader :mode, :commands

  def initialize(root:, heyc:, environment: ENV)
    configured = KEYS.values.any? { |key| environment.key?(key) }
    @mode = configured ? 'diagnostic-current-tools' : 'source-loaded'
    if configured
      missing = KEYS.values.reject { |key| environment[key] && !environment[key].empty? }
      raise ConfigurationError, 'all three tool paths are required; missing ' + missing.join(', ') unless missing.empty?
      KEYS.each_value do |key|
        path = environment.fetch(key)
        unless path.start_with?('/') && File.file?(path) && File.executable?(path)
          raise ConfigurationError, key + ' must name an absolute executable file'
        end
      end
    end
    @commands = SOURCES.to_h do |role, source|
      [role, configured ? [environment.fetch(KEYS.fetch(role))] : [heyc, root + '/tools/' + source]]
    end
  end

  def tool_hashes
    @commands.to_h do |role, argv|
      path = argv.first
      [role, {path:path, sha256:Digest::SHA256.file(path).hexdigest, command:argv}]
    end
  end

  # A conservative byte envelope, not an import scanner or replacement graph key.
  def self.compiler_inputs(root)
    files, status = Open3.capture2('git', 'ls-files', '-z', '--', 'stdlib', 'compiler', 'runtime', 'tools', 'libexec', 'Makefile', 'VERSION', chdir:root)
    raise 'cannot enumerate compiler source inputs' unless status.success?
    files.split("\0").sort.select { |path| File.file?(root + '/' + path) }.to_h do |path|
      [path, Digest::SHA256.file(root + '/' + path).hexdigest]
    end
  end

  def write_wrapper(path, role, event_log, invocation_log: nil, producer_mode: nil)
    File.write(path, <<~CODE)
      #!#{RbConfig.ruby}
      require 'json'; require 'time'
      command = #{@commands.fetch(role).inspect} + ARGV
      events = #{event_log.inspect}
      record = ->(row) { File.open(events, 'a') { |f| f.flock(File::LOCK_EX); f.puts(JSON.generate(row)) } }
      started = Process.clock_gettime(Process::CLOCK_MONOTONIC)
      base = {role:#{role.inspect}, wrapper_pid:Process.pid, argv:command}
      record.call(base.merge(event:'start', at:Time.now.utc.iso8601(6), monotonic:started))
      # Keep the original resolver invocation counter independent of event metadata.
      invocation_log = #{invocation_log.inspect}
      resolution_call = ARGV.length == 3 && !ARGV.first.start_with?('--')
      File.open(invocation_log, 'a') { |f| f.puts('resolver') } if invocation_log && resolution_call
      child = Process.spawn(*command)
      _, status = Process.wait2(child)
      finished = Process.clock_gettime(Process::CLOCK_MONOTONIC)
      record.call(base.merge(event:'end', at:Time.now.utc.iso8601(6), monotonic:finished, child_pid:child, exit:status.exitstatus, signal:status.termsig, elapsed_seconds:finished-started))
      if status.signaled?
        Signal.trap(status.termsig, 'DEFAULT')
        Process.kill(status.termsig, Process.pid)
      end
      exit(status.exitstatus) unless status.success?
      producer_mode = #{producer_mode.inspect}
      if producer_mode && File.file?(producer_mode) && resolution_call
        if File.read(producer_mode) == 'old-contract'
          path = ARGV.fetch(2)
          record = JSON.parse(File.read(path)); record['version'] = 3
          File.write(path, JSON.generate(record))
        else
          path = ARGV.fetch(2)
          File.unlink(path) if File.exist?(path)
        end
      end
    CODE
    File.chmod(0o755, path)
  end
end
