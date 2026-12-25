require 'json'

# Gate-only resource accounting. A failed child cannot contribute a peak.
module OwnershipResourceMeasurement
  class Error < StandardError; end

  def self.time_flag(platform)
    return '-l' if platform.include?('darwin')
    return '-v' if platform.include?('linux')
    raise Error, "unsupported resource-accounting platform: #{platform}"
  end

  def self.parse_peak(text, platform)
    pattern = time_flag(platform) == '-l' ? /^\s*(\d+)\s+maximum resident set size\s*$/ : /^\s*Maximum resident set size \(kbytes\):\s*(\d+)\s*$/
    values = text.scan(pattern)
    raise Error, 'expected exactly one integer maximum RSS measurement' unless values.size == 1
    Integer(values.fetch(0).fetch(0)) * (time_flag(platform) == '-v' ? 1024 : 1)
  end

  def self.measure(command:, log:, env: {}, platform: RUBY_PLATFORM, time_tool: '/usr/bin/time')
    argv = [time_tool, time_flag(platform), *command]
    pid = Process.spawn({'LC_ALL' => 'C'}.merge(env), *argv, out: File::NULL, err: log)
    status = Process.wait2(pid).last
    receipt = {pid: pid, platform: platform, command: argv, exitstatus: status.exitstatus, termsig: status.termsig}
    File.write(log + '.json', JSON.pretty_generate(receipt) + "\n")
    raise Error, "resource-accounting command failed (exit=#{status.exitstatus}, signal=#{status.termsig}); see #{log}" unless status.success?
    peak = parse_peak(File.read(log), platform)
    receipt[:peak_bytes] = peak
    File.write(log + '.json', JSON.pretty_generate(receipt) + "\n")
    peak
  end
end

if $PROGRAM_NAME == __FILE__
  begin
    log, binary, assignment = ARGV
    raise OwnershipResourceMeasurement::Error, 'usage: ownership_resource_measurement.rb LOG BINARY [NAME=VALUE]' unless (2..3).cover?(ARGV.size)
    env = {}
    unless assignment.nil? || assignment.empty?
      match = assignment.match(/\A([A-Za-z_][A-Za-z_0-9]*)=(.*)\z/)
      raise OwnershipResourceMeasurement::Error, 'invalid measurement environment assignment' unless match
      env[match[1]] = match[2]
    end
    puts OwnershipResourceMeasurement.measure(command: [binary], log: log, env: env)
  rescue OwnershipResourceMeasurement::Error, SystemCallError => error
    warn error.message
    exit 1
  end
end
