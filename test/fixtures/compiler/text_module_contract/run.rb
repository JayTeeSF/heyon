#!/usr/bin/env ruby
# frozen_string_literal: true
require 'json'
require 'fileutils'
require 'optparse'
require 'timeout'
require 'digest'

# Expected Hey literals live in cases.json. This runner never learns an oracle
# from interpreter output. Failed aggregates are rerun one case at a time.
root = File.expand_path('../../../..', __dir__)
options = { out: File.join(root, 'build/text-module-contract'), group: 16, timeout: 180 }
OptionParser.new do |o|
  o.on('--out DIR') { |v| options[:out] = File.expand_path(v) }
  o.on('--reference-only') { options[:reference] = true }
  o.on('--member NAME') { |v| options[:member] = v }
  o.on('--case PATTERN') { |v| options[:pattern] = Regexp.new(v) }
  o.on('--group-size N', Integer) { |v| options[:group] = v }
  o.on('--timeout SECONDS', Integer) { |v| options[:timeout] = v }
  o.on('--prepare-only') { options[:prepare] = true }
end.parse!
abort 'group size and timeout must be positive' unless options[:group] > 0 && options[:timeout] > 0
# A direct runner invocation must carry the same checkout/cache authority as
# the shell entry point; never let interpreter module caches silently fall back.
cache_base = ENV['XDG_CACHE_HOME'] || File.join(ENV.fetch('HOME'), RUBY_PLATFORM.include?('darwin') ? 'Library/Caches' : '.cache')
cache_home = File.join(cache_base, 'Hey', File.basename(root))
owned_env = {
  'JYT_ROOT' => root, 'JYT_STDLIB_PATH' => File.join(root, 'stdlib'),
  'JYT_COMPILER_BUILD_DIR' => File.join(root, 'build'),
  'JYT_CACHE_HOME' => cache_home,
  'JYT_PARSER_CACHE_DIR' => File.join(cache_home, 'parser'),
  'JYT_RUN_CACHE_DIR' => File.join(cache_home, 'run'),
  'JYT_SOURCE_INDEX_CACHE_DIR' => File.join(cache_home, 'source-index'),
  'JYT_RUNTIME_OBJECT_CACHE_DIR' => File.join(cache_home, 'runtime-objects')
}
owned_env.each do |key, expected|
  abort "Text gate: #{key} must be #{expected}; run test/gate_text_module_contract.sh" unless ENV[key] == expected
end
manifest = JSON.parse(File.read(File.join(__dir__, 'cases.json')))
all = manifest.fetch('cases')
abort 'duplicate case identity' unless all.map { |c| c.fetch('id') }.uniq.length == all.length
members = manifest.fetch('members')
abort 'member inventory must contain exactly 38 unique names' unless members.uniq.length == 38
source_members = File.read(File.join(root, 'stdlib/Text.jyt')).scan(/^  fn ([^(]+)\(/).flatten
abort 'Text source member inventory changed' unless source_members.sort == members.sort
abort 'case/member inventory differs' unless all.map { |c| c.fetch('member') }.uniq.sort == members.sort
members.each do |m|
  rows = all.select { |c| c['member'] == m }
  abort "#{m}: missing baseline or generic Value control" unless rows.any? { |c| c['axis'] == 'baseline' } && rows.any? { |c| c['axis'] == 'dynamic' }
end
all.each do |c|
  abort "#{c['id']}: invalid oracle" unless c['diagnostic'] ? c['expected'].nil? && !c['diagnostic'].empty? : c['expected'].is_a?(String)
end
cases = all.select { |c| (!options[:member] || c['member'] == options[:member]) && (!options[:pattern] || options[:pattern].match?(c['id'])) }
abort 'selection contains no cases' if cases.empty?
FileUtils.mkdir_p(options[:out])
identity_paths = %w[build/jyt-toolchain build/jyt-selfc build/jyt-selfc-pipeline-product bin/jayotee stdlib/Text.jyt stdlib/Result.jyt compiler/generated/runtime_callables.json]
identity = lambda { identity_paths.to_h { |p| [p, File.file?(File.join(root, p)) ? Digest::SHA256.file(File.join(root, p)).hexdigest : nil] } }
starting_identity = identity.call
# No inherited test/falsification switches silently change this gate's contract.
base_env = ENV.to_h.reject { |k, _| k.start_with?('HEY_') }
base_env.merge!(owned_env)
%w[JYT_BUILD_CACHE JYT_BUILD_CACHE_MAX_BYTES].each do |key|
  base_env[key] = ENV[key] if ENV.key?(key)
end
helper = <<~HEY
  import 'stdlib:Text'
  private fn observed(label, value)
    says label
    return value
  end
HEY
source_for = lambda do |rows|
  body = rows.each_with_index.map do |c, i|
    args = c['arguments'].each_with_index.map do |arg, n|
      c['dynamic'] ? "observed('#{c['id']}-arg#{n}', #{arg})" : arg
    end.join(', ')
    call = "#{c['callee'] || 'Text.' + c['member']}(#{args})"
    call = "hex(bytes(#{call}, 'utf-8'))" if c['projection'] == 'utf8_hex'
    if c['diagnostic']
      "  let rejected_#{i} = #{call}\n  says 'UNEXPECTED SUCCESS #{c['id']}'\n"
    else
      "  let actual_#{i} = #{call}\n  if actual_#{i} != #{c.fetch('expected')}\n    fail 'Text contract #{c['id']}'\n  end\n  says 'PASS #{c['id']}'\n"
    end
  end.join
  exposed = rows.map { |c| c['expose'] }.compact.uniq
  prefix = helper.sub("import 'stdlib:Text'", "import 'stdlib:Text'" + (exposed.empty? ? '' : ' exposing: ' + exposed.join(', ')))
  if rows.any? { |c| c['local_shadow'] }
    prefix += "\nprivate fn lower(value)\n  return 'local-' + value\nend\n"
  end
  guards = rows.map { |c| c['guard'] && "  if !(#{c['guard']})\n    fail 'Input construction #{c['id']}'\n  end\n" }.compact.join
  prefix + "\nprogram\n" + guards + body + "end\n"
end
expected_for = lambda do |rows|
  rows.map do |c|
    labels = c['dynamic'] ? c['arguments'].each_index.map { |i| "#{c['id']}-arg#{i}\n" }.join : ''
    labels + (c['diagnostic'] ? '' : "PASS #{c['id']}\n")
  end.join
end
run = lambda do |dir, name, argv, env|
  out = File.join(dir, name + '.stdout'); err = File.join(dir, name + '.stderr')
  pid = Process.spawn(env, *argv, chdir: root, out: out, err: err, pgroup: true, unsetenv_others: true)
  status = nil; timed_out = false
  begin
    Timeout.timeout(options[:timeout]) { _, status = Process.wait2(pid) }
  rescue Timeout::Error
    timed_out = true
    Process.kill('KILL', -pid) rescue nil
    _, status = Process.wait2(pid)
  end
  result = { argv: argv, exit: status.exitstatus, signal: status.termsig, timeout: timed_out,
             stdout: File.binread(out).force_encoding('UTF-8'), stderr: File.binread(err).force_encoding('UTF-8') }
  File.write(File.join(dir, name + '.result.json'), JSON.pretty_generate(result) + "\n")
  result
end
refused = lambda do |r, expected, diagnostic|
  r[:exit] == 70 && !r[:timeout] && !r[:signal] && r[:stdout] == expected && r[:stderr].include?(diagnostic)
end
success = lambda { |r, expected| r[:exit] == 0 && !r[:timeout] && !r[:signal] && r[:stdout] == expected && r[:stderr].empty? }
qualify = lambda do |rows, label|
  dir = File.join(options[:out], label); FileUtils.mkdir_p(dir)
  source = File.join(dir, 'program.jyt'); binary = File.join(dir, 'program')
  File.write(source, source_for.call(rows)); File.write(File.join(dir, 'expected.stdout'), expected_for.call(rows))
  return [true, 'prepared'] if options[:prepare]
  expected = expected_for.call(rows); diagnostic = rows.first['diagnostic']
  errors = []
  r = run.call(dir, 'reference', [File.join(root, 'build/jayotee'), source], base_env)
  good = diagnostic ? refused.call(r, expected, diagnostic) : success.call(r, expected)
  errors << 'reference' unless good
  return [errors.empty?, errors.join(',')] if options[:reference]
  # Remove all candidate artifacts so failed builds cannot inherit prior success.
  [binary, binary + '.ll'].each { |p| FileUtils.rm_f(p) }
  build = run.call(dir, 'build', [File.join(root, 'bin/jayotee'), 'build', '--keep-ir', source, '-o', binary], base_env)
  if build[:exit] != 0 || build[:signal] || build[:timeout]
    semantic_refusal = diagnostic && !build[:signal] && !build[:timeout] &&
      (build[:stdout] + build[:stderr]).include?(diagnostic) && !File.exist?(binary) && !File.exist?(binary + '.ll')
    errors << 'public-build' unless semantic_refusal
  elsif !File.executable?(binary)
    errors << 'missing-public-artifact'
  else
    r = run.call(dir, 'product', [binary], base_env)
    good = diagnostic ? refused.call(r, expected, diagnostic) : success.call(r, expected)
    errors << 'product' unless good
  end
  [errors.empty?, errors.join(',')]
end
results = []
aggregate_failures = []
valid, invalid = cases.partition { |c| !c['diagnostic'] }
valid.each_slice(options[:group]).with_index do |group, i|
  ok, detail = qualify.call(group, "valid-group-#{i}")
  if ok
    group.each { |c| results << { id: c['id'], member: c['member'], ok: true, detail: detail } }
  else
    aggregate_failures << { group: i, cases: group.map { |c| c['id'] }, detail: detail }
    warn "Text aggregate #{i}: #{detail}; isolating #{group.length} members/cases"
    group.each do |c|
      passed, why = qualify.call([c], c['id'])
      results << { id: c['id'], member: c['member'], ok: passed, detail: why }
      puts "#{passed ? 'PASS' : 'FAIL'} #{c['id']} #{why}"
    end
  end
end
invalid.each do |c|
  ok, detail = qualify.call([c], c['id'])
  results << { id: c['id'], member: c['member'], ok: ok, detail: detail }
  puts "#{options[:prepare] ? 'PREPARED' : ok ? 'PASS' : 'FAIL'} #{c['id']} #{detail}"
end
ending_identity = identity.call
identity_changed = starting_identity != ending_identity
warn 'Text qualification inputs changed during execution' if identity_changed
full = cases.length == all.length && !options[:reference] && !options[:prepare]
report = { schema: 1, cases_sha256: Digest::SHA256.file(File.join(__dir__, 'cases.json')).hexdigest,
  release_gate: full, starting_identity: starting_identity, ending_identity: ending_identity, mode: options[:prepare] ? 'prepared' : options[:reference] ? 'reference-only' : 'public-product',
  inventory_members: members.length, covered_members: cases.map { |c| c['member'] }.uniq.length,
  selected_cases: cases.length, qualified: full && !identity_changed && aggregate_failures.empty? && results.all? { |r| r[:ok] }, passed: results.count { |r| r[:ok] }, failed: results.count { |r| !r[:ok] } + aggregate_failures.length + (identity_changed ? 1 : 0), aggregate_failures: aggregate_failures, results: results }
File.write(File.join(options[:out], 'report.json'), JSON.pretty_generate(report) + "\n")
puts "Text contract #{report[:mode]} members=#{report[:covered_members]}/#{members.length} cases=#{cases.length} passed=#{report[:passed]} failed=#{report[:failed]} release_gate=#{full}"
exit(report[:failed] == 0 ? 0 : 1)
