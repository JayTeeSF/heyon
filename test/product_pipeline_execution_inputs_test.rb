require 'minitest/autorun'
require 'tmpdir'
require 'fileutils'
require 'open3'
require 'json'
require 'rbconfig'

class ProductPipelineExecutionInputsTest < Minitest::Test
  ROOT = File.expand_path('..', __dir__)
  OUTPUT = "1\ntrue\n0\n[\n[\nloop\nzero\n"

  def checkout
    Dir.mktmpdir('hey product execution ') do |directory|
      stub = "#!#{RbConfig.ruby}\n" + <<~'RUBY'
        require 'json'
        File.open(ENV.fetch('HEY_GATE_CAPTURE'), 'a') { |file| file.puts JSON.generate(argv: ARGV) }
        phase = ARGV.fetch(0)
        exit 71 if ENV['HEY_GATE_FAIL_PHASE'] == phase
        raise "expected 3-arg pipeline phase, got #{ARGV.inspect}" unless ARGV.length == 3
        exec(ENV.fetch('HEY_REAL_PIPELINE'), *ARGV)
      RUBY
      candidate = File.join(directory, 'candidate')
      File.write(candidate, stub)
      File.chmod(0o755, candidate)
      env = ENV.keys.grep(/^(HEY_|HTGZ_)/).to_h { |key| [key, nil] }.merge(
        'JYT_ROOT' => ROOT,
        'JYT_STDLIB_PATH' => File.join(ROOT, 'stdlib'),
        'JYT_COMPILER_BUILD_DIR' => File.join(ROOT, 'build'),
        'JYT_PIPELINE_BIN' => candidate,
        'HEY_REAL_PIPELINE' => File.join(ROOT, 'build/jyt-selfc-pipeline-product'),
        'HEY_GATE_CAPTURE' => File.join(directory, 'calls.jsonl'),
        'JYT_CACHE_HOME' => File.join(directory, 'cache')
      )
      yield directory, env
    end
  end

  def test_original_constructor_and_selected_seed_reach_each_phase_without_a_build_resolver
    checkout do |directory, env|
      out_bin = File.join(directory, 'forward_string_result')
      fixture = File.join(ROOT, 'test/fixtures/ownership/forward_string_result.jyt')
      stdout, stderr, status = Open3.capture3(env, File.join(ROOT, 'bin/subcmds/jayotee-compile'), 'build', fixture, '-o', out_bin, chdir: ROOT)
      assert status.success?, stdout + stderr
      calls = File.readlines(File.join(directory, 'calls.jsonl')).map { |line| JSON.parse(line) }
      assert_equal ['compile-llvm'], calls.map { |call| call['argv'][0] }
      run_out, run_err, run_st = Open3.capture3(out_bin)
      assert run_st.success?, run_err
      assert_equal OUTPUT, run_out
    end
  end

  def test_failed_compiler_phase_is_propagated_and_not_linked
    checkout do |directory, env|
      out_bin = File.join(directory, 'failed_app')
      fixture = File.join(ROOT, 'test/fixtures/ownership/forward_string_result.jyt')
      _, _, status = Open3.capture3(
        env.merge('HEY_GATE_FAIL_PHASE' => 'compile-llvm'),
        File.join(ROOT, 'bin/subcmds/jayotee-compile'), 'build', fixture, '-o', out_bin, chdir: ROOT
      )
      assert_equal 71, status.exitstatus
      refute File.exist?(out_bin)
    end
  end
end
