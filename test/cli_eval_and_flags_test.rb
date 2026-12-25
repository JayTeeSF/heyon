#!/usr/bin/env ruby
# frozen_string_literal: true

require 'digest'
require 'fileutils'
require 'json'
require 'open3'
require 'rbconfig'
require 'shellwords'
require 'tmpdir'

ROOT = File.expand_path('..', __dir__)
INTERP_BIN = File.join(ROOT, 'bin/heyon')
INTERP_BUILD_BIN = File.join(ROOT, 'build/heyon')
HEY_BIN = File.join(ROOT, 'bin/heyon')
HEYC_BIN = File.join(ROOT, 'bin/heyc')
HIRB_BIN = File.join(ROOT, 'bin/hirb')
VERSION = File.read(File.join(ROOT, 'stdlib/Version.hey'))[/return\s+'([^']+)'/, 1] || abort('cannot read Version.hey')

$failures = []

def assert_true(label, cond, detail = '')
  if cond
    puts "PASS: #{label}"
  else
    msg = detail.empty? ? label : "#{label} (#{detail})"
    warn "FAIL: #{msg}"
    $failures << msg
  end
end

def assert_eq(label, expected, actual, extra = '')
  detail = "expected=#{expected.inspect} actual=#{actual.inspect}"
  detail = "#{detail} #{extra}" unless extra.empty?
  assert_true(label, expected == actual, detail)
end

def select_writable_tmp_parent
  [ENV['TMPDIR'], '/private/tmp', '/tmp', File.join(ROOT, 'build/tmp')].compact.each do |cand|
    next if cand.empty?
    begin
      FileUtils.mkdir_p(cand)
      probe = File.join(cand, ".hey-cli-eval-probe-#{Process.pid}")
      Dir.mkdir(probe)
      Dir.rmdir(probe)
      return cand
    rescue SystemCallError
      next
    end
  end
  abort 'no writable temporary directory found'
end

def clean_env(cache_home, tmp_dir)
  rt_cache = File.join(ROOT, 'build/cache/runtime-objects')
  FileUtils.mkdir_p(rt_cache)
  purged = ENV.keys.grep(/^(HEY_|HTGZ_)/).to_h { |k| [k, nil] }
  purged.merge(
    'PATH' => "/opt/homebrew/bin:/usr/bin:/bin:#{ENV.fetch('PATH', '')}",
    'TMPDIR' => tmp_dir,
    'XDG_CACHE_HOME' => cache_home,
    'HEY_CACHE_HOME' => File.join(cache_home, 'Hey', File.basename(ROOT)),
    'HEY_RUNTIME_OBJECT_CACHE_DIR' => rt_cache
  )
end

def run_cmd(env, *cmd, chdir: ROOT)
  stdout, stderr, status = Open3.capture3(env, *cmd, chdir: chdir)
  [stdout, stderr, status.exitstatus]
end

Dir.mktmpdir('hey-cli-eval-test-', select_writable_tmp_parent) do |raw_tmp|
  tmp = File.realpath(raw_tmp)
  cache_home = File.join(tmp, 'xdg-cache')
  FileUtils.mkdir_p(cache_home)
  env = clean_env(cache_home, tmp)

  # 1. Retired bin/heyc, bin/hey-interp, build/hey-interp, runtime/heyc.c are completely deleted; --interpret rejected; -v supported
  assert_true('bin/heyc is deleted', !File.exist?(HEYC_BIN), 'bin/heyc still exists')
  assert_true('bin/hirb is deleted', !File.exist?(HIRB_BIN), 'bin/hirb still exists')
  assert_true('build/hirb is deleted', !File.exist?(File.join(ROOT, 'build/hirb')), 'build/hirb still exists')
  assert_true('bin/hey-interp is deleted', !File.exist?(File.join(ROOT, 'bin/hey-interp')), 'bin/hey-interp still exists')
  assert_true('build/hey-interp is not built', !File.exist?(File.join(ROOT, 'build/hey-interp')), 'build/hey-interp still exists')
  assert_true('runtime/heyc.c is deleted', !File.exist?(File.join(ROOT, 'runtime/heyc.c')), 'runtime/heyc.c still exists')

  _out, interp_flag_err, interp_flag_code = run_cmd(env, HEY_BIN, '--interpret', 'examples/hello.hey')
  assert_eq('bin/heyon --interpret exits 2', 2, interp_flag_code)
  assert_true('bin/heyon --interpret reports unknown option', interp_flag_err.include?('unknown option --interpret'), interp_flag_err)

  out, _err, code = run_cmd(env, INTERP_BIN, '-v')
  assert_eq('bin/heyon -v exits 0', 0, code)
  assert_eq('bin/heyon -v prints version', "#{VERSION}\n", out)

  out, _err, code = run_cmd(env, HEY_BIN, '-i', '-v')
  assert_eq('bin/heyon -i -v exits 0', 0, code)
  assert_eq('bin/heyon -i -v prints version', "#{VERSION}\n", out)

  # 2. Help output documents -e/--eval, -v, and --
  %w[--help -h help].each do |flag|
    out, _err, code = run_cmd(env, HEY_BIN, flag)
    assert_eq("bin/heyon #{flag} exits 0", 0, code)
    assert_true("bin/heyon #{flag} documents -e", out.include?('-e '))
    assert_true("bin/heyon #{flag} documents --", out.include?('hey -- '))
    assert_true("bin/heyon #{flag} documents -v", out.include?('-v'))
  end

  out, _err, code = run_cmd(env, INTERP_BIN, '--help')
  assert_eq('bin/heyon --help exits 0', 0, code)
  assert_true('bin/heyon --help documents -e/--eval', out.include?('-e') && out.include?('--eval'))
  assert_true('bin/heyon --help documents -v', out.include?('-v'))

  # 3. hey & hey inline evaluation (-e, --eval, --eval=)
  out, err, code = run_cmd(env, INTERP_BIN, '-e', 'says 1 + 2')
  assert_eq('hey -e basic expression exits 0', 0, code)
  assert_eq('hey -e basic expression stdout', "3\n", out)
  assert_eq('hey -e basic expression stderr', '', err)

  out, _err, code = run_cmd(env, INTERP_BIN, '--eval', 'says 6 * 7')
  assert_eq('hey --eval CODE exits 0', 0, code)
  assert_eq('hey --eval CODE stdout', "42\n", out)

  out, _err, code = run_cmd(env, INTERP_BIN, "--eval=says 'inline'")
  assert_eq('hey --eval=CODE exits 0', 0, code)
  assert_eq('hey --eval=CODE stdout', "inline\n", out)

  out, _err, code = run_cmd(env, HEY_BIN, '-e', 'says 10 + 5')
  assert_eq('hey -e CODE exits 0', 0, code)
  assert_eq('hey -e CODE stdout', "15\n", out)

  # Multiple -e fragments + trailing Cli.args() with and without --
  out, _err, code = run_cmd(
    env, HEY_BIN, 
    '-e', "import 'stdlib:Cli'",
    '-e', 'says to_json(Cli.args())',
    'alpha', '--beta', '-n', '3'
  )
  assert_eq('hey multiple -e with direct args exits 0', 0, code)
  assert_eq('hey multiple -e with direct args stdout', "[\"alpha\",\"--beta\",\"-n\",\"3\"]\n", out)

  out, _err, code = run_cmd(
    env, INTERP_BIN,
    '-e', "import 'stdlib:Cli'\nsays to_json(Cli.args())",
    '--', '-e', '--eval', '--'
  )
  assert_eq('hey -e with -- separator passes -e/--eval/-- to Cli.args', 0, code)
  assert_eq('hey -e with -- separator stdout', "[\"-e\",\"--eval\",\"--\"]\n", out)

  # Top-level declarations mixed with bare statements
  mixed_code = <<~'HEY'
    # Top-level comment mentioning program and fn fake()
    import 'stdlib:Text'

    fn double(x)
      if x > 0
        return x * 2
      end
      return 0
    end

    module Banner
      fn label(v)
        return Text.upper('ok') + ':' + to_s(v)
      end
    end

    let computed = double(21)
    if computed > 10
      says Banner.label(computed)
    end
  HEY
  out, err, code = run_cmd(env, INTERP_BIN, '-e', mixed_code)
  assert_eq('hey -e mixed declarations and bare statements exits 0', 0, code)
  assert_eq('hey -e mixed declarations and bare statements stdout', "OK:42\n", out)
  assert_eq('hey -e mixed declarations stderr empty', '', err)

  # Explicit program ... end passthrough
  explicit_prog = "fn f()\n  return 9\nend\nprogram\n  says f()\nend"
  out, _err, code = run_cmd(env, INTERP_BIN, '-e', explicit_prog)
  assert_eq('hey -e explicit program block exits 0', 0, code)
  assert_eq('hey -e explicit program block stdout', "9\n", out)

  # Multiline triple-quoted strings and heredocs containing fake top-level keywords at col 0
  tricky_strings = <<~'HEY'
    let a = """first
    fn not_a_decl()
    program
    end"""
    let b = <<EOF
    import 'not_an_import'
    fn raw_heredoc()
    end
    EOF
    says a
    says '---'
    print b
  HEY
  expected_tricky = "first\nfn not_a_decl()\nprogram\nend\n---\nimport 'not_an_import'\nfn raw_heredoc()\nend\n"
  out, err, code = run_cmd(env, INTERP_BIN, '-e', tricky_strings)
  assert_eq('hey -e preserves multiline strings and heredocs exits 0', 0, code)
  assert_eq('hey -e preserves multiline strings and heredocs bytes', expected_tricky, out)
  assert_eq('hey -e tricky strings stderr empty', '', err)

  # Relative import from $PWD without leaving temp files in $PWD
  rel_dir = File.join(tmp, 'rel-project')
  FileUtils.mkdir_p(rel_dir)
  File.write(File.join(rel_dir, 'local_math.hey'), "module LocalMath\n  fn seven()\n    return 7\n  end\nend\n")
  out, err, code = run_cmd(env, INTERP_BIN, '-e', "import './local_math.hey'\nsays LocalMath.seven()", chdir: rel_dir)
  assert_eq('hey -e resolves relative import from cwd exits 0', 0, code)
  assert_eq('hey -e resolves relative import stdout', "7\n", out)
  assert_eq('hey -e leaves zero temp files in cwd', ['local_math.hey'], Dir.children(rel_dir).sort)

  # Negative controls for -e
  _out, err, code = run_cmd(env, INTERP_BIN, '-e')
  assert_eq('hey -e without code exits 2', 2, code)
  assert_true('hey -e without code mentions argument', !err.empty?)

  _out, err, code = run_cmd(env, HEY_BIN, '-e')
  assert_eq('hey -e without code exits 2', 2, code)
  assert_true('hey -e without code mentions argument', !err.empty?)

  _out, err, code = run_cmd(env, INTERP_BIN, '-e', "fail 'eval_kaboom'")
  assert_eq('hey -e runtime failure exits 1', 1, code)
  assert_true('hey -e runtime failure reports error', err.include?('eval_kaboom'))

  # 4. -- FILE.hey [ARGS...] end-of-options on hey and hey 
  dash_dir = File.join(tmp, 'dash-files')
  FileUtils.mkdir_p(dash_dir)
  File.write(File.join(dash_dir, '-dash.hey'), "import 'stdlib:Cli'\nprogram\n  says to_json(Cli.args())\nend\n")
  File.write(File.join(dash_dir, '-dash_spec.hey'), "spec 'dash spec'\n  expect stdout \"ok\\n\"\nend\nprogram\n  says 'ok'\nend\n")

  out, _err, code = run_cmd(env, INTERP_BIN, '--', '-dash.hey', 'arg1', '--flag2', chdir: dash_dir)
  assert_eq('hey -- -dash.hey exits 0', 0, code)
  assert_eq('hey -- -dash.hey forwards args', "[\"arg1\",\"--flag2\"]\n", out)

  out, _err, code = run_cmd(env, HEY_BIN, '--', '-dash.hey', 'arg1', '--flag2', chdir: dash_dir)
  assert_eq('hey -- -dash.hey exits 0', 0, code)
  assert_eq('hey -- -dash.hey forwards args', "[\"arg1\",\"--flag2\"]\n", out)

  out, _err, code = run_cmd(env, INTERP_BIN, 'test', './-dash_spec.hey', chdir: dash_dir)
  assert_eq('hey test ./-dash_spec.hey exits 0', 0, code)
  assert_true('hey test ./-dash_spec.hey passes', out.include?('PASS: dash spec'))

  # 5. Honest unbuilt launcher refusal for `hey -e` (never silently falls back to interpreter!)
  unbuilt_sdk = File.join(tmp, 'unbuilt-sdk')
  FileUtils.mkdir_p(File.join(unbuilt_sdk, 'bin/subcmds'))
  FileUtils.mkdir_p(File.join(unbuilt_sdk, 'libexec'))
  FileUtils.cp(File.join(ROOT, 'bin/heyon'), File.join(unbuilt_sdk, 'bin/heyon'))
  FileUtils.cp(File.join(ROOT, 'libexec/heyon-command'), File.join(unbuilt_sdk, 'libexec/heyon-command'))
  File.symlink(File.join(ROOT, 'stdlib'), File.join(unbuilt_sdk, 'stdlib'))
  unbuilt_env = clean_env(cache_home, tmp).merge('HEY_ROOT' => unbuilt_sdk, 'HEY_STDLIB_PATH' => File.join(unbuilt_sdk, 'stdlib'))
  _out, err, code = run_cmd(unbuilt_env, File.join(unbuilt_sdk, 'bin/heyon'), '-e', 'says 1 + 2')
  assert_eq('unbuilt SDK hey -e refuses honestly with exit 70', 70, code)
  assert_true('unbuilt SDK hey -e names missing launcher', err.include?('launcher is missing'), err)

  # 6. Full compiled-launcher SDK farm: exercises `build/heyon` (hey_run_fast.c + hey_cli_driver.c) + `hey-full` (tools/hey_run.hey)
  sdk = File.join(tmp, 'farm-sdk')
  FileUtils.mkdir_p([File.join(sdk, 'bin/subcmds'), File.join(sdk, 'build'), File.join(sdk, 'libexec/hey')])
  raise 'cannot clone stdlib into farm' unless system('cp', '-cR', File.join(ROOT, 'stdlib'), File.join(sdk, 'stdlib'))
  # Ehy.hey imports the compiled-in virtual unit `ehy:program`; remove it from the source-loaded farm stdlib copy.
  FileUtils.rm_f(File.join(sdk, 'stdlib/Ehy.hey'))
  raise 'cannot clone tools into farm' unless system('cp', '-cR', File.join(ROOT, 'tools'), File.join(sdk, 'tools'))
  %w[compiler runtime].each { |d| File.symlink(File.join(ROOT, d), File.join(sdk, d)) }
  FileUtils.cp(File.join(ROOT, 'bin/heyon'), File.join(sdk, 'bin/heyon'))
  FileUtils.cp(File.join(ROOT, 'bin/subcmds/heyon-selfc'), File.join(sdk, 'bin/subcmds/heyon-selfc'))
  FileUtils.cp(File.join(ROOT, 'bin/subcmds/heyon-compile'), File.join(sdk, 'bin/subcmds/heyon-compile'))
  FileUtils.cp(File.join(ROOT, 'bin/subcmds/heyon-help'), File.join(sdk, 'bin/subcmds/heyon-help'))
  FileUtils.cp(File.join(ROOT, 'bin/subcmds/heyon-package-command'), File.join(sdk, 'bin/subcmds/heyon-package-command'))
  FileUtils.cp(File.join(ROOT, 'libexec/heyon-command'), File.join(sdk, 'libexec/heyon-command'))

  # Compile build/heyon (runtime/hey_run_fast.c + runtime/hey_cli_driver.c) into the farm SDK without OpenSSL
  cc_cmd = [
    'cc', '-O2', '-Wall', '-Wextra', '-Werror', '-std=c11',
    "-DHEY_VERSION=\"#{VERSION}\"",
    "-I#{File.join(ROOT, 'runtime')}",
    File.join(ROOT, 'runtime/hey_run_fast.c'),
    File.join(ROOT, 'runtime/hey_cli_driver.c'),
    '-o', File.join(sdk, 'build/heyon')
  ]
  _cc_out, cc_err, cc_code = run_cmd(env, *cc_cmd)
  assert_eq('compile runtime/hey_run_fast.c + hey_cli_driver.c cleanly with -Werror', 0, cc_code)
  assert_eq('compile runtime/hey_run_fast.c + hey_cli_driver.c zero warnings', '', cc_err)

  # Stand-in toolchain & compiler in farm SDK so tools/hey_run.hey + runtime/hey_run_fast.c run full cache + exec pipeline
  toolchain_bin = File.join(sdk, 'build/hey-toolchain')
  File.write(toolchain_bin, "#!/bin/sh\nexit 0\n")
  File.chmod(0o755, toolchain_bin)

  hey_full_real = File.join(ROOT, 'build/hey-full')
  hey_full_calls = File.join(tmp, 'hey-full.calls')
  hey_full_bin = File.join(sdk, 'libexec/hey/hey-full')
  File.write(hey_full_bin, <<~SH)
    #!/bin/sh
    printf 'call\\n' >> #{Shellwords.escape(hey_full_calls)}
    exec #{Shellwords.escape(hey_full_real)} "$@"
  SH
  File.chmod(0o755, hey_full_bin)

  compiled_store = File.join(tmp, 'compiled-store')
  FileUtils.mkdir_p(compiled_store)
  compile_bin = File.join(sdk, 'bin/heyon-compile')
  File.write(compile_bin, <<~RUBY)
    #!#{RbConfig.ruby}
    require 'digest'
    require 'fileutils'
    require 'json'
    require 'open3'

    root = #{ROOT.inspect}
    sdk = #{sdk.inspect}
    version = #{VERSION.inspect}
    real_compile = #{File.join(ROOT, 'bin/heyon-compile').inspect}
    real_cache = #{File.join(tmp, 'real-compile-cache').inspect}
    store = #{compiled_store.inspect}
    self_path = File.expand_path(__FILE__)
    self_sha = Digest::SHA256.file(self_path).hexdigest

    if ARGV == ['--version'] || ARGV == ['-v'] || ARGV == ['version']
      puts version
      exit 0
    end

    if ARGV == ['--link-inputs']
      puts '{"complete":true}'
      exit 0
    end

    if ARGV == ['--compiler-identity']
      puts JSON.generate(
        root: sdk,
        roles: {},
        files: { self_path => self_sha },
        directories: [],
        requires_live_admission: false,
        selection: [],
        lane: 'product',
        link_inputs: { 'complete' => true }
      )
      exit 0
    end

    out_idx = ARGV.index('-o')
    abort 'missing -o' unless out_idx && ARGV[out_idx + 1]
    out_path = ARGV[out_idx + 1]
    source_path = ARGV[out_idx - 1]
    source_sha = Digest::SHA256.file(source_path).hexdigest
    stored_source = File.join(store, source_sha + '.hey')
    FileUtils.cp(source_path, stored_source)

    compile_env = ENV.keys.grep(/^(HEY_|HTGZ_)/).to_h { |k| [k, nil] }.merge(
      'HEY_ROOT' => root,
      'HEY_STDLIB_PATH' => File.join(root, 'stdlib'),
      'HEY_COMPILER_BUILD_DIR' => File.join(root, 'build'),
      'HEY_CACHE_HOME' => real_cache
    )
    build_args = ARGV.include?('--admitted') ? ['--admitted', source_path] : [source_path]
    out, err, st = Open3.capture3(compile_env, real_compile, 'build', *build_args, '-o', out_path, chdir: root)
    unless st.success?
      $stdout.write(out)
      $stderr.write(err)
      exit(st.exitstatus || 70)
    end
  RUBY
  File.chmod(0o755, compile_bin)

  farm_cache = File.join(tmp, 'farm-cache')
  farm_env = clean_env(cache_home, tmp).merge(
    'HEY_ROOT' => sdk,
    'HEY_STDLIB_PATH' => File.join(sdk, 'stdlib'),
    'HEY_CACHE_HOME' => farm_cache,
    'HEY_RUN_TRACE' => '1'
  )

  # 6a. `hey -v` works even if a file literally named `-v` exists in $PWD!
  File.write(File.join(dash_dir, '-v'), "program\n  says 'hijacked'\nend\n")
  out, _err, code = run_cmd(farm_env, File.join(sdk, 'bin/heyon'), '-v', chdir: dash_dir)
  assert_eq('hey -v exits 0 even with -v file in cwd', 0, code)
  assert_eq('hey -v prints version instead of running -v file', "#{VERSION}\n", out)

  # 6b. `hey repl` refuses naming `hey -i` through BOTH `build/heyon` and `hey-full` (dead repl cruft removed!)
  out, err, code = run_cmd(farm_env, File.join(sdk, 'bin/heyon'), 'repl', chdir: dash_dir)
  assert_eq('hey repl exits 2 through build/heyon', 2, code)
  assert_true('hey repl names hey -i', (out + err).include?('hey -i'))

  out, err, code = run_cmd(farm_env, hey_full_bin, 'repl', chdir: dash_dir)
  assert_eq('hey-full repl exits 2', 2, code)
  assert_true('hey-full repl names hey -i', (out + err).include?('hey -i'))

  # 6c. `hey -e CODE [ARGS...]` compiles, caches, and forwards args via compiled launcher
  out, err, code = run_cmd(
    farm_env, File.join(sdk, 'bin/heyon'),
    '-e', "import 'stdlib:Cli'\nfn add(a, b)\n  return a + b\nend\nsays to_s(add(3, 4)) + ':' + to_json(Cli.args())",
    'x', '--y',
    chdir: rel_dir
  )
  assert_eq('farm hey -e cold run exits 0', 0, code, "err=#{err.inspect}")
  assert_eq('farm hey -e cold run stdout', "7:[\"x\",\"--y\"]\n", out)
  assert_true('farm hey -e cold run compiled cache miss', err.include?('cache=miss'), "err=#{err.inspect}")

  out, err, code = run_cmd(
    farm_env, File.join(sdk, 'bin/heyon'),
    '-e', "import 'stdlib:Cli'\nfn add(a, b)\n  return a + b\nend\nsays to_s(add(3, 4)) + ':' + to_json(Cli.args())",
    'warm',
    chdir: rel_dir
  )
  assert_eq('farm hey -e warm run exits 0', 0, code, "err=#{err.inspect}")
  assert_eq('farm hey -e warm run stdout', "7:[\"warm\"]\n", out)
  assert_true('farm hey -e warm run hits cache', err.include?('cache=hit'), "err=#{err.inspect}")

  # Relative import inside `hey -e`
  out, err, code = run_cmd(
    farm_env, File.join(sdk, 'bin/heyon'),
    '-e', "import './local_math.hey'\nsays LocalMath.seven()",
    chdir: rel_dir
  )
  assert_eq('farm hey -e relative import exits 0', 0, code, "err=#{err.inspect}")
  assert_eq('farm hey -e relative import stdout', "7\n", out)

  # 6d. `hey -- -dash.hey arg1 --flag2` works cold (hey_run.hey) AND warm (hey_run_fast.c C fast path!)
  out, err, code = run_cmd(farm_env, File.join(sdk, 'bin/heyon'), '--', '-dash.hey', 'arg1', '--flag2', chdir: dash_dir)
  assert_eq('farm hey -- -dash.hey cold run exits 0', 0, code, "err=#{err.inspect}")
  assert_eq('farm hey -- -dash.hey cold run stdout', "[\"arg1\",\"--flag2\"]\n", out)
  assert_true('farm hey -- -dash.hey cold run compiled', err.include?('cache=miss'), "err=#{err.inspect}")

  calls_before_warm = File.exist?(hey_full_calls) ? File.readlines(hey_full_calls).length : 0
  out, err, code = run_cmd(farm_env, File.join(sdk, 'bin/heyon'), '--', '-dash.hey', 'warm1', '--warm2', chdir: dash_dir)
  calls_after_warm = File.exist?(hey_full_calls) ? File.readlines(hey_full_calls).length : 0
  assert_eq('farm hey -- -dash.hey warm C fast-path exits 0', 0, code, "err=#{err.inspect}")
  assert_eq('farm hey -- -dash.hey warm C fast-path stdout', "[\"warm1\",\"--warm2\"]\n", out)
  assert_true('farm hey -- -dash.hey warm run hits cache', err.include?('hey-run: cache=hit'), "err=#{err.inspect}")
  assert_eq('farm hey -- -dash.hey warm run served directly by hey_run_fast.c without spawning hey-full', calls_before_warm, calls_after_warm, "err=#{err.inspect}")

  # 6e. `hey -- build arg1` runs a file literally named `build` instead of subcommand `hey build`!
  File.write(File.join(dash_dir, 'build'), "#!/usr/bin/env hey\nimport 'stdlib:Cli'\nprogram\n  says 'file-build:' + to_json(Cli.args())\nend\n")
  out, err, code = run_cmd(farm_env, File.join(sdk, 'bin/heyon'), '--', 'build', 'target-arg', chdir: dash_dir)
  assert_eq('farm hey -- build runs script named build', 0, code, "err=#{err.inspect}")
  assert_eq('farm hey -- build stdout', "file-build:[\"target-arg\"]\n", out)
end

if $failures.empty?
  puts "\ncli_eval_and_flags_test: ALL PASS"
  exit 0
else
  warn "\ncli_eval_and_flags_test: #{$failures.length} FAILURE(S)"
  exit 1
end
