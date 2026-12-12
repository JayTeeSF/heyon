require 'minitest/autorun'
require 'open3'
require 'tmpdir'
require_relative 'support/native_runtime_objects'

class NativeGateTargetsTest < Minitest::Test
  ROOT = File.expand_path('..', __dir__)
  GATES = %w[string_callable_result string_callable_result_contracts value_negation warn_records checked_bool_call_arguments files_ensure_dir_transport
             files_temp_dir_transport files_dirname_transport zeroarg_scalar_runtime].freeze

  def command(argv)
    output, error, status = Open3.capture3(*argv)
    assert status.success?, "#{argv.inspect}: #{error}"
    output
  end

  def test_real_gate_commands_preserve_profile_and_refuse_module_override
    profile = if ENV.key?('TARGET_PROFILE') && !ENV['TARGET_PROFILE'].to_s.empty?
                JSON.parse(File.read(ENV.fetch('TARGET_PROFILE')))
              else
                JSON.parse(command([File.join(ROOT, 'bin/jayotee'), 'toolchain', '--target-profile', '--compiler', 'clang']))
              end
    native_target = NativeRuntimeObjects.target_flags(profile)
    Dir.mktmpdir('native-gate-targets-') do |o|
      source = o
      r = ROOT
      name = 'positive'
      label = 'withdrawal'
      native = o+'/driver.c'
      opts = ['-O0']
      cflags = libs = []
      target_flags = native_target
      options = opts
      out = o
      root = r
      cc = 'clang'
      base = o
      ll = o+'/source.ll'
      File.write(o+'/value.c', 'int gate_value(void) { return 42; }')
      File.write(native, 'extern int gate_value(void); int main(void) { return gate_value() != 42; }')
      command(['clang', *native_target, '-S', '-emit-llvm', o+'/value.c', '-o', o+'/source.ll'])
      original = File.read(o+'/source.ll')
      # A deliberately foreign module is diagnostic input, never a target
      # profile constructor. The actual supplied profile remains unchanged.
      foreign = original.sub(/^target triple = .*$/, 'target triple = "spir64-unknown-unknown"')
      refute_equal original, foreign
      GATES.each do |gate|
        script = File.read(ROOT+'/test/gate_'+gate+'.rb')
        # Execute the actual maintained Ruby argv expressions with tiny native
        # inputs. This is test-command transport, not a compiler/IR parser.
        expressions = script.scan(/\[(?:'clang'|cc),[^\]]*\]/)
        refute_empty expressions, gate
        commands = expressions.map { |expression| eval(expression, binding, gate) }
        commands.each do |argv|
          assert_equal ['--target='+profile.fetch('triple')], argv.grep(/\A--target=/), gate
          assert_includes argv, '-Werror=override-module', gate
          refute_includes argv, '-Wno-override-module', gate
        end
        object = commands.find { |argv| argv.include?('-c') && argv.include?(o+'/source.ll') }
        refute_nil object, gate
        File.write(o+'/source.ll', original)
        command(object)
        object_path = object.fetch(object.index('-o')+1)
        command(['clang', *native_target, native, object_path, '-o', o+'/positive.native'])
        command([o+'/positive.native'])
        File.write(o+'/source.ll', foreign)
        _, error, status = Open3.capture3(*object)
        refute status.success?, gate+' silently overrides the module target'
        assert_includes error, 'overriding the module target triple', gate
      end
    end
  end
end
