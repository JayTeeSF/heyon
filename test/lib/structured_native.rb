# The structured route from source to a native program, for gates that check a program's behaviour.
# resolve-source + emit-hir resolve the program and write typed HIR (JSON); lower-mir writes ordered
# typed MIR; annotate-mir runs plan-mir + own-mir + verify-mir; emit-llvm writes the LLVM module and
# the toolchain's `link-ll` links it. PIPELINE selects the compiled pipeline (default
# build/jyt-selfc-pipeline-product). A gate reads behaviour, refusal diagnostics and decoded typed HIR,
# never MIR or LLVM text.
require 'fileutils'
require 'json'
require 'open3'
require 'tmpdir'

class StructuredNative
  PHASES = %w[emit-hir lower-mir annotate-mir emit-llvm link].freeze
  attr_reader :root, :out, :clean

  def initialize(label)
    @root = File.expand_path('../..', __dir__)
    @out = File.expand_path(ENV.fetch('OUT') { Dir.mktmpdir(label + '-') })
    FileUtils.mkdir_p(@out)
    # TOOLCHAIN (default build/jyt-toolchain) links; a caller's HEYC is never read (stage 0, build/heyc, is deleted).
    @toolchain = File.expand_path(ENV.fetch('TOOLCHAIN', @root + '/build/jyt-toolchain'))
    @link_toolchain = File.expand_path(ENV.fetch('LINK_TOOLCHAIN', @toolchain))
    @pipeline = File.expand_path(ENV.fetch('PIPELINE', @root + '/build/jyt-selfc-pipeline-product'))
    @clean = ENV.keys.grep(/\A(HEY|HTGZ)_/).to_h { |key| [key, nil] }
    @env = @clean.merge('JYT_ROOT' => @root, 'JYT_STDLIB_PATH' => @root + '/stdlib',
                        'JYT_COMPILER_BUILD_DIR' => @root + '/build', 'JYT_CACHE_HOME' => @out + '/cache')
    @profile = @out + '/profile.json'
  end

  def capture(command, env = @env)
    stdout, stderr, status = Open3.capture3(env, *command, chdir: @root)
    [stdout, stderr, status]
  end

  def profile
    return @profile if File.exist?(@profile)
    stdout, stderr, status = capture([@root + '/libexec/jyt-target-profile', '--compiler', 'clang'])
    raise "target profile failed: #{stderr}" unless status.success?
    File.write(@profile, stdout)
    @profile
  end

  # Runs every phase for <source> into <out>/<name>/; returns {ok:, phase:, log:, dir:, app:}. A refused
  # phase stops the build and leaves no later artifact.
  def build(name, source)
    dir = File.join(@out, name)
    FileUtils.rm_rf(dir)
    FileUtils.mkdir_p(dir)
    p = dir + '/program'
    steps = {
      'emit-hir' => [
        [@pipeline, 'resolve-source', source, p + '.admitted.json'],
        [@pipeline, 'emit-hir', p + '.admitted.json', p + '.hir']
      ],
      'lower-mir' => [
        [@pipeline, 'lower-mir', p + '.hir', p + '.ordered']
      ],
      'annotate-mir' => [
        [@pipeline, 'plan-mir', p + '.ordered', p + '.physical'],
        [@pipeline, 'own-mir', p + '.physical', p + '.owned'],
        [@pipeline, 'verify-mir', p + '.owned', p + '.verified']
      ],
      'emit-llvm' => [
        [@pipeline, 'emit-llvm', p + '.verified', p + '.ll']
      ],
      'link' => [
        [@link_toolchain, 'link-ll', p + '.ll', '-o', p + '.native']
      ]
    }
    PHASES.each do |phase|
      combined = +''
      steps.fetch(phase).each do |cmd|
        stdout, stderr, status = capture(cmd, phase == 'link' ? @clean : @env)
        combined << stdout << stderr
        unless status.success?
          File.write("#{p}.#{phase}.log", combined)
          return { ok: false, phase: phase, log: combined, dir: dir, app: nil }
        end
      end
      File.write("#{p}.#{phase}.log", combined)
    end
    { ok: true, phase: '', log: '', dir: dir, app: p + '.native' }
  end

  # Runs one pipeline phase (`lower-mir HIR MIR`, ...) with the gate's environment; [stdout, stderr, status].
  def phase(*arguments)
    capture([@pipeline, *arguments])
  end

  # The decoded typed HIR of a build.
  def hir(built)
    JSON.parse(File.read(built.fetch(:dir) + '/program.hir'))
  end

  # Builds and runs <source> with allocation statistics; returns [stdout, stderr, status], or raises
  # with the refused phase.
  def run(name, source, env = {})
    built = build(name, source)
    raise "#{name}: #{built[:phase]} refused: #{built[:log]}" unless built[:ok]
    stdout, stderr, status = capture([built[:app]], @clean.merge('JYT_ALLOC_STATS' => '1').merge(env))
    File.write(built[:dir] + '/run.log', stdout + stderr)
    [stdout, stderr, status]
  end

  # Every node of a decoded record tree.
  def self.nodes(value, &block)
    case value
    when Hash then block.call(value); value.each_value { |child| nodes(child, &block) }
    when Array then value.each { |child| nodes(child, &block) }
    end
  end
end
