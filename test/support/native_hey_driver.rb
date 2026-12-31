# Compiles a Hey test driver to a native executable with the compiled compiler product, once per test run.
# The native pipeline product and the compile driver are prerequisites: when either is absent the caller
# stops with a message naming it. Nothing falls back to interpreting the pipeline.
require 'open3'
require 'fileutils'

module NativeHeyDriver
  ROOT = File.expand_path('../..', __dir__)
  PIPELINE_DEFAULT = File.join(ROOT, 'build', 'hey-selfc-pipeline-product')
  COMPILER = File.join(ROOT, 'build', 'hey-compile')

  class Missing < StandardError; end

  # The native pipeline product: explicit override, PIPELINE, HEY_PIPELINE_BIN, VERIFY_PIPELINE,
  # else build/hey-selfc-pipeline-product (or build/hey-selfc-pipeline), checking HEY_ROOT if set.
  def self.pipeline(override = nil)
    explicit = [override, ENV['PIPELINE'], ENV['HEY_PIPELINE_BIN'], ENV['VERIFY_PIPELINE']].find { |v| v && !v.to_s.empty? }
    candidates = if explicit
                   [File.expand_path(explicit)]
                 else
                   roots = [ROOT]
                   roots << File.expand_path(ENV['HEY_ROOT']) if ENV['HEY_ROOT'] && !ENV['HEY_ROOT'].empty?
                   roots.uniq.flat_map do |r|
                     [
                       File.join(r, 'build', 'hey-selfc-pipeline-product'),
                       File.join(r, 'build', 'hey-selfc-pipeline')
                     ]
                   end
                 end
    found = candidates.find { |p| File.file?(p) && File.executable?(p) }
    unless found
      path = candidates.first || PIPELINE_DEFAULT
      raise Missing, "native pipeline product is missing: #{path} is not an executable; " \
                     'build it with make build/hey-selfc-pipeline-product'
    end
    found
  end

  def self.compiler
    explicit = ENV['HEY_COMPILE']
    candidates = if explicit && !explicit.empty?
                   [File.expand_path(explicit)]
                 else
                   roots = [ROOT]
                   roots << File.expand_path(ENV['HEY_ROOT']) if ENV['HEY_ROOT'] && !ENV['HEY_ROOT'].empty?
                   roots.uniq.flat_map do |r|
                     [
                       File.join(r, 'build', 'hey-compile'),
                       File.join(r, 'bin', 'heyon-compile'),
                       File.join(r, 'bin', 'heyon'),
                       File.join(r, 'build', 'heyon')
                     ]
                   end
                 end
    found = candidates.find { |p| File.file?(p) && File.executable?(p) }
    unless found
      raise Missing, "native compile driver is missing: #{candidates.first || COMPILER} is not an executable; build it with make build/hey-compile"
    end
    found
  end

  def self.clean_env(work, pipeline)
    hey_root = if !File.executable?(COMPILER) && ENV['HEY_ROOT'] && !ENV['HEY_ROOT'].empty?
                 File.expand_path(ENV['HEY_ROOT'])
               else
                 ROOT
               end
    ENV.keys.grep(/\A(HEY_|HTGZ_)/).to_h { |k| [k, nil] }.merge(
      'HEY_ROOT' => hey_root,
      'HEY_STDLIB_PATH' => File.join(ROOT, 'stdlib'),
      'HEY_CACHE_HOME' => File.join(work, 'cache'),
      'HEY_PIPELINE_BIN' => pipeline
    )
  end

  # Compiles SOURCE to OUTPUT with build/hey-compile and the native pipeline; returns OUTPUT.
  def self.compile(source, output, work: File.dirname(output), pipeline: self.pipeline)
    FileUtils.mkdir_p(work)
    FileUtils.mkdir_p(File.dirname(output))
    stdout, stderr, status = Open3.capture3(clean_env(work, pipeline), compiler, 'build', File.expand_path(source), '-o', output, chdir: ROOT)
    raise "native compile of #{source} failed (exit #{status.exitstatus}): #{stdout}#{stderr}" unless status.success? && File.executable?(output)
    output
  end
end
