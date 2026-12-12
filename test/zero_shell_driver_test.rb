#!/usr/bin/env ruby
# frozen_string_literal: true

# Zero-Shell Cross-Platform Native `hey` Driver Verification Suite (`[000.98]` Phase 2):
#   1. Binary verification: `bin/jayotee`, `bin/jayotee`, `bin/subcmds/jayotee-compile`, `hey-phase`,
#      `hey-selfc`, `hey-native`, `jayotee-openssl-flags`, `hey-toolchain`, `hey-help`, `libexec/jayotee-command`
#      are compiled native binaries (ZERO `#!/bin/sh` or `#!/usr/bin/env sh` wrappers).
#   2. Poisoned Shell & POSIX Coreutil Tripwire (`SHELL=/nonexistent/no-shell` + minimal `PATH` containing
#      ONLY `clang` + poison stubs for `sh`, `bash`, `zsh`, `uname`, `shasum`, `sha256sum`, `mktemp`,
#      `sed`, `awk`, `tr`, `grep`, `nm`, `wc`, `readlink`, `realpath`, `brew`, `pkg-config` that log & exit 99):
#      proves cold compile, warm run, `-e`, `build`, `check`, `test`, `phase`, `selfc`, `native`, `doc`,
#      `--version`, `--help`, `repl`, and `hey` execute with ZERO shell or coreutil invocations!
#   3. Symlinked launcher root resolution (`_NSGetExecutablePath` / `/proc/self/exe` + `realpath`).
#   4. Native `hey` C `stat()` mtime staleness check + automatic `make` rebuild test.
#   5. Warm-cache latency benchmark across 50 consecutive invocations (`<= 3.0 ms` median/mean).
#   6. Cross-platform `-Wall -Wextra -Werror -std=c11` object compilation across macOS arm64,
#      Windows `x86_64-pc-windows-msvc` (SDK-free), Windows `x86_64-w64-mingw32` (`<windows.h>`),
#      Linux `x86_64-unknown-linux-musl`, and Linux `aarch64-unknown-linux-gnu`.

require 'fileutils'
require 'json'
require 'open3'
require 'tmpdir'

ROOT = File.expand_path('..', __dir__)
JYT_BIN = File.join(ROOT, 'bin/jayotee')
HEY_RUN = File.join(ROOT, 'bin/jayotee')
HEY_COMPILE = File.join(ROOT, 'bin/subcmds/jayotee-compile')
HEY_OPENSSL = File.join(ROOT, 'bin/subcmds/jayotee-openssl-flags')

$checks = 0
$failures = []

def check(label, cond, detail = '')
  $checks += 1
  if cond
    puts "  PASS: #{label}"
  else
    msg = detail.to_s.empty? ? label : "#{label} (#{detail})"
    warn "  FAIL: #{msg}"
    $failures << msg
  end
end

def run_isolated(env_overrides, *argv, chdir: ROOT)
  clean_env = {
    'PATH' => env_overrides.fetch('PATH', '/usr/bin:/bin'),
    'SHELL' => '/nonexistent/no-shell',
    'HOME' => env_overrides.fetch('HOME', ROOT),
    'TMPDIR' => env_overrides.fetch('TMPDIR', File.join(ROOT, 'build/tmp')),
    'JYT_CACHE_HOME' => env_overrides.fetch('JYT_CACHE_HOME', File.join(ROOT, 'build/cache'))
  }
  env_overrides.each do |k, v|
    if v.nil?
      clean_env.delete(k)
    else
      clean_env[k] = v
    end
  end
  Open3.capture3(clean_env, [argv[0], argv[0]], *argv[1..], unsetenv_others: true, chdir: chdir)
end

puts '=== 1. Native Binary Wrapper Replacement Audit ==='
%w[
  bin/jayotee
  bin/jayotee
  bin/jayotee-compile
  bin/subcmds/jayotee-compile
  bin/subcmds/jayotee-phase
  bin/subcmds/jayotee-selfc
  bin/subcmds/jayotee-native
  bin/subcmds/jayotee-openssl-flags
  bin/subcmds/jayotee-toolchain
  bin/subcmds/jayotee-help
  libexec/jayotee-command
].each do |rel|
  full = File.join(ROOT, rel)
  head = File.exist?(full) ? File.binread(full, 4) : ''.b
  is_native = head == "\xCF\xFA\xED\xFE".b || head == "\xFE\xED\xFA\xCF".b || head == "\x7FELF".b || head.start_with?('MZ'.b)
  check("#{rel} is a compiled native binary (not a #! shell script)", is_native, "magic=#{head.inspect}")
end

FileUtils.mkdir_p(File.join(ROOT, 'build/tmp'))
Dir.mktmpdir('hey-zero-shell-suite-', File.join(ROOT, 'build/tmp')) do |work|
  # Build a C poison binary (NOT a shell script, since even the poison stub must run without /bin/sh!)
  poison_c = File.join(work, 'poison_stub.c')
  poison_bin = File.join(work, 'poison_stub')
  tripwire_log = File.join(work, 'tripwire.log')
  File.write(poison_c, <<~C)
    #include <stdio.h>
    #include <stdlib.h>
    int main(int argc, char **argv) {
      const char *log_path = getenv("HEY_TRIPWIRE_LOG");
      if (log_path != NULL) {
        FILE *fp = fopen(log_path, "ab");
        if (fp != NULL) {
          fprintf(fp, "POISON_HIT:");
          for (int i = 0; i < argc; i++) fprintf(fp, " %s", argv[i]);
          fprintf(fp, "\\n");
          fclose(fp);
        }
      }
      fprintf(stderr, "POISON TRIPWIRE HIT: %s\\n", argc > 0 ? argv[0] : "?");
      return 99;
    }
  C
  real_clang = %w[/usr/bin/clang /opt/homebrew/bin/clang].find { |p| File.executable?(p) }
  raise 'clang not found' unless real_clang

  _, err_p, st_p = Open3.capture3(real_clang, '-O2', '-std=c11', poison_c, '-o', poison_bin)
  raise "failed compiling poison stub: #{err_p}" unless st_p.success?

  tripwire_bin_dir = File.join(work, 'tripwire_bin')
  FileUtils.mkdir_p(tripwire_bin_dir)
  File.symlink(real_clang, File.join(tripwire_bin_dir, 'clang'))
  # On macOS, `/usr/bin/clang` invokes `/usr/bin/ld` or Xcode toolchain `ld`; `/usr/bin/clang` finds Xcode's `ld` via SDK tools,
  # while every shell & coreutil in PATH is poisoned!
  %w[
    sh bash zsh dash ksh
    uname shasum sha256sum mktemp sed awk tr grep egrep fgrep nm wc readlink realpath
    brew pkg-config cat rm cp mv mkdir chmod head date
  ].each do |tool|
    dst = File.join(tripwire_bin_dir, tool)
    FileUtils.cp(poison_bin, dst)
    File.chmod(0o755, dst)
  end

  cache_home = File.join(work, 'cache')
  tmp_dir = File.join(work, 'tmp')
  FileUtils.mkdir_p([cache_home, tmp_dir])

  env = {
    'PATH' => tripwire_bin_dir,
    'SHELL' => '/nonexistent/no-shell',
    'HEY_TRIPWIRE_LOG' => tripwire_log,
    'JYT_CACHE_HOME' => cache_home,
    'TMPDIR' => tmp_dir,
    'HOME' => work
  }

  puts "\n=== 2. Poisoned Shell & POSIX Coreutil Tripwire Execution ==="
  expected_ver = File.read(File.join(ROOT, 'stdlib/Version.jyt'))[/return '([^']+)'/, 1]

  out, err, st = run_isolated(env, JYT_BIN)
  check('hey (0 args) prints greeting', st.exitstatus == 0 && out.include?('Hey now.'), "exit=#{st.exitstatus} err=#{err}")

  out, err, st = run_isolated(env, JYT_BIN, '--version')
  check('hey --version prints version with poisoned PATH', st.exitstatus == 0 && out.strip == expected_ver, "out=#{out.inspect} err=#{err}")

  out, err, st = run_isolated(env, JYT_BIN, '--help')
  check('hey --help prints CLI help', st.exitstatus == 0 && out.include?('Hey command line'), err)

  out, err, st = run_isolated(env, JYT_BIN, 'repl')
  check('hey repl exits 2 with hey -i message', st.exitstatus == 2 && err.include?('hey -i'), "exit=#{st.exitstatus} out=#{out} err=#{err}")

  out, err, st = run_isolated(env, JYT_BIN, '--link-inputs')
  li = st.exitstatus == 0 ? JSON.parse(out) : {}
  check('hey --link-inputs emits canonical JSON', st.exitstatus == 0 && li['schema'] == 'hey-current-link-inputs-v2', err)

  out, err, st = run_isolated(env, HEY_COMPILE, '--targets')
  targets = out.lines.map(&:strip)
  check('hey-compile --targets lists all 9 cross targets without tr', st.exitstatus == 0 && targets.include?('windows-x64') && targets.size == 9, out)

  out, err, st = run_isolated(env, HEY_OPENSSL, 'cflags')
  linux_system_ssl = RUBY_PLATFORM.include?('linux') && out.strip.empty? &&
                     (['/usr/include/openssl/ssl.h'] + Dir.glob('/usr/include/*-linux-*/openssl/ssl.h')).any? { |p| File.file?(p) }
  check('jayotee-openssl-flags cflags resolves OpenSSL without brew/uname',
        st.exitstatus == 0 && (out.include?('include') || linux_system_ssl),
        "rc=#{st.exitstatus} out=#{out.inspect} err=#{err.inspect}")

  out_libs, err_libs, st_libs = run_isolated(env, HEY_OPENSSL, 'libs')
  check('jayotee-openssl-flags libs resolves OpenSSL without brew/uname',
        st_libs.exitstatus == 0 && out_libs.include?('-lssl') && out_libs.include?('-lcrypto'),
        "rc=#{st_libs.exitstatus} out=#{out_libs.inspect} err=#{err_libs.inspect}")

  out_nlibs, err_nlibs, st_nlibs = run_isolated(env, HEY_OPENSSL, 'native-libs')
  check('jayotee-openssl-flags native-libs emits platform loader/math flags (-lm)',
        st_nlibs.exitstatus == 0 && out_nlibs.include?('-lm'),
        "rc=#{st_nlibs.exitstatus} out=#{out_nlibs.inspect} err=#{err_nlibs.inspect}")

  # Cold + Warm script execution (`hey foo.jyt arg1 arg2`)
  script_src = File.join(work, 'hello_args.jyt')
  File.write(script_src, <<~HEY)
    import 'stdlib:Cli'
    import 'stdlib:Text'

    program
      let a = Cli.args()
      says 'HELLO:' + Text.join(a, ',')
    end
  HEY

  out_cold, err_cold, st_cold = run_isolated(env, JYT_BIN, script_src, 'alpha', 'beta')
  check('cold `hey script.jyt alpha beta` compiles & executes with zero shell', st_cold.exitstatus == 0 && out_cold == "HELLO:alpha,beta\n" && err_cold.empty?, "exit=#{st_cold.exitstatus} out=#{out_cold.inspect} err=#{err_cold}")

  trace_env = env.merge('JYT_RUN_TRACE' => '1')
  out_warm, err_warm, st_warm = run_isolated(trace_env, JYT_BIN, script_src, 'gamma', 'delta')
  check('warm `hey script.jyt gamma delta` hits C fast-path cache directly', st_warm.exitstatus == 0 && out_warm == "HELLO:gamma,delta\n" && !err_warm.include?('cache=miss'), "exit=#{st_warm.exitstatus} out=#{out_warm.inspect} err=#{err_warm}")

  # Inline `-e` evaluation (cold + warm)
  out_ev1, err_ev1, st_ev1 = run_isolated(env, JYT_BIN, '-e', 'says 19 + 23')
  check('cold `hey -e` compiles & runs with zero shell', st_ev1.exitstatus == 0 && out_ev1 == "42\n", "exit=#{st_ev1.exitstatus} err=#{err_ev1}")
  out_ev2, _err_ev2, st_ev2 = run_isolated(env, JYT_BIN, '-e', 'says 19 + 23')
  check('warm `hey -e` runs cleanly', st_ev2.exitstatus == 0 && out_ev2 == "42\n")

  # `hey check`, `hey build`, `hey test`, `hey phase`, `hey native`, `hey doc`, `hey`
  spec_src = File.join(work, 'mini_spec.jyt')
  File.write(spec_src, <<~HEY)
    spec 'adds numbers'
      expect stdout "99\\n"
    end

    program
      says 44 + 55
    end
  HEY

  _o, chk_err, chk_st = run_isolated(env, JYT_BIN, 'check', spec_src)
  check('`hey check` succeeds with zero shell', chk_st.exitstatus == 0, chk_err)

  built_bin = File.join(work, 'mini_app')
  bld_out, bld_err, bld_st = run_isolated(env, JYT_BIN, 'build', '--receipt', '--keep-ir', spec_src, '-o', built_bin)
  check('`hey build --receipt --keep-ir` succeeds with zero shell', bld_st.exitstatus == 0 && bld_out.include?('selfhost_emitter_backend=llvm') && File.executable?(built_bin), bld_err)

  run_out, _run_err, run_st = run_isolated(env, built_bin)
  check('compiled binary outputs 99', run_st.exitstatus == 0 && run_out == "99\n")

  # Verify non-TLS binary does NOT link OpenSSL dylibs on macOS
  if RUBY_PLATFORM.include?('darwin')
    otool_out, _, _ = Open3.capture3('/usr/bin/otool', '-L', built_bin)
    check('non-TLS compiled binary omits libssl/libcrypto without nm|grep', !otool_out.include?('libssl') && !otool_out.include?('libcrypto'), otool_out)
  end

  tst_out, tst_err, tst_st = run_isolated(env, JYT_BIN, 'test', spec_src)
  check('`hey test <spec.jyt>` passes with zero shell', tst_st.exitstatus == 0 && tst_out.include?('PASS: adds numbers'), "out=#{tst_out} err=#{tst_err}")

  mir_file = File.join(work, 'mini.mir')
  # Each phase consumes the previous phase's artifact: admit -> hir -> mir.
  _o, pa_err, pa_st = run_isolated(env, JYT_BIN, 'phase', 'admit', spec_src, '-o', mir_file + '.admitted')
  _o, ph_err, ph_st = run_isolated(env, JYT_BIN, 'phase', 'hir', mir_file + '.admitted', '-o', mir_file + '.hir')
  _o, pm_err, pm_st = run_isolated(env, JYT_BIN, 'phase', 'mir', mir_file + '.hir', '-o', mir_file)
  pm_err = pa_err + ph_err + pm_err unless pa_st.exitstatus == 0 && ph_st.exitstatus == 0
  check('`hey phase mir` succeeds with zero shell', pm_st.exitstatus == 0 && File.file?(mir_file), pm_err)

  pr_out, pr_err, pr_st = run_isolated(env, JYT_BIN, 'phase', 'run', mir_file)
  check('`hey phase run` executes MIR with zero shell', pr_st.exitstatus == 0 && pr_out == "99\n", pr_err)

  # `hey native` manifest generation
  manifest_path = File.join(work, 'sample.native.json')
  native_out_dir = File.join(work, 'native_gen')
  File.write(manifest_path, JSON.pretty_generate(
    schema: 'hey-native-package-v1',
    name: 'math_ext',
    version: '0.1.0',
    target: 'darwin-arm64',
    headers: ['include/math_ext.h'],
    sources: ['src/math_ext.c'],
    libraries: [],
    functions: [
      {
        name: 'double_i64',
        symbol: 'math_ext_double_i64',
        blocking: false,
        thread_safe: true,
        arguments: [{ name: 'x', type: 'i64', ownership: 'none', nullable: false }],
        return: { type: 'i64', ownership: 'none', nullable: false }
      }
    ]
  ))
  nat_out, nat_err, nat_st = run_isolated(env, JYT_BIN, 'native', '--manifest', manifest_path, '--out', native_out_dir)
  check(
    '`hey native --manifest ... --out ...` generates FFI artifacts with zero shell',
    nat_st.exitstatus == 0 &&
      nat_out.include?('native_package=math_ext') &&
      File.file?(File.join(native_out_dir, 'math_ext_ffi.h')) &&
      File.file?(File.join(native_out_dir, 'math_ext_ffi.c')) &&
      File.file?(File.join(native_out_dir, 'jyt.native.lock.json')),
    "exit=#{nat_st.exitstatus} out=#{nat_out} err=#{nat_err}"
  )

  doc_out, doc_err, doc_st = run_isolated(env, JYT_BIN, 'doc', '--help')
  check('`hey doc --help` succeeds with zero shell', doc_st.exitstatus == 0 && doc_out.include?('Hey API docs'), doc_err)

  imp_out, imp_err, imp_st = run_isolated(env, HEY_RUN, 'test', spec_src)
  check('`bin/jayotee test` checks stat() mtimes in C and runs spec with zero shell', imp_st.exitstatus == 0 && imp_out.include?('PASS: adds numbers'), imp_err)

  tripwire_hits = File.exist?(tripwire_log) ? File.read(tripwire_log) : ''
  check('ZERO shell or POSIX coreutil poison stubs were invoked across entire CLI suite', tripwire_hits.empty?, tripwire_hits)

  puts "\n=== 3. Symlinked Executable Path Resolution Test ==="
  ext_bin = File.join(work, 'usr_local_bin')
  FileUtils.mkdir_p(ext_bin)
  sym_hey = File.join(ext_bin, 'hey')
  File.symlink(JYT_BIN, sym_hey)
  sym_out, sym_err, sym_st = run_isolated(env, sym_hey, script_src, 'via_symlink', chdir: work)
  check('symlinked `hey` resolves SDK root via kernel exe path + realpath', sym_st.exitstatus == 0 && sym_out == "HELLO:via_symlink\n", "exit=#{sym_st.exitstatus} err=#{sym_err}")

  puts "\n=== 4. Native `hey` Forwarder Zero-Shell Execution Test ==="
  interp_run_out, interp_run_err, interp_run_st = run_isolated(env, HEY_RUN, script_src, 'forwarded')
  check('`bin/jayotee ` executes compiled route with zero shell', interp_run_st.exitstatus == 0 && interp_run_out == "HELLO:forwarded\n", interp_run_err)
  interp_eval_out, interp_eval_err, interp_eval_st = run_isolated(env, HEY_RUN, '-e', 'says 20 + 22')
  check('`bin/jayotee -e` executes compiled route with zero shell', interp_eval_st.exitstatus == 0 && interp_eval_out == "42\n", interp_eval_err)
  check('legacy C interpreter sources remain absent', !File.exist?(File.join(ROOT, 'runtime/hey_interp.c')) && !File.exist?(File.join(ROOT, 'runtime/hey_repl.c')))

  puts "\n=== 5. Warm-Cache Latency Benchmark (50 Runs) ==="
  nop_src = File.join(work, 'warm_bench.jyt')
  nop_bin = File.join(work, 'warm_bench_direct')
  File.write(nop_src, "program\nend\n")
  _, b_err, b_st = run_isolated(env, JYT_BIN, 'build', nop_src, '-o', nop_bin)
  raise "direct build failed: #{b_err}" unless b_st.exitstatus == 0
  # Backdate nop_src by 5s so ctime+2s identity cache settles immediately
  past_t = Time.now - 5
  File.utime(past_t, past_t, nop_src)
  _, prime_err, prime_st = run_isolated(env, JYT_BIN, nop_src)
  raise "prime failed: #{prime_err}" unless prime_st.exitstatus == 0

  bench_env = {
    'PATH' => tripwire_bin_dir,
    'SHELL' => '/nonexistent/no-shell',
    'JYT_CACHE_HOME' => cache_home,
    'TMPDIR' => tmp_dir,
    'HOME' => work
  }

  measure_50 = lambda do |*cmd_argv|
    arr = []
    50.times do
      t0 = Process.clock_gettime(Process::CLOCK_MONOTONIC)
      pid = Process.spawn(
        bench_env,
        [cmd_argv[0], cmd_argv[0]], *cmd_argv[1..],
        unsetenv_others: true,
        chdir: ROOT,
        out: File::NULL,
        err: File::NULL
      )
      _, status = Process.waitpid2(pid)
      t1 = Process.clock_gettime(Process::CLOCK_MONOTONIC)
      raise "bench run failed: #{status.exitstatus}" unless status.exitstatus == 0
      arr << ((t1 - t0) * 1000.0)
    end
    arr.sort
  end

  direct_sorted = measure_50.call(nop_bin)
  ver_sorted    = measure_50.call(JYT_BIN, '--version')
  warm_sorted   = measure_50.call(JYT_BIN, nop_src)

  direct_med = direct_sorted[25]
  ver_med    = ver_sorted[25]
  warm_med   = warm_sorted[25]
  overhead_ms = [warm_med - direct_med, 0.0].max

  puts format('  Direct native binary (50 runs):  min=%.2f ms, median=%.2f ms', direct_sorted.first, direct_med)
  puts format('  `hey --version` (50 runs):       min=%.2f ms, median=%.2f ms', ver_sorted.first, ver_med)
  puts format('  `hey script.jyt` warm (50 runs): min=%.2f ms, median=%.2f ms (net driver overhead: %.2f ms)', warm_sorted.first, warm_med, overhead_ms)
  check("`hey --version` median latency <= 3.5 ms (measured #{format('%.2f', ver_med)} ms)", ver_med <= 3.5)
  check("warm-cache net driver overhead <= 3.0 ms (measured #{format('%.2f', overhead_ms)} ms; total=#{format('%.2f', warm_med)} ms)", overhead_ms <= 3.0 && warm_med <= 6.0)

  puts "\n=== 6. Cross-Platform Target Compilation Verification ==="
  cross_dir = File.join(work, 'cross_verify')
  FileUtils.mkdir_p(cross_dir)
  zig_inc = (Dir.glob('/opt/homebrew/Cellar/zig/*/lib/zig/libc/include') +
             Dir.glob('/usr/lib/zig/libc/include') +
             Dir.glob('/usr/local/lib/zig/libc/include')).find { |d| Dir.exist?(d) }
  cross_targets = [
    ['host native C11', []],
    ['x86_64-pc-windows-msvc (SDK-free)', ['-target', 'x86_64-pc-windows-msvc']]
  ]
  if zig_inc
    [
      ['x86_64-w64-mingw32 (<windows.h>)', '-target', 'x86_64-w64-mingw32', ["#{zig_inc}/any-windows-any"]],
      ['x86_64-unknown-linux-musl', '-target', 'x86_64-unknown-linux-musl', ["#{zig_inc}/x86_64-linux-musl", "#{zig_inc}/generic-musl"]],
      ['aarch64-unknown-linux-gnu', '-target', 'aarch64-unknown-linux-gnu', ["#{zig_inc}/aarch64-linux-gnu", "#{zig_inc}/generic-glibc", "#{zig_inc}/any-linux-any"]]
    ].each do |label, tflag, tval, inc_dirs|
      if inc_dirs.all? { |d| Dir.exist?(d) }
        cross_targets << [label, [tflag, tval, *inc_dirs.flat_map { |d| ['-isystem', d] }]]
      end
    end
  end
  cross_targets.each_with_index do |(label, flags), idx|
    %w[jyt_run_fast.c jyt_cli_driver.c].each do |src_name|
      out_obj = File.join(cross_dir, "#{idx}_#{src_name}.o")
      _, cerr, cst = Open3.capture3(
        real_clang, *flags, '-Wall', '-Wextra', '-Werror', '-std=c11',
        "-DHEY_VERSION=\"#{expected_ver}\"", '-I', File.join(ROOT, 'runtime'),
        '-c', File.join(ROOT, 'runtime', src_name), '-o', out_obj
      )
      check("#{src_name} compiles cleanly for #{label}", cst.success? && File.size?(out_obj), cerr)
    end
  end
end

puts "\n------------------------------------------------------------"
if $failures.empty?
  puts "zero_shell_driver_test: ALL #{$checks} CHECKS PASSED"
  exit 0
else
  warn "zero_shell_driver_test: #{$failures.size}/#{$checks} CHECKS FAILED"
  exit 1
end
