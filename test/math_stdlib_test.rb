require 'minitest/autorun'
require 'open3'
require 'tmpdir'
require 'json'
HEY_RUN_BIN = ENV.fetch('HEY_RUN', File.expand_path('../build/jayotee', __dir__))

# Run directly: ruby test/math_stdlib_test.rb (needs an existing build/jyt-selfc; no compiler build is performed).
# Lanes: the interpreter and the product build (`bin/jayotee build`). stage0 lane retired: stage 0 deleted (the source-c
# lane was heyc stage0-build; the old llvm lane was heyc build and is now the product lane).
class MathStdlibTest < Minitest::Test
  ROOT = File.expand_path('..', __dir__)
  FIXTURE = File.join(ROOT, 'test/fixtures/math_stdlib/probe.jyt')
  HEY = File.join(ROOT, 'bin/jayotee')
  BUILD = ENV.fetch('MATH_STDLIB_RUNTIME_BUILD', File.join(ROOT, 'build'))
  LANES = ENV.fetch('MATH_STDLIB_LANES', 'interpreter,product').split(',').freeze
  METRICS = Hash.new { |h, k| h[k] = { count: 0, maximum_ulps: 0, maximum_relative: 0.0, maximum_absolute: 0.0, seconds: 0.0 } }

  def self.environment
    ENV.keys.grep(/^HEY_/).to_h { |key| [key, nil] }.merge(
      'JYT_ROOT' => ROOT, 'JYT_STDLIB_PATH' => File.join(ROOT, 'stdlib'),
      'JYT_COMPILER_BUILD_DIR' => BUILD)
  end

  def self.command(lane)
    return [HEY_RUN_BIN, FIXTURE] if lane == 'interpreter'
    @commands ||= {}
    @commands[lane] ||= begin
      raise "unknown lane #{lane}" unless lane == 'product'
      raise 'missing build/jyt-selfc; run make build/jyt-selfc' unless File.executable?(File.join(ROOT, 'build/jyt-selfc'))
      @work ||= Dir.mktmpdir('hey-math-tests-')
      binary = File.join(@work, lane)
      output, status = Open3.capture2e(environment, HEY, 'build', FIXTURE, '-o', binary, chdir: ROOT)
      File.write(File.join(@work, "#{lane}-build.log"), output)
      raise "#{lane} fixture compilation failed (#{status.exitstatus}): #{output}" unless status.success?
      warn "math_fixture lane=#{lane} binary=#{binary} built_by=bin/jayotee build"
      [binary]
    end
  end

  def run_case(lane, operation, *arguments)
    start = Process.clock_gettime(Process::CLOCK_MONOTONIC)
    output, error, status = Open3.capture3(self.class.environment, *self.class.command(lane), operation,
      *arguments.map(&:to_s), chdir: ROOT)
    METRICS[lane][:seconds] += Process.clock_gettime(Process::CLOCK_MONOTONIC) - start
    [output, error, status]
  end

  def numeric(lane, operation, arguments, expected, relative: 1e-13, absolute: 0.0)
    output, error, status = run_case(lane, operation, *arguments)
    assert status.success?, "#{lane} #{operation} #{arguments.inspect}: #{error}#{output}"
    actual = JSON.parse(output)
    assert_kind_of Numeric, actual
    actual = actual.to_f
    assert actual.finite?, "nonfinite result #{lane} #{operation}"
    assert_equal 1.0 / expected, 1.0 / actual if expected.zero?
    ulps = (actual.abs.then { |v| [v].pack('G').unpack1('Q>') } - expected.abs.then { |v| [v].pack('G').unpack1('Q>') }).abs
    deviation = (actual - expected).abs
    relative_error = expected.zero? ? 0.0 : deviation / expected.abs
    metric = METRICS["#{lane}:#{operation}"]
    metric[:count] += 1
    metric[:maximum_ulps] = [metric[:maximum_ulps], ulps].max
    metric[:maximum_absolute] = [metric[:maximum_absolute], deviation].max
    metric[:maximum_relative] = [metric[:maximum_relative], relative_error].max if expected.abs >= Float::MIN
    # Relative tolerances cannot describe the spacing of subnormal doubles.
    tolerance = expected.abs < Float::MIN ? 2 * (2.0**-1074) : [absolute, relative * expected.abs].max
    assert_operator deviation, :<=, tolerance,
      "#{lane} #{operation} #{arguments.inspect}: got #{actual}, expected #{expected}, ULPs=#{ulps}"
  end

  def test_independent_numerical_oracles
    exp_inputs = [-744.0, -740.0, -710.0, -700.0, -100.0, -20.0, -1.0, -1e-12, 0.0, 1e-12, 1.0, 20.0, 100.0, 700.0, 709.0, 709.782712893384]
    [-100, -1, 0, 1, 100, 1023].each do |k|
      boundary = (k + 0.5) * Math.log(2.0)
      exp_inputs.concat([boundary.prev_float, boundary, boundary.next_float])
    end
    log_inputs = [2.0**-1074, Float::MIN, 1e-300, 0.125, 0.5, 1.0.prev_float, 1.0, 1.0.next_float, 1.000000000001, 2.0, 10.0, 1e300, Float::MAX]
    sqrt_inputs = [-0.0, 0.0, 2.0**-1074, Float::MIN, 1e-300, 0.25, 1.0, 2.0, 4.0, 1e300, Float::MAX]
    floor_inputs = [-Float::MAX, -9223372036854775808.0, -4503599627370496.0, -2.7, -2.0, -0.1, -0.0, 0.0, 0.1, 2.0, 2.7, 4503599627370496.0, Float::MAX]
    powers = [[0.0, 0.0], [0.0, 2.0], [2.0, 10.0], [2.0, -10.0], [-2.0, 3.0], [-2.0, 4.0], [-2.0, -3.0], [1.0, Float::MAX], [-1.0, 4503599627370497.0], [-1.0, Float::MAX], [4.0, 0.5], [0.25, 0.5], [10.0, -3.5], [1.0001, 1000.0], [2.0, -1074.0], [2.0, 1023.0], [1.0000001, 1000000.0], [0.9999999, 1000000.0], [1.0001, 10000.0]]
    powers.concat([[Float::MAX, 1.0], [Float::MAX, -1.0], [Float::MAX, 0.5], [2.0.prev_float, 1024.0],
      [10.0, 308.0], [3.0, 646.0], [7.0, 364.0], [-3.0, 645.0]])
    powers.concat([[-1.0000001, 1000001.0], [-1.0000001, -1000001.0], [-2.0, -1075.0]])
    LANES.each do |lane|
      exp_inputs.each { |x| numeric(lane, 'exp', [x], Math.exp(x)) }
      log_inputs.each { |x| numeric(lane, 'log', [x], Math.log(x), absolute: 2e-15) }
      # Preserve signed zero explicitly; Ruby Math.sqrt normalizes -0 on some hosts.
      sqrt_inputs.each { |x| numeric(lane, 'sqrt', [x], x.zero? ? x : Math.sqrt(x), relative: 2e-15) }
      floor_inputs.each { |x| numeric(lane, 'floor', [x], x.zero? ? x : x.floor.to_f, relative: 0.0) }
      powers.each { |x, y| numeric(lane, 'pow', [x, y], x**y) }
      [-20.0, -1.0, -1e-8, 0.0, 1e-8, 1.0, 20.0].each do |x|
        numeric(lane, 'composition', [x], x, absolute: 2e-15)
      end
      output, error, status = run_case(lane, 'integer-controls', 0)
      assert status.success?, error
      assert_equal [2.0, 1.0, 0.0, -8.0, -2.0], JSON.parse(output)
      output, error, status = run_case(lane, 'wide-integer-exponents', 0)
      assert status.success?, error
      assert_equal [-1.0, -1.0, 1.0, -1.0], JSON.parse(output)
      numeric(lane, 'exp', [-1000.0], 0.0, relative: 0.0)
    end
  end

  def test_real_domain_and_nonfinite_refusals
    cases = [['sqrt', '-1'], ['log', '0'], ['log', '-1'], ['pow', '-2', '0.5'], ['pow', '0', '-1'],
      ['exp', '710'], ['pow', '2', '1024'], ['pow', '1e-320', '-1'], ['bad-type', '4']]
    cases.concat([['pow', 2.0.next_float.to_s, '1024'], ['pow', '10', '309'], ['pow', '3', '647'],
      ['pow', '7', '365'], ['pow', '-2', '1024']])
    cases << ['int-pow', '-0.9999999999999999', '-9223372036854775808']
    %w[sqrt exp log floor].each { |op| %w[nan inf -inf].each { |x| cases << [op, x] } }
    cases.concat([['pow', 'nan', '1'], ['pow', '1', 'inf']])
    LANES.each do |lane|
      cases.each do |op, *args|
        output, error, status = run_case(lane, op, *args)
        refute status.success?, "#{lane} accepted invalid #{op} #{args.inspect}: #{output}"
        assert_match(/(?:Math\..*(?:domain|finite|overflow|number)|arithmetic:.*finite)/, error + output)
      end
    end
  end

  Minitest.after_run { warn "math_accuracy_metrics=#{JSON.generate(METRICS)}" }
end
