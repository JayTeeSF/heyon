require 'minitest/autorun'
require 'tmpdir'
require 'json'
require 'rbconfig'
require_relative 'support/ownership_resource_measurement'
require_relative 'support/accumulator_snapshot_lifetime'

class OwnershipResourceMeasurementTest < Minitest::Test
  def test_bsd_bytes_and_gnu_kib_have_the_same_unit
    assert_equal 4096, OwnershipResourceMeasurement.parse_peak(" 4096  maximum resident set size\n", 'darwin')
    assert_equal 4096, OwnershipResourceMeasurement.parse_peak("\tMaximum resident set size (kbytes): 4\n", 'linux')
  end

  def test_missing_duplicate_or_malformed_metric_is_a_refusal
    ['no measurement', "-4 maximum resident set size\n", "4.5 maximum resident set size\n", "4 maximum resident set size\n4 maximum resident set size\n"].each do |text|
      assert_raises(OwnershipResourceMeasurement::Error) { OwnershipResourceMeasurement.parse_peak(text, 'darwin') }
    end
    assert_raises(OwnershipResourceMeasurement::Error) { OwnershipResourceMeasurement.parse_peak('4 maximum resident set size', 'linux') }
    ["Maximum resident set size (kbytes): -4\n", "Maximum resident set size (kbytes): 4.5\n",
      "Maximum resident set size (kbytes): 4\nMaximum resident set size (kbytes): 4\n"].each do |text|
      assert_raises(OwnershipResourceMeasurement::Error) { OwnershipResourceMeasurement.parse_peak(text, 'linux') }
    end
    assert_raises(OwnershipResourceMeasurement::Error) { OwnershipResourceMeasurement.parse_peak('', 'windows') }
  end

  def with_time_tool
    Dir.mktmpdir('ownership-time-control') do |dir|
      tool = File.join(dir, 'time control')
      File.write(tool, <<~RUBY)
        #!#{RbConfig.ruby}
        flag = ARGV.shift
        abort 'wrong platform flag' unless flag == ENV.fetch('EXPECTED_TIME_FLAG')
        pid = Process.spawn(*ARGV)
        status = Process.wait2(pid).last
        warn(flag == '-v' ? '\tMaximum resident set size (kbytes): 4' : '4096 maximum resident set size')
        exit(status.exitstatus || 128 + status.termsig)
      RUBY
      File.chmod(0755, tool)
      yield dir, tool
    end
  end

  def test_real_subprocess_platform_flags_environment_and_units
    with_time_tool do |dir, tool|
      {'darwin' => '-l', 'linux' => '-v'}.each do |platform, flag|
        log = File.join(dir, platform)
        result = OwnershipResourceMeasurement.measure(command: [RbConfig.ruby, '-e', 'exit(ENV.fetch("CONTROL") == "a b" ? 0 : 8)'], log: log,
          env: {'EXPECTED_TIME_FLAG' => flag, 'CONTROL' => 'a b'}, platform: platform, time_tool: tool)
        assert_equal 4096, result
        receipt = JSON.parse(File.read(log + '.json'))
        assert_equal 0, receipt.fetch('exitstatus')
        assert receipt.fetch('pid').positive?
        assert_equal 4096, receipt.fetch('peak_bytes')
      end
    end
  end

  def test_failed_process_never_publishes_a_plausible_peak
    with_time_tool do |dir, tool|
      log = File.join(dir, 'failed')
      assert_raises(OwnershipResourceMeasurement::Error) do
        OwnershipResourceMeasurement.measure(command: [RbConfig.ruby, '-e', 'exit 7'], log: log,
          env: {'EXPECTED_TIME_FLAG' => '-v'}, platform: 'linux', time_tool: tool)
      end
      receipt = JSON.parse(File.read(log + '.json'))
      assert_equal 7, receipt.fetch('exitstatus')
      refute receipt.key?('peak_bytes')
      assert_includes File.read(log), 'Maximum resident set size'
    end
  end

  def test_crashed_process_never_publishes_a_plausible_peak
    with_time_tool do |dir, tool|
      log = File.join(dir, 'crashed')
      assert_raises(OwnershipResourceMeasurement::Error) do
        OwnershipResourceMeasurement.measure(command: [RbConfig.ruby, '-e', 'Process.kill("TERM", Process.pid)'], log: log,
          env: {'EXPECTED_TIME_FLAG' => '-l'}, platform: 'darwin', time_tool: tool)
      end
      receipt = JSON.parse(File.read(log + '.json'))
      assert_equal 143, receipt.fetch('exitstatus')
      refute receipt.key?('peak_bytes')
    end
  end
end

class AccumulatorSnapshotLifetimeTest < Minitest::Test
  def plan
    {'ok' => true, 'binding' => 'b3', 'source_storage' => 'boxed-string-accumulator',
      'raw_readout_conversion' => 'copy-to-raw-string', 'raw_readout_ownership' => 'owned'}
  end

  def llvm
    <<~LLVM
      define i64 @hey_fn_passed(ptr %n.in) {
        %t1 = load ptr, ptr %b3.obj
        %t2 = call ptr @hey_llvm_string_acc_cstr(ptr %t1)
        call i32 (ptr, ...) @printf(ptr @.fmt_str, ptr %t2)
        call void @hey_llvm_release_string_ptr(ptr %t2)
        %t3 = load ptr, ptr %b3.obj
        call void @hey_llvm_release_value_ptr(ptr %t3)
        ret i64 1
      }
    LLVM
  end

  def test_owned_snapshot_is_used_then_retired_before_box_cleanup
    result = AccumulatorSnapshotLifetime.inspect_print(llvm, plan)
    assert_equal 'b3', result.fetch(:binding)
    assert_equal '%t2', result.fetch(:snapshot)
    assert_operator result.fetch(:print), :<, result.fetch(:retirement)
    assert_operator result.fetch(:retirement), :<, result.fetch(:box_cleanup)
  end

  def test_labels_do_not_decide_snapshot_identity
    assert_equal '%t2', AccumulatorSnapshotLifetime.inspect_print(llvm, plan.merge('name' => 'poisoned diagnostic')).fetch(:snapshot)
  end

  def test_missing_early_duplicate_or_wrong_value_retirement_refuses
    release = "  call void @hey_llvm_release_string_ptr(ptr %t2)\n"
    variants = [llvm.sub(release, ''), llvm.sub(release, '').sub('  call i32', release + '  call i32'),
      llvm.sub(release, release * 2), llvm.sub('release_string_ptr(ptr %t2)', 'release_string_ptr(ptr %t9)')]
    variants.each { |text| assert_raises(AccumulatorSnapshotLifetime::Error) { AccumulatorSnapshotLifetime.inspect_print(text, plan) } }
  end

  def test_borrowed_or_wrong_binding_fact_cannot_authorize_a_mutation
    [plan.merge('raw_readout_ownership' => 'borrowed'), plan.merge('binding' => 'b4')].each do |fact|
      assert_raises(AccumulatorSnapshotLifetime::Error) { AccumulatorSnapshotLifetime.remove_retirement(llvm, fact) }
    end
  end

  def test_mutant_removes_exactly_the_selected_owned_retirement
    mutant, evidence = AccumulatorSnapshotLifetime.remove_retirement(llvm, plan)
    assert_equal "  call void @hey_llvm_release_string_ptr(ptr %t2)\n", evidence.fetch(:removed_line)
    assert_equal llvm.lines.size - 1, mutant.lines.size
    assert_includes mutant, '@printf(ptr @.fmt_str, ptr %t2)'
    assert_includes mutant, '@hey_llvm_release_value_ptr(ptr %t3)'
    assert_raises(AccumulatorSnapshotLifetime::Error) { AccumulatorSnapshotLifetime.inspect_print(mutant, plan) }
    assert_raises(AccumulatorSnapshotLifetime::Error) { AccumulatorSnapshotLifetime.remove_retirement(mutant, plan) }
  end
end
