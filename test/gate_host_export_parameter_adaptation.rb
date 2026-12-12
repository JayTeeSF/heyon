#!/usr/bin/env ruby
# Required product positive: the boxed public parameter ABI adapts
# exported functions cleanly across borrowed Strings, failures, and loops.
require 'json'
require 'digest'
require 'open3'
require 'fileutils'
require 'shellwords'

root = File.expand_path('..', __dir__)
pipeline = File.expand_path(ENV.fetch('PIPELINE', root + '/build/jyt-selfc-pipeline-product'))
out = File.expand_path(ENV.fetch('OUT', root + '/build/host-parameter-adaptation-' + Process.pid.to_s))
raise 'fresh output directory required' if File.exist?(out)
FileUtils.mkdir_p(out)
rows = []
measurements = {}
raise 'missing product pipeline: ' + pipeline unless File.executable?(pipeline)

head = Open3.capture2('git', 'rev-parse', 'HEAD', chdir: root)[0].strip
inputs = Open3.capture2('git', 'ls-files', '-z', chdir: root)[0].split(0.chr).select { |path| File.file?(root + '/' + path) }.to_h { |path| [path, Digest::SHA256.file(root + '/' + path).hexdigest] }
at_exit do
  File.write(out + '/receipt.json', JSON.pretty_generate(
    pipeline_sha256: Digest::SHA256.file(pipeline).hexdigest,
    head: head, inputs: inputs, rows: rows, measurements: measurements, failure: $!&.message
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
  raise "#{name}: #{status.inspect}: #{stderr}" unless status.exitstatus == want
  stdout
end

profile = run.call('target', [root + '/bin/jayotee', 'toolchain', '--target-profile', '--compiler', 'clang'])
File.write(out + '/target.json', profile)
phase = ['--target-profile', out + '/target.json']

compile_host = lambda do |label, src, stem, exports_csv|
  run.call("#{label}-admit", [pipeline, 'resolve-source', src, "#{stem}.admitted.json"])
  run.call("#{label}-hir", [pipeline, 'emit-hir', "#{stem}.admitted.json", "#{stem}.hir"])
  run.call("#{label}-lower", [pipeline, 'lower-mir', "#{stem}.hir", "#{stem}.mir"], 0, { 'JYT_BUILD_EXPORTS' => exports_csv })
  run.call("#{label}-plan", [pipeline, 'plan-mir', "#{stem}.mir", "#{stem}.planned.mir"])
  run.call("#{label}-own", [pipeline, 'own-mir', "#{stem}.planned.mir", "#{stem}.owned.mir"])
  run.call("#{label}-verify", [pipeline, 'verify-mir', "#{stem}.owned.mir", "#{stem}.verified.mir"])
  run.call("#{label}-llvm", [pipeline, 'emit-llvm', "#{stem}.verified.mir", "#{stem}.ll"])
end

source = root + '/test/fixtures/compiler/typed_host_exports/parameter_conversion.jyt'
compile_host.call('conv', source, out + '/module', 'echo')
export = JSON.parse(File.read(out + '/module.verified.mir.exports')).fetch('exports').fetch(0)
raise 'export symbol missing' unless export['name'] == 'echo' && export['symbol'] == 'hey_export_echo'

libs = Shellwords.split(run.call('tls', [root + '/bin/subcmds/jayotee-openssl-flags', 'libs']))
run.call('native-build', ['clang', '-O2', '-pthread', '-Wno-override-module', out + '/module.ll', root + '/build/jyt_runtime.o', *libs, '-lm', '-o', out + '/native'])
raise 'native caller adaptation changed behavior' unless run.call('native', [out + '/native']) == "host argument\n"

matrix_src = root + '/test/fixtures/compiler/typed_host_exports/parameter_lifetimes.jyt'
compile_host.call('matrix', matrix_src, out + '/matrix', 'echo,pair,guarded,choose,loop_choice')
exports = JSON.parse(File.read(out + '/matrix.verified.mir.exports')).fetch('exports').to_h { |item| [item.fetch('name'), item] }
File.write(out + '/parameter_symbols.h', %w[echo pair guarded choose loop_choice].map { |name| "#define HOST_#{name.upcase} #{exports.fetch(name).fetch('symbol')}\n" }.join)

rt_dir = out + '/rt'
FileUtils.mkdir_p(rt_dir)
FileUtils.cp_r(Dir[root + '/runtime/*'], rt_dir + '/')

err_c_path = rt_dir + '/jyt_rt_errors.c'
err_c = File.binread(err_c_path)
birth1 = %q{  backing->base[length] = '\0';  /* ALWAYS, including length == 0 */}
death1 = '  int adopted = jyt_string_backing_origin(backing) == JYT_STRING_ORIGIN_ADOPTED;'
raise 'SDS factory/retirement anchor changed in jyt_rt_errors.c' unless err_c.scan(birth1).size == 1 && err_c.scan(death1).size == 1
err_inst = "static unsigned long long parameter_births, parameter_retirements;\n" +
           err_c.sub(birth1) { "  parameter_births++;\n" + birth1 }.sub(death1) { "  parameter_retirements++;\n" + death1 } +
           "\nunsigned long long parameter_test_births(void){return parameter_births;}\nunsigned long long parameter_test_retirements(void){return parameter_retirements;}\n"
File.binwrite(err_c_path, err_inst)

str_c_path = rt_dir + '/jyt_rt_strings.c'
str_c = File.binread(str_c_path)
birth2 = '  char *out = buffer->data;'
raise 'buffer SDS birth anchor changed in jyt_rt_strings.c' unless str_c.scan(birth2).size == 1
str_inst = str_c.sub(birth2) { "  parameter_births++;\n" + birth2 }
File.binwrite(str_c_path, str_inst)

File.write(out + '/runtime-pins.json', JSON.pretty_generate(
  original_errors: Digest::SHA256.hexdigest(err_c),
  instrumented_errors: Digest::SHA256.hexdigest(err_inst),
  original_strings: Digest::SHA256.hexdigest(str_c),
  instrumented_strings: Digest::SHA256.hexdigest(str_inst)
) + "\n")

cflags = Shellwords.split(run.call('matrix-cflags', [root + '/bin/subcmds/jayotee-openssl-flags', 'cflags']))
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
  run.call(name + '-library', [*common, *shared, '-fPIC', '-Wno-override-module', out + '/matrix.ll', *sources, *libs, '-lm', '-o', library])
  run.call(name + '-build', [*common, root + '/test/fixtures/native/host_parameter_adaptation.c', library, *libs, '-lm', '-o', out + '/' + name])
  stdout = run.call(name + '-native', [out + '/' + name], 0, extra)
  raise 'backing/recovery oracle absent' unless stdout.match?(/\Aparameter PASS backings=\d+ retired=\d+ live=0 conversion=300 arithmetic=300\n\z/)
  stderr = File.read(out + '/' + name + '-native.stderr')
  stats = JSON.parse(stderr.lines.find { |line| line.start_with?('JYT_ALLOC_STATS ') }.delete_prefix('JYT_ALLOC_STATS '))
  raise 'box credit leak' unless stats['boxes_made'] > 0 && stats['boxes_made'] == stats['boxes_retired'] && stats['boxes_live'] == 0
  measurements[name] = stats
  if name == 'o2'
    run.call('once-build', [*common, '-Wno-override-module', out + '/matrix.ll', *sources, *libs, '-lm', '-o', out + '/once'])
    raise 'caller argument effect/evaluation changed' unless run.call('once', [out + '/once'], 0, extra) == "once\nonce payload\nleftright\nguard\nchoice!\nloop\n"
    run.call('withdrawal-build', [*common, '-DWITHDRAW_ADAPTER_RESULT_RELEASE', root + '/test/fixtures/native/host_parameter_adaptation.c', library, *libs, '-lm', '-o', out + '/withdrawal'])
    run.call('withdrawal', [out + '/withdrawal'], 91, extra)
    raise 'actual result-release withdrawal escaped backing oracle' unless File.read(out + '/withdrawal.stderr').include?('parameter backing census unbalanced')
  end
end

inputs.each { |path, hash| raise 'source changed under consumer: ' + path unless Digest::SHA256.file(root + '/' + path).hexdigest == hash }
raise 'history moved under consumer' unless head == Open3.capture2('git', 'rev-parse', 'HEAD', chdir: root)[0].strip
puts "host parameter adaptation PASS commands=#{rows.length} modes=#{variants.size}"
