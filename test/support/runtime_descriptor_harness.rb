# frozen_string_literal: true

# Shared driver for the runtime-descriptor family tests (docs/developers/runtime-descriptor.md). Each family
# test compiles a fixture through the public phase driver, mutates single contract fields to prove
# HeyMirVerify refuses them before either backend emits code, and runs the fixture natively through LLVM
# and through the C bootstrap route under HEY_RC_ASSERT=1. It needs a built native phase driver and
# product and refuses clearly when either is absent rather than interpreting the pipeline.
require 'json'
require 'open3'
require 'fileutils'
require 'tmpdir'

module RuntimeDescriptorHarness
  ROOT = File.expand_path('../..', __dir__)
  def self.discover_roots
    roots = [ROOT]
    roots << File.expand_path(ENV['HEY_ROOT']) if ENV['HEY_ROOT'] && !ENV['HEY_ROOT'].empty?
    roots.uniq
  end

  def self.discover_driver
    explicit = [ENV['VERIFY_PIPELINE'], ENV['HEY_PIPELINE_BIN'], ENV['PIPELINE']].find { |v| v && !v.to_s.empty? }
    return File.expand_path(explicit) if explicit
    candidates = discover_roots.flat_map do |r|
      [
        File.join(r, 'build', 'hey-selfc-pipeline-product'),
        File.join(r, 'build', 'hey-selfc-pipeline')
      ]
    end
    candidates.find { |p| File.file?(p) && File.executable?(p) } || File.join(ROOT, 'build', 'hey-selfc-pipeline-product')
  end

  def self.discover_product
    explicit = ENV['HEY_PRODUCT']
    return File.expand_path(explicit) if explicit && !explicit.empty?
    candidates = discover_roots.flat_map do |r|
      [
        File.join(r, 'bin', 'heyon'),
        File.join(r, 'build', 'heyon'),
        File.join(r, 'build', 'hey-compile'),
        File.join(r, 'build', 'hey')
      ]
    end
    candidates.find { |p| File.file?(p) && File.executable?(p) } || File.join(ROOT, 'bin', 'heyon')
  end

  DRIVER = discover_driver
  HEY = discover_product
  MIR_FILES = %w[HeyMirPhysical HeyMirFacts HeyMirOwnership HeyMirVerify HeyMirLlvm HeyMirC].map { |m| File.join(ROOT, 'stdlib', "#{m}.hey") }

  module_function

  def fnv(text)
    v = 2_166_136_261
    text.each_byte { |b| v = ((v ^ b) * 16_777_619) & 0xFFFFFFFF }
    v & 0x7FFFFFFF
  end

  class Run
    attr_reader :out, :failures, :checks

    def initialize(name)
      abort "#{name}: native phase driver missing: #{DRIVER}" unless File.executable?(DRIVER)
      abort "#{name}: native product missing: #{HEY}" unless File.executable?(HEY)
      @name = name
      @out = ENV['OUT'] ? File.expand_path(ENV['OUT']) : Dir.mktmpdir("hey-#{name}-")
      FileUtils.mkdir_p(@out)
      rt_cache = File.join(ROOT, 'build', 'cache', 'runtime-objects')
      FileUtils.mkdir_p(rt_cache)
      @build_root = if File.executable?(File.join(ROOT, 'bin', 'heyon')) || File.executable?(File.join(ROOT, 'build', 'hey-compile'))
                      ROOT
                    elsif ENV['HEY_ROOT'] && !ENV['HEY_ROOT'].empty?
                      File.expand_path(ENV['HEY_ROOT'])
                    else
                      ROOT
                    end
      @env = ENV.keys.grep(/^HEY_/).to_h { |k| [k, nil] }.merge(
        'HEY_ROOT' => @build_root,
        'HEY_STDLIB_PATH' => File.join(ROOT, 'stdlib'),
        'HEY_COMPILER_BUILD_DIR' => File.join(@build_root, 'build'),
        'HEY_PIPELINE_BIN' => DRIVER,
        'HEY_CACHE_HOME' => File.join(@out, 'cache'),
        'HEY_RUNTIME_OBJECT_CACHE_DIR' => rt_cache
      )
      @failures = []
      @checks = 0
    end

    def check(ok, message)
      @checks += 1
      puts "#{ok ? 'ok  ' : 'FAIL'} #{message}"
      @failures << message unless ok
    end

    def run(*cmd, env: {})
      Open3.capture3(@env.merge(env), *cmd, chdir: ROOT)
    end

    def phase(*args)
      o, e, st = run(DRIVER, *args)
      [st.success?, o + e]
    end

    def owned(fixture, tag)
      paths = %w[admitted hir mir phys own].to_h { |k| [k, File.join(@out, "#{tag}.#{k}.json")] }
      [['resolve-source', fixture, paths['admitted']], ['emit-hir', paths['admitted'], paths['hir']],
       ['lower-mir', paths['hir'], paths['mir']], ['plan-mir', paths['mir'], paths['phys']],
       ['own-mir', paths['phys'], paths['own']]].each do |name, input, output|
        ok, log = phase(name, input, output)
        abort "#{@name}: #{name} failed on #{fixture}:\n#{log}" unless ok
      end
      [JSON.parse(File.read(paths['own'])), paths['own']]
    end

    def self.ops(mir)
      mir.fetch('functions').flat_map { |f| f.fetch('blocks').flat_map { |b| b.fetch('operations') } }
    end

    def self.physical(op)
      op.fetch('attributes', {})['physical'] || {}
    end

    # A copy of +mir+ with the first operation selected by +pick+ changed by the block.
    def mutate(mir, pick)
      copy = Marshal.load(Marshal.dump(mir))
      op = Run.ops(copy).find { |o| pick.call(o) }
      abort "#{@name}: no operation for a mutant" unless op
      yield Run.physical(op), op
      copy
    end

    # Each mutant must be refused by verify-mir with a code matching +code+ and by both backends before
    # they write output.
    def refuse_all(mutants)
      mutants.each do |label, (mir, code)|
        input = File.join(@out, "#{label}.json")
        File.write(input, JSON.generate(mir))
        ok, log = phase('verify-mir', input, File.join(@out, "#{label}.verified.json"))
        check(!ok && log.match?(code), "verify-mir refuses #{label}#{ok ? ' (accepted)' : " (got: #{log.strip[0, 170]})"}")
        ll = File.join(@out, "#{label}.ll")
        ok_ll, = phase('emit-llvm', input, ll)
        check(!ok_ll && !File.exist?(ll), "emit-llvm refuses #{label} before writing LLVM")
        c = File.join(@out, "#{label}.c")
        ok_c, = phase('emit-c', input, c)
        check(!ok_c && !File.exist?(c), "emit-c refuses #{label} before writing C")
      end
    end

    # Native execution through LLVM (hey build) and the C bootstrap route (compile-c); returns the C text.
    def native(fixture, expected)
      bin = File.join(@out, 'llvm-product')
      _o, e, st = run(HEY, 'build', fixture, '-o', bin)
      check(st.success?, "hey build (LLVM) compiles the fixture#{st.success? ? '' : ": #{e[0, 300]}"}")
      if st.success?
        o, e, st = run(bin, env: { 'HEY_RC_ASSERT' => '1' })
        check(st.success? && o == expected, "LLVM product output under HEY_RC_ASSERT=1 (got #{o.inspect} #{e[0, 200]})")
      end
      c_path = File.join(@out, 'product.c')
      ok, log = phase('compile-c', fixture, c_path)
      check(ok, "compile-c emits the fixture#{ok ? '' : ": #{log[0, 300]}"}")
      return '' unless ok
      openssl_bin = [File.join(ROOT, 'bin/subcmds/heyon-openssl-flags'), File.join(@build_root, 'bin/subcmds/heyon-openssl-flags')].find { |p| File.executable?(p) } || File.join(ROOT, 'bin/subcmds/heyon-openssl-flags')
      flags = ->(kind) { `#{openssl_bin} #{kind}`.split }
      prebuilt_rt = [File.join(ROOT, 'build', 'hey_runtime.o'), File.join(@build_root, 'build', 'hey_runtime.o')].find { |p| File.file?(p) }
      if prebuilt_rt
        runtime_obj = prebuilt_rt
        check(true, 'runtime bundle compiles')
      else
        runtime_obj = File.join(@out, 'hey_runtime.o')
        _o, e, st = run('clang', '-std=c11', '-O1', '-DHEY_RUNTIME_TEST_HOOKS=1', "-I#{ROOT}/runtime", *flags.call('cflags'),
                        '-c', File.join(ROOT, 'runtime/hey_runtime_bundle.c'), '-o', runtime_obj)
        check(st.success?, "runtime bundle compiles#{st.success? ? '' : ": #{e[0, 300]}"}")
      end
      c_obj = File.join(@out, 'product.o')
      _o, e, st = run('clang', '-std=c11', '-O1', '-Wall', '-Werror', '-c', c_path, '-o', c_obj)
      check(st.success?, "bootstrap C compiles with -Wall -Werror and no runtime headers#{st.success? ? '' : ": #{e[0, 400]}"}")
      c_bin = File.join(@out, 'c-product')
      _o, e, st = run('clang', c_obj, runtime_obj, *flags.call('libs'), '-lm', '-lpthread', '-o', c_bin)
      check(st.success?, "bootstrap C links#{st.success? ? '' : ": #{e[0, 300]}"}")
      if st.success?
        o, e, st = run(c_bin, env: { 'HEY_RC_ASSERT' => '1' })
        check(st.success? && o == expected, "C bootstrap product output under HEY_RC_ASSERT=1 (got #{o.inspect} #{e[0, 200]})")
      end
      File.read(c_path)
    end

    # No non-backend MIR phase names the family by C symbol, number or name.
    def single_authority(pattern, label)
      %w[HeyMirPhysical HeyMirFacts HeyMirOwnership HeyMirVerify].map { |m| File.join(ROOT, 'stdlib', "#{m}.hey") }.each do |path|
        hits = File.read(path).scan(pattern)
        check(hits.empty?, "#{File.basename(path)} matches no #{label} symbol, number or name (#{hits.size} found)")
      end
    end

    def ids_unclaimed(identities)
      registry = JSON.parse(File.read(File.join(ROOT, 'compiler', 'generated', 'runtime_callables.json'))).fetch('rows')
      taken = registry.map { |r| r['runtime_target_id'] }.compact
      identities.each do |identity, id|
        check(RuntimeDescriptorHarness.fnv(identity) == id, "descriptor #{identity} id #{id} is its stable id")
        check(!taken.include?(id), "no runtime registry row claims descriptor id #{id} (#{identity})")
      end
    end

    def finish
      puts "#{@name} checks=#{@checks} failures=#{@failures.size} out=#{@out}"
      exit(@failures.empty? ? 0 : 1)
    end
  end
end
