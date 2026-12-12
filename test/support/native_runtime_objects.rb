require 'json'
require 'digest'
require 'fileutils'
require 'shellwords'

# Gate-local native inputs. Never consume mutable build/*.o left by another job.
module NativeRuntimeObjects
  def self.target_flags(profile)
    ['--target='+profile.fetch('triple'), '-Werror=override-module']
  end

  def self.build(root:, out:, run:, compiler:, profile:)
    FileUtils.mkdir_p(out)
    compiler_path = run.call('runtime-compiler-path', ['sh', '-c', 'command -v "$1"', 'sh', compiler]).strip
    compiler_path = File.realpath(compiler_path)
    compiler_hash = Digest::SHA256.file(compiler_path).hexdigest
    version = run.call('runtime-compiler-version', [compiler, '--version'])
    cflags = Shellwords.split(run.call('runtime-tls-cflags', [root+'/bin/subcmds/jayotee-openssl-flags', 'cflags']))
    jyt_version = run.call('runtime-version', [root+'/bin/subcmds/jayotee-version', 'current']).strip
    sources = ['runtime/jyt_runtime_bundle.c']
    flags = [*target_flags(profile), '-O0', '-g', '-Wall', '-Wextra', '-Werror', '-std=c11', '-pthread', '-DHEY_RUNTIME_TEST_HOOKS=1', '-DHEY_VERSION="'+jyt_version+'"', '-I'+root+'/runtime', *cflags]
    rows = sources.map do |source|
      object = out+'/'+File.basename(source, '.c')+'.o'
      dependencies = object+'.d'
      # Ask the actual C compiler for dependencies before compilation, so the
      # receipt can detect source changes during the build as well as afterward.
      run.call(File.basename(source)+'-dependencies', [compiler, *flags, '-MM', '-MF', dependencies, root+'/'+source])
      paths = Shellwords.split(File.read(dependencies).gsub("\\\n", '').split(':', 2).fetch(1))
      inputs = paths.to_h { |path| [File.expand_path(path, root), Digest::SHA256.file(File.expand_path(path, root)).hexdigest] }
      argv = [compiler, *flags, '-c', root+'/'+source, '-o', object]
      run.call(File.basename(source)+'-object', argv)
      inputs.each { |path, hash| raise 'native input changed: '+path unless Digest::SHA256.file(path).hexdigest == hash }
      {source: source, argv: argv, inputs: inputs, object: object, sha256: Digest::SHA256.file(object).hexdigest}
    end
    raise 'native compiler changed' unless Digest::SHA256.file(compiler_path).hexdigest == compiler_hash
    File.write(out+'/receipt.json', JSON.pretty_generate(compiler: compiler_path, compiler_sha256: compiler_hash, compiler_version: version, target_profile: profile, objects: rows)+"\n")
    rows.map { |row| row.fetch(:object) }
  end
end
