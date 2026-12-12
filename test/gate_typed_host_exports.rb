#!/usr/bin/env ruby
# Original admitted declarations select host exports; native callers consume
# the independently verified Pure-IR host-export contract.
require 'json'
require 'digest'
require 'fileutils'
require 'open3'
require 'shellwords'

root = File.expand_path('..', __dir__)
out = File.expand_path(ENV.fetch('OUT', root + '/build/typed-host-exports-' + Time.now.strftime('%Y%m%dT%H%M%S') + '-' + Process.pid.to_s))
pipeline = File.expand_path(ENV.fetch('PIPELINE', root + '/build/jyt-selfc-pipeline-product'))
raise 'canonical pipeline artifact required: ' + pipeline unless File.executable?(pipeline)
profile = ENV['TARGET_PROFILE'] && File.expand_path(ENV['TARGET_PROFILE'])
raise 'fresh output directory required' if File.exist?(out)
FileUtils.mkdir_p(out)

inputs = Open3.capture2('git', 'ls-files', '-z', chdir: root)[0].split("\0").select { |path| File.file?(root + '/' + path) }.to_h { |path| [path, Digest::SHA256.file(root + '/' + path).hexdigest] }
head = Open3.capture2('git', 'rev-parse', 'HEAD', chdir: root)[0].strip
rows = []
measurements = {}
at_exit do
  File.write(out + '/receipt.json', JSON.pretty_generate(
    pipeline_sha256: Digest::SHA256.file(pipeline).hexdigest,
    head: head, inputs: inputs, measurements: measurements, rows: rows, failure: $!&.message
  ) + "\n")
end

env = ENV.keys.grep(/\A(?:HEY_|HTGZ_)/).to_h { |key| [key, nil] }.merge(
  'JYT_ROOT' => root,
  'JYT_STDLIB_PATH' => root + '/stdlib',
  'JYT_CACHE_HOME' => out + '/cache/' + File.basename(root)
)

run = lambda do |name, args, want = 0, extra = {}|
  stdout, stderr, status = Open3.capture3(env.merge(extra), *args, chdir: root, rlimit_core: 0)
  File.binwrite(out + '/' + name + '.stdout', stdout)
  File.binwrite(out + '/' + name + '.stderr', stderr)
  rows << { name: name, argv: args, exit: status.exitstatus, signal: status.termsig }
  raise "#{name}: expected #{want}, got #{status.inspect}: #{stderr}" unless status.exitstatus == want
  [stdout, stderr]
end

source = root + '/test/fixtures/compiler/typed_host_exports/application.jyt'
unless profile
  text, = run.call('profile', [root + '/bin/jayotee', 'toolchain', '--target-profile', '--compiler', 'clang'])
  profile = out + '/target.json'
  File.write(profile, text)
end
phase = ['--target-profile', profile]

compile_host = lambda do |label, src, stem, exports_env: {}, want_lower: 0|
  run.call("#{label}-admit", [pipeline, 'resolve-source', src, "#{stem}.admitted.json"])
  run.call("#{label}-hir", [pipeline, 'emit-hir', "#{stem}.admitted.json", "#{stem}.hir"])
  run.call("#{label}-lower", [pipeline, 'lower-mir', "#{stem}.hir", "#{stem}.mir"], want_lower, exports_env)
  return if want_lower != 0
  run.call("#{label}-plan", [pipeline, 'plan-mir', "#{stem}.mir", "#{stem}.planned.mir"])
  run.call("#{label}-own", [pipeline, 'own-mir', "#{stem}.planned.mir", "#{stem}.owned.mir"])
  run.call("#{label}-verify", [pipeline, 'verify-mir', "#{stem}.owned.mir", "#{stem}.verified.mir"])
end

compile_host.call('app', source, out + '/module', exports_env: { 'JYT_BUILD_EXPORTS' => 'manifest,code,echo' })
exports = JSON.parse(File.read(out + '/module.verified.mir.exports'))
raise 'wrong host inventory schema' unless exports['schema'] == 'hey-host-exports-v1'
rows_by_name = exports.fetch('exports').to_h { |row| [row.fetch('name'), row] }
raise 'host capabilities changed' unless rows_by_name.keys == %w[manifest code echo]

# Private or missing functions must be refused at MIR link planning (`lower-mir` exits 70)
%w[hidden absent].each_with_index do |names, index|
  compile_host.call("refusal-#{index}", source, out + "/refusal-#{index}", exports_env: { 'JYT_BUILD_EXPORTS' => names }, want_lower: 70)
end

# Host contract arity mismatch must be refused
bad_contracts = out + '/bad_contracts.json'
File.write(bad_contracts, JSON.generate([{ name: 'code', signature: { parameters: %w[boxed boxed], result_kind: 'boxed' } }]))
compile_host.call('arity-mismatch', source, out + '/arity-mismatch', exports_env: { 'JYT_HOST_CONTRACTS' => bad_contracts }, want_lower: 70)

# Tampered host_exports entries must be refused by `verify-mir` without overwriting target output
verified_src = JSON.parse(File.read(out + '/module.owned.mir'))
%w[empty-name bad-symbol collision non-root-unit].each do |mutation|
  mut = Marshal.load(Marshal.dump(verified_src))
  case mutation
  when 'empty-name' then mut['host_exports'][0]['name'] = ''
  when 'bad-symbol' then mut['host_exports'][0]['symbol'] = 'bad-sym!'
  when 'collision'  then mut['host_exports'][1]['symbol'] = mut['host_exports'][0]['symbol']
  when 'non-root-unit' then mut['host_exports'][0]['target']['unit'] = 1
  end
  mpath = out + "/mut-#{mutation}.owned.mir"
  dest = out + "/mut-#{mutation}.verified.mir"
  File.write(mpath, JSON.generate(mut))
  File.write(dest, 'previous complete output')
  run.call("verify-#{mutation}", [pipeline, 'verify-mir', mpath, dest], 70)
  raise 'bad verify replaced output' unless File.read(dest) == 'previous complete output'
end

run.call('llvm', [pipeline, 'emit-llvm', out + '/module.verified.mir', out + '/module.ll'])
File.write(out + '/host_symbols.h', %w[manifest code echo].map { |name| "#define HOST_#{name.upcase} #{rows_by_name.fetch(name).fetch('symbol')}\n" }.join)

# Instrument actual SDS construction/final retirement in a private copy of the PAL runtime.
rt_dir = out + '/rt'
FileUtils.mkdir_p(rt_dir)
FileUtils.cp_r(Dir[root + '/runtime/*'], rt_dir + '/')
err_c_path = rt_dir + '/jyt_rt_errors.c'
err_c = File.binread(err_c_path)
birth = %q{  backing->base[length] = '\0';  /* ALWAYS, including length == 0 */}
death = '  int adopted = jyt_string_backing_origin(backing) == JYT_STRING_ORIGIN_ADOPTED;'
raise 'backing anchors changed' unless err_c.scan(birth).size == 1 && err_c.scan(death).size == 1
instrumented = "static unsigned long long host_births, host_retirements;\n" +
               err_c.sub(birth) { birth + "\n  host_births++;" }.sub(death) { "  host_retirements++;\n" + death } +
               "\nunsigned long long host_test_births(void){return host_births;}\nunsigned long long host_test_retirements(void){return host_retirements;}\n"
File.binwrite(err_c_path, instrumented)
File.write(out + '/runtime-pins.json', JSON.pretty_generate(
  original: Digest::SHA256.hexdigest(err_c),
  instrumented: Digest::SHA256.hexdigest(instrumented)
) + "\n")

flags = ->(kind) { stdout, stderr, status = Open3.capture3(root + '/bin/subcmds/jayotee-openssl-flags', kind); raise stderr unless status.success?; Shellwords.split(stdout) }
cflags = flags.call('cflags')
libs = flags.call('libs')
variants = {
  'o0' => %w[-O0],
  'o2' => %w[-O2],
  'asan' => %w[-O1 -g -fsanitize=address -fno-omit-frame-pointer],
  'ubsan' => %w[-O1 -g -fsanitize=undefined -fno-sanitize-recover=all]
}
extra = {
  'JYT_RC_ASSERT' => '1',
  'JYT_ALLOC_STATS' => '1',
  'ASAN_OPTIONS' => 'detect_leaks=0:detect_stack_use_after_return=1',
  'UBSAN_OPTIONS' => 'halt_on_error=1'
}

variants.each do |name, opts|
  library = out + '/' + name + (RUBY_PLATFORM.include?('darwin') ? '.dylib' : '.so')
  shared = RUBY_PLATFORM.include?('darwin') ? ['-dynamiclib', '-Wl,-install_name,' + library] : ['-shared']
  common = ['clang', '-std=c11', '-pthread', '-DHEY_RUNTIME_TEST_HOOKS', *opts, *cflags, '-I' + rt_dir, '-I' + out]
  sources = [rt_dir + '/jyt_runtime_bundle.c']
  run.call(name + '-library', [*common, *shared, '-fPIC', '-Wno-override-module', out + '/module.ll', *sources, *libs, '-lm', '-o', library])
  run.call(name + '-build', [*common, root + '/test/fixtures/native/typed_host_exports.c', library, *libs, '-lm', '-o', out + '/' + name])
  stdout, stderr = run.call(name + '-native', [out + '/' + name], 0, extra)
  raise 'backing oracle absent' unless stdout.match?(/\Ahost PASS backings=\d+ retired=\d+ live=0\n\z/)
  line = stderr.lines.find { |l| l.start_with?('JYT_ALLOC_STATS ') } || raise('box census absent')
  stats = JSON.parse(line.delete_prefix('JYT_ALLOC_STATS '))
  raise 'box credits leaked or unexercised' unless stats['boxes_made'] > 0 && stats['boxes_made'] == stats['boxes_retired'] && stats['boxes_live'] == 0
  measurements[name] = stats
  if name == 'o2'
    run.call('application-build', [*common, '-Wno-override-module', out + '/module.ll', *sources, *libs, '-lm', '-o', out + '/application'])
    actual, error = run.call('application-native', [out + '/application'], 0, extra)
    raise 'original source callers changed under public ABI adaptation' unless actual == "{\"title\":\"x\"}\n1001\n7\nroot\n"
    stats = JSON.parse(error.lines.find { |l| l.start_with?('JYT_ALLOC_STATS ') }.delete_prefix('JYT_ALLOC_STATS '))
    raise 'source callers leaked boxes' unless stats['boxes_made'] > 0 && stats['boxes_made'] == stats['boxes_retired'] && stats['boxes_live'] == 0
    measurements['application'] = stats
    run.call('release-withdrawal-build', [*common, '-DWITHDRAW_HOST_RESULT_RELEASE', root + '/test/fixtures/native/typed_host_exports.c', library, *libs, '-lm', '-o', out + '/release-withdrawal'])
    _, error = run.call('release-withdrawal', [out + '/release-withdrawal'], 91, extra)
    raise 'withdrawal did not detect backing leak' unless error.include?('host backing census not balanced')
  end
end

inputs.each { |path, hash| raise 'input changed: ' + path unless Digest::SHA256.file(root + '/' + path).hexdigest == hash }
raise 'history moved under consumer' unless head == Open3.capture2('git', 'rev-parse', 'HEAD', chdir: root)[0].strip
puts "typed host exports PASS commands=#{rows.length} modes=#{variants.size}"
