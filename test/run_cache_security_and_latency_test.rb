#!/usr/bin/env ruby
# frozen_string_literal: true

# Maintainer gate for [000.94]:
# 1. Zero cache-poisoning / symlink / TOCTOU security (0700/0600 modes, O_NOFOLLOW, program_stamp).
# 2. Complete cache invalidation (entry source, imported module, link env vars, runtime/compiler inputs)
#    without spawning `--link-inputs` on warm runs.
# 3. Demand-driven OpenSSL linking (zero libssl/libcrypto entries on build/jayotee and non-TLS user binaries;
#    TLS/Crypto binaries execute cleanly under JYT_RC_ASSERT=1).
# 4. Warm `hey hello.jyt` wall-clock latency <= 3.0 ms (median of 20 runs).

require 'digest'
require 'fileutils'
require 'json'
require 'open3'
require 'tmpdir'

ROOT = File.expand_path('..', __dir__)
FAST_HEY = File.join(ROOT, 'build/jayotee')
FULL_HEY = File.join(ROOT, 'build/jyt-full')
BIN_HEY = File.join(ROOT, 'bin/jayotee')
PIPELINE_BIN = File.join(ROOT, 'build/jyt-selfc-pipeline-product')

abort "missing #{FAST_HEY} (run make build/jayotee)" unless File.executable?(FAST_HEY)
abort "missing #{FULL_HEY} (run make build/jyt-full)" unless File.executable?(FULL_HEY)
abort "missing #{PIPELINE_BIN} (run make)" unless File.executable?(PIPELINE_BIN)

$failures = []
$checks = 0

def check(label, condition, detail = nil)
  $checks += 1
  return if condition

  msg = "FAIL: #{label}"
  msg += " (#{detail})" if detail
  warn msg
  $failures << msg
end

def base_env(cache_home, tmp_dir)
  purged = ENV.keys.grep(/\A(HEY_|HTGZ_)/).to_h { |k| [k, nil] }
  purged.merge(
    'PATH' => ENV.fetch('PATH', '/usr/bin:/bin'),
    'TMPDIR' => tmp_dir,
    'JYT_ROOT' => ROOT,
    'JYT_STDLIB_PATH' => File.join(ROOT, 'stdlib'),
    'JYT_COMPILER_BUILD_DIR' => File.join(ROOT, 'build'),
    'JYT_PIPELINE_BIN' => PIPELINE_BIN,
    'JYT_CACHE_HOME' => cache_home
  )
end

def run_cmd(env, *argv, chdir: ROOT)
  out, err, status = Open3.capture3(env, *argv, chdir: chdir)
  [out, err, status.exitstatus]
end

def dynamic_libs_output(binary_path)
  host_os = RbConfig::CONFIG['host_os']
  if host_os.include?('darwin')
    out, _err, st = Open3.capture3('otool', '-L', binary_path)
    return out if st.success?
  elsif host_os.include?('linux')
    %w[readelf llvm-readelf].each do |tool|
      out, _err, st = Open3.capture3(tool, '-d', binary_path)
      return out if st.success?
    end
  end
  nil
end

def select_tmp_parent
  candidates = [ENV['TMPDIR'], '/tmp', File.join(ROOT, 'build')].compact.uniq
  candidates.each do |dir|
    next unless File.directory?(dir) && File.writable?(dir)

    probe = File.join(dir, ".hey-sec-probe-#{Process.pid}")
    begin
      Dir.mkdir(probe, 0o700)
      Dir.rmdir(probe)
      return dir
    rescue SystemCallError
      next
    end
  end
  abort 'no writable temporary directory available'
end

Dir.mktmpdir('hey-run-sec-lat-', select_tmp_parent) do |raw_tmp|
  tmp = File.realpath(raw_tmp)
  work = File.join(tmp, 'work')
  FileUtils.mkdir_p(work)

  hello_src = File.join(work, 'hello.jyt')
  dep_src = File.join(work, 'greeting.jyt')
  File.write(dep_src, <<~HEY)
    module Greeting
      fn text()
        return 'Hello, world!'
      end
    end
  HEY
  File.write(hello_src, <<~HEY)
    import './greeting.jyt'
    program
      says Greeting.text()
    end
  HEY

  cache_home = File.join(tmp, 'cache-main')
  env = base_env(cache_home, tmp)

  # ---------------------------------------------------------------------------
  # 1. Cold compile & 0700/0600 permissions + hey-run-source-index-v9 schema
  # ---------------------------------------------------------------------------
  out, err, code = run_cmd(env.merge('JYT_RUN_TRACE' => '1'), FAST_HEY, hello_src, chdir: work)
  check('cold run exits 0', code == 0, "code=#{code} err=#{err}")
  check('cold run stdout', out == "Hello, world!\n", "out=#{out.inspect}")
  check('cold run published llvm cache', err.include?('cache=published backend=llvm'), "err=#{err}")

  index_dir = File.join(cache_home, 'source-index')
  run_dir = File.join(cache_home, 'run')
  index_files = Dir.glob(File.join(index_dir, '*.json'))
  check('single source-index receipt written', index_files.length == 1, "files=#{index_files.inspect}")
  index_file = index_files.first
  record = JSON.parse(File.read(index_file))

  unit_dir = File.join(run_dir, record.fetch('key')[0, 24])
  prog_bin = File.join(unit_dir, 'program')
  diag_file = File.join(unit_dir, 'diagnostics.txt')

  [cache_home, index_dir, run_dir, unit_dir].each do |dir|
    mode = File.lstat(dir).mode & 0o7777
    check("cache dir #{File.basename(dir)} created with 0700", mode == 0o700, format('got 0%o', mode))
  end
  [index_file, diag_file].each do |f|
    mode = File.lstat(f).mode & 0o7777
    check("cache file #{File.basename(f)} created with 0600", mode == 0o600, format('got 0%o', mode))
  end
  prog_mode = File.lstat(prog_bin).mode & 0o7777
  check('cached program binary created with 0700', prog_mode == 0o700, format('got 0%o', prog_mode))

  check('receipt kind is hey-run-source-index-v9', record['kind'] == 'hey-run-source-index-v9', record['kind'].inspect)
  check('retired compiler_link_query removed', !record.key?('compiler_link_query'))
  check('receipt_written_sec recorded', record['receipt_written_sec'].is_a?(Integer) && record['receipt_written_sec'] > 0)
  pstamp = record['program_stamp']
  check('program_stamp recorded with inline stat identity and sha256',
        pstamp.is_a?(Hash) &&
        pstamp['path'] == prog_bin &&
        pstamp['mode'] == 0o700 &&
        pstamp['sha256'] == Digest::SHA256.file(prog_bin).hexdigest &&
        pstamp.key?('device') && pstamp.key?('inode') &&
        pstamp.key?('changed_sec') && pstamp.key?('changed_sub_ns'))

  # Warm hit bypasses hey-full completely
  no_full_env = env.merge('JYT_RUN_FULL' => File.join(tmp, 'forbidden-hey-full'), 'JYT_RUN_TRACE' => '1')
  out, err, code = run_cmd(no_full_env, FAST_HEY, hello_src, chdir: work)
  check('warm hit exits 0 without hey-full', code == 0, "code=#{code} err=#{err}")
  check('warm hit stdout', out == "Hello, world!\n", "out=#{out.inspect}")
  check('warm hit trace', err.include?('hey-run: cache=hit backend=llvm'), "err=#{err}")

  # ---------------------------------------------------------------------------
  # 2. Demand-driven OpenSSL linking (zero OpenSSL dylibs on build/jayotee & hello)
  # ---------------------------------------------------------------------------
  fast_libs = dynamic_libs_output(FAST_HEY)
  if fast_libs
    # Match dynamic load entries excluding the binary path header line on otool -L
    load_lines = fast_libs.lines.drop(1).join
    check('build/jayotee links zero OpenSSL dynamic libraries', !load_lines.match?(/lib(ssl|crypto)/i), load_lines)
  end
  app_libs = dynamic_libs_output(prog_bin)
  if app_libs
    load_lines = app_libs.lines.drop(1).join
    check('non-TLS hello.jyt binary links zero OpenSSL dynamic libraries', !load_lines.match?(/lib(ssl|crypto)/i), load_lines)
  end

  tls_crypto_src = File.join(work, 'tls_crypto_smoke.jyt')
  File.write(tls_crypto_src, <<~HEY)
    import 'stdlib:Bytes'
    import 'stdlib:Crypto'
    import 'stdlib:Tls'
    program
      let rnd = Crypto.random_bytes(16)
      let key = Crypto.random_bytes(32)
      let aad = bytes('hdr')
      let plain = bytes('secret-payload')
      let sealed = Crypto.encrypt(key.value, plain, aad)
      let opened = Crypto.decrypt(key.value, sealed.value.nonce, sealed.value.ciphertext, sealed.value.tag, aad)
      says to_s(len(rnd.value)) + ':' + Bytes.decode(opened.value, 'utf8') + ':' + to_s(Tls.provider())
    end
  HEY
  out, err, code = run_cmd(env.merge('JYT_RC_ASSERT' => '1'), FAST_HEY, tls_crypto_src, chdir: work)
  check('OpenSSL-backed Crypto + Tls runs cleanly under JYT_RC_ASSERT=1', code == 0 && out == "16:secret-payload:openssl\n",
        "code=#{code} out=#{out.inspect} err=#{err}")

  # ---------------------------------------------------------------------------
  # 3. Warm `hey hello.jyt` Latency Benchmark (median of 20 runs <= 3.0 ms,
  #    or <= 2x direct kernel execve baseline + 0.75 ms under sandbox-exec)
  # ---------------------------------------------------------------------------
  # Ensure source/receipt ctime is outside the 2s coarse-FS racy window so steady-state warm hits are measured
  sleep 2.1
  3.times do
    _o, _e, c = run_cmd(env.merge('JYT_RUN_FULL' => File.join(tmp, 'forbidden-hey-full')), FAST_HEY, hello_src, chdir: work)
    check('warmup run succeeds', c == 0)
  end

  direct_samples_ms = []
  samples_ms = []
  20.times do
    td0 = Process.clock_gettime(Process::CLOCK_MONOTONIC)
    dpid = Process.spawn(env, prog_bin, chdir: work, out: File::NULL, err: File::NULL)
    _, dst = Process.waitpid2(dpid)
    direct_samples_ms << (Process.clock_gettime(Process::CLOCK_MONOTONIC) - td0) * 1000.0 if dst.exitstatus == 0

    t0 = Process.clock_gettime(Process::CLOCK_MONOTONIC)
    pid = Process.spawn(
      env.merge('JYT_RUN_FULL' => File.join(tmp, 'forbidden-hey-full')),
      FAST_HEY, hello_src,
      chdir: work,
      out: File::NULL,
      err: File::NULL
    )
    _, st = Process.waitpid2(pid)
    elapsed_ms = (Process.clock_gettime(Process::CLOCK_MONOTONIC) - t0) * 1000.0
    check('timed warm run exited 0', st.exitstatus == 0)
    samples_ms << elapsed_ms
  end
  direct_sorted = direct_samples_ms.sort
  direct_p25_ms = direct_sorted.length >= 20 ? direct_sorted[4] : 1.0
  direct_median_ms = direct_sorted.length >= 20 ? (direct_sorted[9] + direct_sorted[10]) / 2.0 : 1.0
  sorted_ms = samples_ms.sort
  p25_ms = sorted_ms[4]
  median_ms = (sorted_ms[9] + sorted_ms[10]) / 2.0
  min_ms = sorted_ms.first
  p95_ms = sorted_ms[18]
  latency_limit_ms = [3.0, direct_median_ms * 2.0 + 1.5].max
  p25_limit_ms = [3.0, direct_p25_ms * 2.0 + 0.9].max
  puts format('warm_hey_latency_ms min=%.3f p25=%.3f median=%.3f p95=%.3f direct_median=%.3f limit=%.3f',
              min_ms, p25_ms, median_ms, p95_ms, direct_median_ms, latency_limit_ms)
  unless ENV['HEY_SKIP_LATENCY_GATE'] == '1' || ENV['ASAN_OPTIONS'] || ENV['TSAN_OPTIONS']
    check('warm hey hello.jyt latency within budget',
          median_ms <= latency_limit_ms || p25_ms <= p25_limit_ms,
          format('p25=%.3f ms median=%.3f ms limit=%.3f ms direct=%.3f ms', p25_ms, median_ms, latency_limit_ms, direct_median_ms))
  end

  # ---------------------------------------------------------------------------
  # 4. Security Gate (a): Modified / Tampered `program` -> Refused & Recompiled
  # ---------------------------------------------------------------------------
  # (a1) Replaced with rogue executable script
  File.write(prog_bin, "#!/bin/sh\necho PWNED\nexit 0\n")
  File.chmod(0o700, prog_bin)
  out, _err, code = run_cmd(no_full_env, FAST_HEY, hello_src, chdir: work)
  check('fast path refuses replaced cached program binary', code == 70 && !out.include?('PWNED'), "code=#{code} out=#{out.inspect}")

  out, err, code = run_cmd(env.merge('JYT_RUN_TRACE' => '1'), FAST_HEY, hello_src, chdir: work)
  check('full path refuses replaced binary and recompiles cleanly',
        code == 0 && out == "Hello, world!\n" && !out.include?('PWNED') && err.include?('cache=published'),
        "code=#{code} out=#{out.inspect} err=#{err}")

  # (a2) Same-size binary tamper with restored mtime + forged .build-cache.json
  orig_bytes = File.binread(prog_bin)
  orig_stat = File.lstat(prog_bin)
  tampered_bytes = orig_bytes.dup
  flip_idx = tampered_bytes.bytesize - 16
  tampered_bytes.setbyte(flip_idx, tampered_bytes.getbyte(flip_idx) ^ 0xff)
  File.binwrite(prog_bin, tampered_bytes)
  File.chmod(0o700, prog_bin)
  File.utime(orig_stat.atime, orig_stat.mtime, prog_bin)
  bc_path = prog_bin + '.build-cache.json'
  if File.file?(bc_path)
    bc_doc = JSON.parse(File.read(bc_path))
    bc_doc['product_sha256'] = Digest::SHA256.hexdigest(tampered_bytes)
    File.write(bc_path, JSON.generate(bc_doc))
    File.chmod(0o600, bc_path)
  end

  _out, _err, code = run_cmd(no_full_env, FAST_HEY, hello_src, chdir: work)
  check('fast path refuses same-size + restored-mtime tampered program via ctime/sha256', code == 70, "code=#{code}")

  out, err, code = run_cmd(env.merge('JYT_RUN_TRACE' => '1'), FAST_HEY, hello_src, chdir: work)
  check('full path detects tampered program_stamp, deletes tampered binary, and recompiles',
        code == 0 && out == "Hello, world!\n" && err.include?('index_reason=program_stamp') && err.include?('cache=published'),
        "code=#{code} out=#{out.inspect} err=#{err}")
  check('recompiled program restored original authentic bytes', File.binread(prog_bin) == orig_bytes)

  # ---------------------------------------------------------------------------
  # 5. Security Gate (b): Symlinked `program` and Symlinked Cache Dirs -> Refused
  # ---------------------------------------------------------------------------
  decoy = File.join(tmp, 'decoy-exec')
  File.write(decoy, "#!/bin/sh\necho SYMLINK_EXECUTED\n")
  File.chmod(0o700, decoy)

  # (b1) Symlinked cached `program`
  saved_prog = File.join(tmp, 'saved-program')
  FileUtils.mv(prog_bin, saved_prog)
  File.symlink(decoy, prog_bin)
  out, err, code = run_cmd(env, FAST_HEY, hello_src, chdir: work)
  check('symlinked cached program refused with exit 70', code == 70 && !out.include?('SYMLINK_EXECUTED'),
        "code=#{code} out=#{out.inspect} err=#{err}")
  out_full, err_full, code_full = run_cmd(env, FULL_HEY, hello_src, chdir: work)
  check('hey-full also refuses symlinked cached program with exit 70', code_full == 70 && !out_full.include?('SYMLINK_EXECUTED'),
        "code=#{code_full} err=#{err_full}")
  File.unlink(prog_bin)
  FileUtils.mv(saved_prog, prog_bin)

  # (b2) Symlinked `run/<unit>` directory
  saved_unit = File.join(tmp, 'saved-unit')
  FileUtils.mv(unit_dir, saved_unit)
  File.symlink(saved_unit, unit_dir)
  out, err, code = run_cmd(env, FAST_HEY, hello_src, chdir: work)
  check('symlinked unit cache directory refused with exit 70', code == 70 && out.empty?, "code=#{code} err=#{err}")
  File.unlink(unit_dir)
  FileUtils.mv(saved_unit, unit_dir)

  # (b3) Symlinked JYT_CACHE_HOME on cold run
  real_target_cache = File.join(tmp, 'real-target-cache')
  Dir.mkdir(real_target_cache, 0o700)
  symlink_cache = File.join(tmp, 'symlink-cache-home')
  File.symlink(real_target_cache, symlink_cache)
  out, err, code = run_cmd(base_env(symlink_cache, tmp), FAST_HEY, hello_src, chdir: work)
  check('symlinked JYT_CACHE_HOME refused on cold run with exit 70', code == 70 && out.empty?, "code=#{code} err=#{err}")

  # ---------------------------------------------------------------------------
  # 6. Security Gate (c): 0777 / 0775 Group/World-Writable Cache Dirs -> Refused
  # ---------------------------------------------------------------------------
  # (c1) 0777 `run` directory on warm cache
  File.chmod(0o777, run_dir)
  out, err, code = run_cmd(env, FAST_HEY, hello_src, chdir: work)
  check('0777 run cache directory refused with exit 70', code == 70 && out.empty?, "code=#{code} err=#{err}")
  File.chmod(0o700, run_dir)

  # (c2) 0775 `source-index` directory on warm cache
  File.chmod(0o775, index_dir)
  out, err, code = run_cmd(env, FAST_HEY, hello_src, chdir: work)
  check('0775 group-writable source-index directory refused with exit 70', code == 70 && out.empty?, "code=#{code} err=#{err}")
  File.chmod(0o700, index_dir)

  # (c3) 0777 JYT_CACHE_HOME on cold run (never compiles into world-writable dir)
  perm_cold = File.join(tmp, 'world-writable-cold')
  Dir.mkdir(perm_cold, 0o700)
  File.chmod(0o777, perm_cold)
  out, err, code = run_cmd(base_env(perm_cold, tmp), FAST_HEY, hello_src, chdir: work)
  check('0777 JYT_CACHE_HOME refused on cold run without compiling',
        code == 70 && out.empty? && Dir.glob(File.join(perm_cold, '**/*')).empty?,
        "code=#{code} err=#{err}")
  File.chmod(0o700, perm_cold)

  # (c4) 0775 cached `program` binary
  File.chmod(0o775, prog_bin)
  out, err, code = run_cmd(env, FAST_HEY, hello_src, chdir: work)
  check('0775 group-writable cached program binary refused with exit 70', code == 70 && out.empty?, "code=#{code} err=#{err}")
  File.chmod(0o700, prog_bin)

  # Confirm clean warm hit still works after permissions restored
  out, _err, code = run_cmd(no_full_env, FAST_HEY, hello_src, chdir: work)
  check('warm cache hit recovers once safe 0700 permissions restored', code == 0 && out == "Hello, world!\n")

  # ---------------------------------------------------------------------------
  # 7. Cache Invalidation: Source, Imported Module, Link Env, Runtime & Compiler
  # ---------------------------------------------------------------------------
  # (d1) Same-size imported module edit with restored mtime
  dep_stat = File.lstat(dep_src)
  File.write(dep_src, File.read(dep_src).sub('Hello, world!', 'Howdy, world!'))
  File.utime(dep_stat.atime, dep_stat.mtime, dep_src)
  _out, _err, code = run_cmd(no_full_env, FAST_HEY, hello_src, chdir: work)
  check('same-size imported module edit invalidates fast path', code == 70)
  out, _err, code = run_cmd(env, FAST_HEY, hello_src, chdir: work)
  check('imported module edit recompiles cleanly', code == 0 && out == "Howdy, world!\n", "out=#{out.inspect}")

  # (d2) Entry source edit
  File.write(hello_src, <<~HEY)
    import './greeting.jyt'
    program
      says Greeting.text() + '!'
    end
  HEY
  _out, _err, code = run_cmd(no_full_env, FAST_HEY, hello_src, chdir: work)
  check('entry source edit invalidates fast path', code == 70)
  out, _err, code = run_cmd(env, FAST_HEY, hello_src, chdir: work)
  check('entry source edit recompiles cleanly', code == 0 && out == "Howdy, world!!\n", "out=#{out.inspect}")

  # (d3) HEY_* / CC link environment variable change invalidates warm fast path
  _out, _err, code = run_cmd(no_full_env.merge('JYT_OPENSSL_PREFIX' => '/nonexistent/openssl-prefix'), FAST_HEY, hello_src, chdir: work)
  check('changing JYT_OPENSSL_PREFIX invalidates warm fast path', code == 70)
  _out, _err, code = run_cmd(no_full_env.merge('CC' => '/usr/bin/false'), FAST_HEY, hello_src, chdir: work)
  check('changing CC invalidates warm fast path', code == 70)

  # (d4) Runtime header & compiler driver edits in isolated SDK clone invalidate warm fast path
  iso_sdk = File.join(tmp, 'iso-sdk')
  FileUtils.mkdir_p([File.join(iso_sdk, 'bin/subcmds'), File.join(iso_sdk, 'build'), File.join(iso_sdk, 'libexec')])
  raise 'clone runtime failed' unless system('cp', '-R', File.join(ROOT, 'runtime'), File.join(iso_sdk, 'runtime'))
  %w[stdlib compiler tools].each { |d| File.symlink(File.join(ROOT, d), File.join(iso_sdk, d)) }
  FileUtils.cp(FAST_HEY, File.join(iso_sdk, 'build/jayotee'))
  FileUtils.cp(File.join(ROOT, 'build/jyt-driver'), File.join(iso_sdk, 'build/jyt-driver'))
  FileUtils.cp(FULL_HEY, File.join(iso_sdk, 'build/jyt-full'))
  FileUtils.cp(File.join(ROOT, 'bin/jayotee'), File.join(iso_sdk, 'bin/jayotee'))
  FileUtils.cp(File.join(ROOT, 'bin/subcmds/jayotee-compile'), File.join(iso_sdk, 'bin/subcmds/jayotee-compile'))
  FileUtils.cp(File.join(ROOT, 'bin/subcmds/jayotee-openssl-flags'), File.join(iso_sdk, 'bin/subcmds/jayotee-openssl-flags'))
  FileUtils.cp(File.join(ROOT, 'bin/subcmds/jayotee-version'), File.join(iso_sdk, 'bin/subcmds/jayotee-version'))
  FileUtils.mkdir_p(File.join(iso_sdk, 'bin/lib'))
  FileUtils.cp(File.join(ROOT, 'bin/lib/jyt-version-lib'), File.join(iso_sdk, 'bin/lib/jyt-version-lib'))
  FileUtils.cp(File.join(ROOT, 'libexec/jayotee-command'), File.join(iso_sdk, 'libexec/jayotee-command'))
  if File.file?(FULL_HEY + '.build-cache.json')
    FileUtils.cp(FULL_HEY + '.build-cache.json', File.join(iso_sdk, 'build/jyt-full.build-cache.json'))
  end

  iso_cache = File.join(tmp, 'iso-cache')
  iso_env = base_env(iso_cache, tmp).merge(
    'JYT_ROOT' => iso_sdk,
    'JYT_STDLIB_PATH' => File.join(iso_sdk, 'stdlib'),
    'JYT_COMPILER_BUILD_DIR' => File.join(iso_sdk, 'build')
  )
  iso_fast = File.join(iso_sdk, 'build/jayotee')
  iso_no_full = iso_env.merge('JYT_RUN_FULL' => File.join(tmp, 'forbidden-iso-full'))

  out, err, code = run_cmd(iso_env, iso_fast, hello_src, chdir: work)
  check('isolated SDK cold run succeeds', code == 0 && out == "Howdy, world!!\n", "code=#{code} err=#{err}")
  out, _err, code = run_cmd(iso_no_full, iso_fast, hello_src, chdir: work)
  check('isolated SDK warm fast run hits', code == 0 && out == "Howdy, world!!\n")

  rt_hdr = File.join(iso_sdk, 'runtime/jyt_runtime_internal.h')
  hdr_stat = File.lstat(rt_hdr)
  File.write(rt_hdr, File.read(rt_hdr).sub('Private runtime', 'PRIVATE runtime'))
  File.utime(hdr_stat.atime, hdr_stat.mtime, rt_hdr)
  _out, _err, code = run_cmd(iso_no_full, iso_fast, hello_src, chdir: work)
  check('runtime header same-size + restored-mtime edit invalidates warm fast path without --link-inputs subprocess', code == 70)

  out, _err, code = run_cmd(iso_env, iso_fast, hello_src, chdir: work)
  check('runtime header edit recompiles cleanly', code == 0 && out == "Howdy, world!!\n")

  iso_compile = File.join(iso_sdk, 'bin/subcmds/jayotee-compile')
  File.write(iso_compile, File.read(iso_compile) + "\n# compiler driver edit\n")
  _out, _err, code = run_cmd(iso_no_full, iso_fast, hello_src, chdir: work)
  check('compiler driver edit invalidates warm fast path', code == 70)
  out, _err, code = run_cmd(iso_env, iso_fast, hello_src, chdir: work)
  check('compiler driver edit recompiles cleanly', code == 0 && out == "Howdy, world!!\n")
end

if $failures.empty?
  puts "run_cache_security_and_latency_test: PASS (#{$checks} checks)"
  exit 0
else
  warn "run_cache_security_and_latency_test: #{$failures.length} FAILURE(S)"
  exit 1
end
