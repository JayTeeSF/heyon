# frozen_string_literal: true

require 'digest'
require 'fileutils'
require 'json'
require 'open3'
require 'pathname'
require 'shellwords'
require 'tmpdir'
require 'minitest/test'

module RealIrChecks
  ROOT = Pathname(__dir__).join('../..').expand_path
  class << self
    attr_reader :output_dir, :frontend

    def configure(options)
      @output_dir = Pathname(options[:output_dir] || ROOT.join('build/check-real-ir')).expand_path
      FileUtils.mkdir_p(@output_dir)
      @frontend = Pathname(options[:frontend] || ROOT.join('bin/jayotee')).expand_path
    end

    # All child commands begin without inherited compiler switches/caches.
    # Callers can supply explicit task-local switches after that boundary.
    def run(label, command, cwd: ROOT, timeout: 120, env: {})
      child_env = ENV.keys.grep(/^HEY_/).to_h { |key| [key, nil] }.merge(env)
      started = Process.clock_gettime(Process::CLOCK_MONOTONIC)
      timed_out = false
      stdout = stderr = status = nil
      pid = nil
      Open3.popen3(child_env, *command, chdir: cwd.to_s) do |input, out, err, thread|
        input.close
        pid = thread.pid
        readers = [Thread.new { out.read }, Thread.new { err.read }]
        unless thread.join(timeout)
          timed_out = true
          Process.kill('TERM', pid)
          Process.kill('KILL', pid) unless thread.join(2)
        end
        status = thread.value
        stdout, stderr = readers.map(&:value)
      end
      receipt = {
        command: command, cwd: cwd.to_s, pid: pid,
        exit_code: status.exitstatus, signal: status.termsig, timed_out: timed_out,
        elapsed_seconds: Process.clock_gettime(Process::CLOCK_MONOTONIC) - started,
        stdout_sha256: Digest::SHA256.hexdigest(stdout), stderr_sha256: Digest::SHA256.hexdigest(stderr),
        executable_sha256: File.file?(command[0]) ? Digest::SHA256.file(command[0]).hexdigest : nil
      }
      stem = output_dir.join(label)
      File.write("#{stem}.stdout", stdout)
      File.write("#{stem}.stderr", stderr)
      File.write("#{stem}.json", JSON.pretty_generate(receipt) + "\n")
      [stdout, stderr, status, receipt]
    end

    def syntax_trees(label, paths, modes: [])
      abort "missing test frontend: #{frontend}; supply --frontend PATH" unless frontend.file?
      abort 'missing build/jyt-selfc; run make build/jyt-selfc' unless ROOT.join('build/jyt-selfc').file?
      raise @syntax_build_failure if @syntax_build_failure
      unless @syntax_reader
        reader = output_dir.join('syntax-admission')
        _, stderr, status = run('syntax-admission-build', [frontend.to_s, 'build', ROOT.join('test/support/real_ir_syntax.jyt').to_s, '-o', reader.to_s])
        unless status.success?
          @syntax_build_failure = "test admission build (bin/jayotee build) failed: #{stderr}"
          raise @syntax_build_failure
        end
        @syntax_reader = reader
      end
      stdout, stderr, status = run(label, [@syntax_reader.to_s, *modes, *paths.map(&:to_s)])
      raise "syntax admission failed: #{stderr}" unless status.success?
      trees = stdout.lines.map { |line| JSON.parse(line, max_nesting: false) }
      raise "syntax admission returned #{trees.length} trees for #{paths.length} units" unless trees.length == paths.length
      trees
    end
  end
end
