# Big integers (L-LAN-30, docket C3: integers keep counting). Builds test/fixtures/native/jyt_bigint_driver.c against
# this checkout's runtime, feeds it Int operations at and around the i64 and limb edges plus random multi-limb
# operands, and compares every answer with Ruby's Integer under Hey's rules:
# - `/` truncates toward zero and `%` takes the dividend's sign (LLVM sdiv/srem, Hey's Int rule);
# - `<<` takes counts 0..63 (0 << n is 0 for any n >= 0), and `>>` is floor division by 2^n for any n >= 0;
# - a result that fits i64 is the small form, anything else the big form (the canonical invariant);
# - Int to Float rounds to nearest and fails beyond the Float range (C1).
# Usage: ruby test/check_jyt_bigint.rb [CC]
require 'open3'
require 'fileutils'

ROOT = File.expand_path('..', __dir__)
OUT = File.join(ROOT, 'build', 'check-hey-bigint')
FileUtils.mkdir_p(OUT)
cc = ARGV[0] || ENV['CC'] || 'cc'
tls_cflags = `#{ROOT}/bin/subcmds/jayotee-openssl-flags cflags 2>/dev/null`.strip
tls_libs = `#{ROOT}/bin/subcmds/jayotee-openssl-flags libs 2>/dev/null`.strip
runtime = %w[runtime/jyt_runtime_bundle.c]
builds = { 'normal' => '-O2 -g', 'asan_ubsan' => '-O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer' }

I64_MIN = -(2**63)
I64_MAX = 2**63 - 1

def trunc_div(a, b)
  q = a.abs / b.abs
  (a < 0) ^ (b < 0) ? -q : q
end

def expect(op, a, b)
  form = ->(v) { "#{v} #{v.between?(I64_MIN, I64_MAX) ? 'small' : 'big'}" }
  case op
  when 'add', 'ladd' then form.(a + b)
  when 'sub', 'lsub' then form.(a - b)
  when 'mul', 'lmul' then form.(a * b)
  when 'div' then b.zero? ? 'error' : form.(trunc_div(a, b))
  when 'mod' then b.zero? ? 'error' : form.(a - trunc_div(a, b) * b)
  when 'pow' then b.negative? ? 'error' : form.(a**b)
  when 'and' then form.(a & b)
  when 'or' then form.(a | b)
  when 'xor' then form.(a ^ b)
  when 'shl'
    return 'error' if b.negative?
    return form.(0) if a.zero?
    b > 63 ? 'error' : form.(a << b)
  when 'shr' then b.negative? ? 'error' : form.(a >> b)
  when 'neg' then form.(-a)
  when 'parse' then form.(a)
  when 'cmp' then "#{a <=> b} small"
  when 'tof'
    f = a.to_f
    f.finite? ? format('%.17g float', f) : 'error'
  end
end

rng = Random.new(607)
edges = [0, 1, -1, 2, -2, 63, 64, I64_MAX, I64_MAX - 1, I64_MIN, I64_MIN + 1, 2**63, -(2**63) - 1, 2**64, 2**64 - 1,
         -(2**64), 2**127, 2**128 - 1, -(2**128), 10**19, 10**19 - 1, 10**38, -(10**40) + 7, 3**80]
random_big = ->(limbs) { v = rng.rand(2**(64 * limbs)); rng.rand(2).zero? ? v : -v }
values = edges + Array.new(40) { random_big.(1 + rng.rand(6)) } + Array.new(20) { rng.rand(-1000..1000) }

cases = []
%w[add sub mul div mod and or xor cmp ladd lsub lmul].each do |op|
  values.each { |a| values.sample(12, random: rng).each { |b| cases << [op, a, b] } }
  edges.each { |a| edges.each { |b| cases << [op, a, b] } }
end
# Knuth D's add-back step: divisors with a set top bit and dividends built to make the first estimate too large.
20.times do
  v = (2**127) + rng.rand(2**126)
  q = rng.rand(2**128)
  cases << ['div', q * v + v - 1, v] << ['mod', q * v + v - 1, v] << ['div', (2**191) - 1, v] << ['mod', (2**255) - 1, v]
end
cases << ['div', 0x7fff_ffff_ffff_ffff_0000_0000_0000_0000_0000_0000_0000_0000, 0x8000_0000_0000_0000_ffff_ffff_ffff_ffff]
[0, 1, 2, 31, 62, 63, 64, 65, 200].each do |n|
  values.sample(10, random: rng).each { |a| cases << ['shl', a, n] << ['shr', a, n] }
  edges.each { |a| cases << ['shl', a, n] << ['shr', a, n] }
end
cases << ['shl', 1, -1] << ['shr', 1, -1] << ['shl', 0, 1000]
[0, 1, 2, 3, 10, 63, 64, 65, 200].each do |n|
  [0, 1, -1, 2, -2, 3, 10, -7, I64_MAX, I64_MIN, 2**64].each { |a| cases << ['pow', a, n] }
end
cases << ['pow', 2, -1]
values.each { |a| cases << ['neg', a, nil] << ['parse', a, nil] << ['tof', a, nil] }
cases << ['tof', 2**1023, nil] << ['tof', 2**1024, nil] << ['tof', -(2**1030), nil] << ['tof', (2**64) + 1025, nil]
cases << ['tof', 2**53 + 1, nil] << ['tof', (2**200) + (2**147), nil] << ['tof', (2**200) + (2**147) + 1, nil]

# Strict conversions and the one nil-returning parse (docket C2), and finite Floats (C1). Text operands are
# hex-encoded for the driver. Each row: op, text, [second text], expected answer.
hex = ->(t) { t.empty? ? '-' : t.unpack1('H*') }
big = (2**64).to_s
conversion_rows = [
  ['toi', '12', '12 small'], ['toi', '-12', '-12 small'], ['toi', '+7', '7 small'], ['toi', '0', '0 small'],
  ['toi', '012', '12 small'], ['toi', big, "#{big} big"], ['toi', '-9223372036854775808', '-9223372036854775808 small'],
  ['toi', '9223372036854775808', '9223372036854775808 big'],
  ['toi', '12abc', 'error'], ['toi', '', 'error'], ['toi', ' 12', 'error'], ['toi', '12 ', 'error'], ['toi', '-', 'error'],
  ['toi', '1_000', 'error'], ['toi', '1.5', 'error'], ['toi', '0x10', 'error'], ['toi', "1\u00002", 'error'],
  ['iparse', '42', '42 small'], ['iparse', big, "#{big} big"], ['iparse', '4x2', 'nil'], ['iparse', '', 'nil'], ['iparse', ' 1', 'nil'],
  ['tofs', '1.5', '1.5 float'], ['tofs', '-2', '-2 float'], ['tofs', '1e3', '1000 float'], ['tofs', '2.5E-1', '0.25 float'],
  ['tofs', '12abc', 'error'], ['tofs', 'inf', 'error'], ['tofs', 'Infinity', 'error'], ['tofs', 'nan', 'error'], ['tofs', '1e999', 'error'],
  ['tofs', '.5', 'error'], ['tofs', '5.', 'error'], ['tofs', '', 'error'], ['tofs', '0x1p3', 'error'], ['tofs', ' 1.0', 'error'],
  ['fparse', '3.25', '3.25 float'], ['fparse', 'abc', 'nil'], ['fparse', '1e999', 'nil'], ['fparse', 'NaN', 'nil'],
  ['fmul', '1.0e308', '10.0', 'error'], ['fmul', '1.5', '2.0', '3 float'], ['fdiv', '1.0', '3.0', format('%.17g float', 1.0 / 3)]
]
conversion_rows.each do |row|
  args = row[1...-1]
  cases << [row[0], hex.(args[0]), args[1] ? hex.(args[1]) : nil, row.last]
end

driver_src = File.join(OUT, 'hey_bigint_driver_adapted.c')
raw_driver = File.read(File.join(ROOT, 'test/fixtures/native/jyt_bigint_driver.c'))
adapted_driver = raw_driver
  .sub('const char *json_text = json.kind == JYT_STRING ? json.as.str.data : "?";',
       'char *json_cstr = jyt_value_to_owned_cstr(json); const char *json_text = json.kind == JYT_STRING ? json_cstr : "?";')
  .sub('free(text);', 'free(text); free(json_cstr);')
  .sub(/if \(!strcmp\(op, "jsonrt"\)\) \{.*?return;\s*\}/m, '')
  .sub('int lt = hey_truthy_release(hey_lt(jyt_value_clone(x), jyt_value_clone(y)));',
       'int lt = (int)jyt_llvm_mi_less(&x, &y);')
  .sub('int eq = hey_truthy_release(jyt_eq(jyt_value_clone(x), jyt_value_clone(y)));',
       'int eq = (int)jyt_llvm_mi_equal(&x, &y);')
File.write(driver_src, adapted_driver)

input = cases.map { |op, a, b, _| [op, a, b].compact.join(' ') }.join("\n") + "\n"
failures = 0
builds.each do |name, flags|
  exe = File.join(OUT, name)
  cmd = "#{cc} -std=c11 -pthread #{flags} #{tls_cflags} -Iruntime -Icompiler/generated #{driver_src} " \
        "#{runtime.join(' ')} -o #{exe} -lm #{tls_libs}"
  log, status = Open3.capture2e(cmd, chdir: ROOT)
  unless status.success?
    puts "FAIL #{name}: driver build\n#{log.lines.last(20).join}"
    failures += 1
    next
  end
  out, err, status = Open3.capture3({ 'ASAN_OPTIONS' => 'detect_leaks=0:abort_on_error=1' }, exe, stdin_data: input)
  unless status.success?
    puts "FAIL #{name}: driver exited #{status.exitstatus}\n#{err.lines.last(20).join}"
    failures += 1
    next
  end
  got = out.lines.map(&:chomp)
  bad = 0
  cases.each_with_index do |(op, a, b, _), i|
    want = cases[i][3] || expect(op, a, b)
    next if got[i] == want

    bad += 1
    puts "FAIL #{name}: #{op} #{a} #{b}: want #{want}, got #{got[i].inspect}" if bad <= 15
  end
  extra = got.length - cases.length
  puts "FAIL #{name}: #{extra} extra output lines: #{got.last(3).inspect}" if extra != 0
  failures += bad + (extra != 0 ? 1 : 0)
  puts "ok   #{name}: #{cases.length - bad} of #{cases.length} Int operations agree with Ruby Integer" if bad.zero?
end

hey_bin = File.join(ROOT, 'bin', 'hey')
if File.executable?(hey_bin)
  big_src = File.join(OUT, 'bigint_narrowing.jyt')
  big_exe = File.join(OUT, 'bigint_narrowing_bin')
  big_cache = File.join(OUT, 'cache')
  FileUtils.mkdir_p(big_cache)
  File.write(big_src, <<~HEY)
    import 'stdlib:Text'
    import 'stdlib:Json'

    fn check_guard_pred(x)
      if is_int?(x)
        return x + 1
      end
      return -1
    end

    fn check_type_eq(x)
      if type(x) != 'integer'
        return -2
      end
      return x + 2
    end

    fn check_dot_toi(s)
      return to_s(s).to_i + 3
    end

    fn check_parse(s)
      let v = Text.parse_int(to_s(s))
      if v != nil
        return v + 4
      end
      return -4
    end

    program
      let b = 2 ** 100
      let bs = to_s(b)
      says check_guard_pred(b)
      says check_type_eq(b)
      says check_dot_toi(bs)
      says check_parse(bs)
      let jrt = Json.decode('[18446744073709551616,-9223372036854775809,9223372036854775807,1]')
      says Json.encode(jrt)
    end
  HEY
  env = { 'JYT_ROOT' => ROOT, 'JYT_STDLIB_PATH' => File.join(ROOT, 'stdlib'), 'JYT_CACHE_HOME' => big_cache }
  _o, berr, bst = Open3.capture3(env, hey_bin, 'build', '--deny', 'boxed_fallback', big_src, '-o', big_exe, chdir: ROOT)
  if !bst.success?
    puts "FAIL hey_narrowing: build failed\n#{berr}"
    failures += 1
  else
    hout, herr, hst = Open3.capture3(big_exe)
    b100 = 2**100
    want_lines = [b100 + 1, b100 + 2, b100 + 3, b100 + 4, '[18446744073709551616,-9223372036854775809,9223372036854775807,1]'].map(&:to_s).join("\n") + "\n"
    if !hst.success? || hout != want_lines
      puts "FAIL hey_narrowing: want #{want_lines.inspect}, got #{hout.inspect} (exit=#{hst.exitstatus} err=#{herr})"
      failures += 1
    else
      puts 'ok   hey_narrowing: BigInt guard/parse/.to_i/Int() narrowing runs without i64 overflow'
    end
  end
end

puts failures.zero? ? 'check_hey_bigint: PASS' : "check_hey_bigint: FAIL (#{failures})"
exit(failures.zero? ? 0 : 1)
