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

  # The native pipeline product: PIPELINE (or an explicit override) when set, else build/hey-selfc-pipeline-product.
  def self.pipeline(override = nil)
    path = File.expand_path(override || ENV['PIPELINE'] || PIPELINE_DEFAULT)
    unless File.file?(path) && File.executable?(path)
      raise Missing, "native pipeline product is missing: #{path} is not an executable; " \
                     'build it with make build/hey-selfc-pipeline-product'
    end
    path
  end

  def self.compiler
    unless File.file?(COMPILER) && File.executable?(COMPILER)
      raise Missing, "native compile driver is missing: #{COMPILER} is not an executable; build it with make build/hey-compile"
    end
    COMPILER
  end

  def self.clean_env(work, pipeline)
    ENV.keys.grep(/\A(HEY_|HTGZ_)/).to_h { |k| [k, nil] }.merge(
      'HEY_ROOT' => ROOT,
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
