# frozen_string_literal: true

require 'open3'
require 'timeout'

# Capture a gate's argv without a shell. Deadline covers child wait and pipe drain.
# Each call owns a new process group; timeout/interrupt cleanup intentionally
# kills that group, reaps the direct child, and cancels readers without awaiting EOF.
module JytGateProcess
  def self.capture(environment, command, directory:, timeout:, raw: false)
    executable = command.fetch(0)
    Open3.popen3(environment, [executable, executable], *command.drop(1), chdir: directory, pgroup: true) do |input, output, error, child|
      input.close
      stdout = Thread.new { output.read }
      stderr = Thread.new { error.read }
      begin
        status, captured_stdout, captured_stderr = Timeout.timeout(timeout) do
          [child.value, stdout.value, stderr.value]
        end
      rescue Exception # cleanup also owns interrupts after creating a private group
        begin
          Process.kill('KILL', -child.pid)
        rescue Errno::ESRCH
          # The owned process group already exited.
        end
        child.value
        # A descendant may have inherited the pipes after the direct child
        # exited. Never wait for its EOF outside the capture deadline.
        [stdout, stderr].each(&:kill)
        [stdout, stderr].each { |reader| reader.join(0.2) }
        raise
      end
      return [captured_stdout, captured_stderr, status.exitstatus || -status.termsig] if raw
      [captured_stdout.gsub(/\r\n?/, "\n"), captured_stderr.gsub(/\r\n?/, "\n"), status.exitstatus || -status.termsig]
    end
  end
end
