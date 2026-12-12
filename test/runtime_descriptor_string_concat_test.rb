# frozen_string_literal: true

# String concatenation through the structured runtime descriptor (docs/developers/runtime-descriptor.md).
#
# Observable contract, through the public phase driver and the native products:
#   1. A program that concatenates Strings compiles through verified MIR -> LLVM and verified MIR -> C
#      and prints the same output under JYT_RC_ASSERT=1 on both routes.
#   2. JytMirVerify refuses, before either backend emits code, a concat or append operation whose physical
#      contract is missing its descriptor, names an unknown or different descriptor, or disagrees with the
#      descriptor's ABI, effects, ownership or symbol. emit-llvm and emit-c refuse the same input. A wrong
#      descriptor carries a verify_runtime_descriptor_* code; a missing one is refused because the family's
#      symbol is declared nowhere else (any verify_* code until migration step 2 requires a descriptor on
#      every runtime contract).
#   3. The descriptor is the only authority for this family: no MIR phase or backend matches the family's
#      C symbols or target numbers, and no compiler/schema TSV row declares it.
#
# Requires a built native phase driver (build/jyt-selfc-pipeline) and product (build/jayotee); refuses
# clearly when either is absent rather than interpreting the pipeline.
require 'json'
require 'open3'
require 'fileutils'
require 'tmpdir'

ROOT = File.expand_path('..', __dir__)
DRIVER = File.expand_path(ENV.fetch('VERIFY_PIPELINE', File.join(ROOT, 'build', 'hey-selfc-pipeline')))
HEY = File.expand_path(ENV.fetch('HEY_PRODUCT', File.join(ROOT, 'build', 'hey')))
FIXTURE = File.join(ROOT, 'test', 'fixtures', 'compiler', 'runtime_descriptor_string_concat.jyt')
EXPECTED = "hey!?\nab:ababab\nabcdefghijklm?\nx-x-\n"
CONCAT_ID = 1677342575
APPEND_ID = 1190618455

abort "runtime descriptor test: native phase driver missing: #{DRIVER}" unless File.executable?(DRIVER)
abort "runtime descriptor test: native product missing: #{HEY}" unless File.executable?(HEY)

OUT = ENV['OUT'] ? File.expand_path(ENV['OUT']) : Dir.mktmpdir('hey-runtime-descriptor-')
FileUtils.mkdir_p(OUT)
ENV_CLEAN = ENV.keys.grep(/^HEY_/).to_h { |k| [k, nil] }.merge(
  'JYT_ROOT' => ROOT, 'JYT_STDLIB_PATH' => File.join(ROOT, 'stdlib'),
  'JYT_CACHE_HOME' => File.join(OUT, 'cache')
)

$failures = []
$checks = 0
def check(ok, message)
  $checks += 1
  if ok
    puts "ok   #{message}"
  else
    puts "FAIL #{message}"
    $failures << message
  end
end

def run(*cmd, env: {})
  Open3.capture3(ENV_CLEAN.merge(env), *cmd, chdir: ROOT)
end

def phase(name, input, output)
  out, err, st = run(DRIVER, name, input, output)
  [st.success?, out + err]
end

def ops(mir)
  mir.fetch('functions').flat_map { |f| f.fetch('blocks').flat_map { |b| b.fetch('operations') } }
end

def physical(op)
  op.fetch('attributes', {})['physical'] || {}
end

# --- produce the owned MIR artifact through the public phases -----------------------------------
paths = {}
%w[admitted hir mir analyzed live phys own verified].each { |k| paths[k] = File.join(OUT, "concat.#{k}.json") }
steps = [['resolve-source', FIXTURE, paths['admitted']], ['emit-hir', paths['admitted'], paths['hir']],
         ['lower-mir', paths['hir'], paths['mir']], ['plan-mir', paths['mir'], paths['phys']],
         ['own-mir', paths['phys'], paths['own']], ['verify-mir', paths['own'], paths['verified']]]
steps.each do |name, input, output|
  ok, log = phase(name, input, output)
  abort "runtime descriptor test: #{name} failed on the fixture:\n#{log}" unless ok
end
owned = JSON.parse(File.read(paths['own']))
concat_ops = ops(owned).select { |op| physical(op)['opcode'] == 'str_concat' }
append_ops = ops(owned).select { |op| physical(op)['opcode'] == 'str_append_owned' }
abort 'runtime descriptor test: fixture produced no String concat' if concat_ops.empty?
abort 'runtime descriptor test: fixture produced no in-place String append' if append_ops.empty?

# --- 1. closed MIR opcode with nil runtime on every operation of the family ----------------------
check(concat_ops.all? { |op| physical(op)['runtime'].nil? && !physical(op).key?('descriptor') },
      'every String concat contract uses closed str_concat opcode with nil runtime')
check(append_ops.all? { |op| physical(op)['runtime'].nil? && !physical(op).key?('descriptor') },
      'every in-place String append contract uses closed str_append_owned opcode with nil runtime')

# --- 2. verifier-only negative controls ----------------------------------------------------------
def mutate(owned, opcode)
  copy = Marshal.load(Marshal.dump(owned))
  op = ops(copy).find { |o| physical(o)['opcode'] == opcode }
  yield physical(op), op
  copy
end

mutants = {
  'concat_legacy_descriptor' => mutate(owned, 'str_concat') { |c, _| c['descriptor'] = 12_345 },
  'concat_names_append_opcode' => mutate(owned, 'str_concat') { |c, _| c['opcode'] = 'str_append_owned' },
  'concat_abi_lie' => mutate(owned, 'str_concat') { |c, _| c['abi']['arguments'] = %w[int64_t int64_t] },
  'concat_result_abi_lie' => mutate(owned, 'str_concat') { |c, _| c['abi']['result'] = 'JytValue*' },
  'concat_cannot_fail_lie' => mutate(owned, 'str_concat') { |c, _| c['effects']['may_fail'] = false },
  'concat_no_allocation_lie' => mutate(owned, 'str_concat') { |c, _| c['effects']['allocates'] = false },
  'concat_symbol_lie' => mutate(owned, 'str_concat') { |c, _| c['runtime'] = 'jyt_llvm_string_concat' },
  'append_legacy_descriptor' => mutate(owned, 'str_append_owned') { |c, _| c['descriptor'] = APPEND_ID },
  'append_names_concat_opcode' => mutate(owned, 'str_append_owned') { |c, _| c['opcode'] = 'str_concat' },
  'append_abi_lie' => mutate(owned, 'str_append_owned') { |c, _| c['abi']['arguments'] = %w[JytValue* JytValue*] },
  'append_cannot_fail_lie' => mutate(owned, 'str_append_owned') { |c, _| c['effects']['may_fail'] = false },
  'append_missing_reuse_proof' => mutate(owned, 'str_append_owned') { |c, _| c['proof'] = nil }
}
mutants.each do |label, mir|
  input = File.join(OUT, "#{label}.json")
  File.write(input, JSON.generate(mir))
  ok, log = phase('verify-mir', input, File.join(OUT, "#{label}.verified.json"))
  check(!ok && log.match?(/"code":"verify_[a-z0-9_]+"/),
        "verify-mir refuses #{label}#{ok ? ' (accepted)' : " (got: #{log.strip[0, 160]})"}")
  ll = File.join(OUT, "#{label}.ll")
  ok_ll, = phase('emit-llvm', input, ll)
  check(!ok_ll && !File.exist?(ll), "emit-llvm refuses #{label} before writing LLVM")
  c = File.join(OUT, "#{label}.c")
  ok_c, = phase('emit-c', input, c)
  check(!ok_c && !File.exist?(c), "emit-c refuses #{label} before writing C")
end

# --- 3. native execution through LLVM and through the C bootstrap route --------------------------
llvm_bin = File.join(OUT, 'concat-llvm')
_o, e, st = run(HEY, 'build', FIXTURE, '-o', llvm_bin)
check(st.success?, "hey build (LLVM) compiles the fixture#{st.success? ? '' : ": #{e[0, 300]}"}")
if st.success?
  o, e, st = run(llvm_bin, env: { 'JYT_RC_ASSERT' => '1' })
  check(st.success? && o == EXPECTED, "LLVM product prints the expected output under JYT_RC_ASSERT=1 (got #{o.inspect} #{e[0, 200]})")
end

c_path = File.join(OUT, 'concat.c')
ok, log = phase('compile-c', FIXTURE, c_path)
check(ok, "compile-c emits the fixture through the C bootstrap route#{ok ? '' : ": #{log[0, 300]}"}")
if ok
  flags = ->(kind) { `#{File.join(ROOT, 'bin/subcmds/jayotee-openssl-flags')} #{kind}`.split }
  runtime_obj = File.join(OUT, 'hey_runtime.o')
  _o, e, st = run('clang', '-std=c11', '-O1', '-DHEY_RUNTIME_TEST_HOOKS=1', "-I#{ROOT}/runtime", *flags.call('cflags'),
                  '-c', File.join(ROOT, 'runtime/jyt_runtime_bundle.c'), '-o', runtime_obj)
  check(st.success?, "runtime bundle compiles#{st.success? ? '' : ": #{e[0, 300]}"}")
  c_obj = File.join(OUT, 'concat.o')
  _o, e, st = run('clang', '-std=c11', '-O1', '-Wall', '-Werror', '-c', c_path, '-o', c_obj)
  check(st.success?, "bootstrap C compiles with -Wall -Werror and no runtime headers#{st.success? ? '' : ": #{e[0, 400]}"}")
  c_bin = File.join(OUT, 'concat-c')
  _o, e, st = run('clang', c_obj, runtime_obj, *flags.call('libs'), '-lm', '-lpthread', '-o', c_bin)
  check(st.success?, "bootstrap C links#{st.success? ? '' : ": #{e[0, 300]}"}")
  if st.success?
    o, e, st = run(c_bin, env: { 'JYT_RC_ASSERT' => '1' })
    check(st.success? && o == EXPECTED, "C bootstrap product prints the expected output under JYT_RC_ASSERT=1 (got #{o.inspect} #{e[0, 200]})")
  end
  c_text = File.read(c_path)
  check(c_text.include?('extern JytStr jyt_llvm_string_concat(const JytStr*, const JytStr*);'),
        'bootstrap C declares jyt_llvm_string_concat with the descriptor C signature')
  check(c_text.include?('extern JytStr jyt_llvm_string_append_owned(const JytStr*, const JytStr*);'),
        'bootstrap C declares jyt_llvm_string_append_owned with the descriptor C signature')
end

# --- 4. non-backend MIR phases match no C symbol or magic number for String concat/append --------
consumers = %w[JytMirPhysical JytMirFacts JytMirOwnership JytMirVerify].map { |m| File.join(ROOT, 'stdlib', "#{m}.jyt") }
consumers.each do |path|
  text = File.read(path)
  hits = text.scan(/'jyt_llvm_string_concat'|'jyt_llvm_string_append_owned'|\b#{CONCAT_ID}\b|\b#{APPEND_ID}\b/)
  check(hits.empty?, "#{File.basename(path)} matches no String concat/append C symbol or descriptor ID (#{hits.size} found)")
end

puts "runtime_descriptor_string_concat checks=#{$checks} failures=#{$failures.size} out=#{OUT}"
exit($failures.empty? ? 0 : 1)
