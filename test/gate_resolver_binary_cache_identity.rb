#!/usr/bin/env ruby
# The selected resolver's bytes identify derived HIR/MIR. Wrapper comments
# change executable identity; relocating identical bytes must retain a hit.
require 'tmpdir'
require 'fileutils'
require 'shellwords'
require_relative 'hey_gate_process'

ROOT = File.realpath(File.join(__dir__, '..'))
def resolved(path)
  File.realpath(path)
rescue Errno::ENOENT
  File.expand_path(path)
end
DRIVER = resolved(ENV.fetch('HEY_TEST_SELFC', File.join(ROOT, 'build/hey-selfc')))
RESOLVER = resolved(ENV.fetch('HEY_TEST_RESOLVER', File.join(ROOT, 'build/hey-resolve')))
PIPELINE = resolved(ENV.fetch('HEY_TEST_PIPELINE', File.join(ROOT, 'build/hey-selfc-pipeline-product')))
[DRIVER, RESOLVER, PIPELINE].each do |executable|
  abort "missing test prerequisite executable: #{executable}" unless File.file?(executable) && File.executable?(executable)
end

work_root = ENV.fetch('HEY_TEST_CACHE_WORK_ROOT', File.join(ROOT, 'build'))
FileUtils.mkdir_p(work_root)
source = ENV.fetch('HEY_TEST_CACHE_SOURCE', File.join(ROOT, 'specs/language/000_core_smoke.hey'))
Dir.mktmpdir('resolver-binary-cache-', work_root) do |out|
  wrapper = File.join(out, 'selected-resolver')
  write_wrapper = lambda do |label|
    File.write(wrapper, "#!/bin/sh\n# resolver identity #{label}\nexec #{Shellwords.escape(RESOLVER)} \"$@\"\n")
    File.chmod(0o755, wrapper)
  end
  environment = ENV.to_h.merge(
    'HEY_ROOT' => ROOT, 'HEY_STDLIB_PATH' => File.join(ROOT, 'stdlib'),
    'HEY_COMPILER_BUILD_DIR' => File.join(out, 'compiler'), 'HEY_CACHE_HOME' => File.join(out, 'cache'),
    'HEY_PARSER_CACHE_DIR' => File.join(out, 'parser'), 'HEY_COMPILER_SIDECAR_DIR' => File.join(out, 'sidecars'),
    'HEY_SELFC_BOOTSTRAP_PIPELINE' => PIPELINE
  )
  emit = lambda do |label, resolver|
    target = File.join(out, label + '.hir')
    stdout, stderr, status = HeyGateProcess.capture(
      environment.merge('HEY_SELFC_RESOLVER' => resolver),
      [DRIVER, '--emit-hir', source, '-o', target],
      directory: ROOT, timeout: 60
    )
    File.write(File.join(out, label + '.log'), stdout + stderr)
    abort(stdout + stderr) unless status.zero?
    keys = stdout.lines.filter_map { |line| line.chomp.split('=', 2)[1] if line.start_with?('selfhost_sidecar_key=') }
    raise 'driver must publish one cache identity and HIR' unless keys.length == 1 && File.file?(target)
    [keys[0], File.read(target)]
  end
  write_wrapper.call('A')
  first = emit.call('first', wrapper)
  warm = emit.call('warm', wrapper)
  raise 'identical selected resolver must keep its warm HIR identity' unless first == warm
  write_wrapper.call('B')
  changed = emit.call('changed', wrapper)
  raise 'changed resolver executable reused stale HIR cache identity' unless first[0] != changed[0]
  raise 'wrapper identity must not change program semantics' unless first[1] == changed[1]
  relocated = File.join(out, 'identical-relocated-resolver')
  FileUtils.cp(wrapper, relocated, preserve: true)
  moved = emit.call('relocated', relocated)
  raise 'resolver location must not replace content identity' unless changed == moved
  puts 'resolver_binary_cache_identity=PASS changed-bytes=miss identical-bytes=hit relocation=hit HIR=equal'
end
