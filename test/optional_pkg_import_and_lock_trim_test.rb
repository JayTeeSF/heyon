#!/usr/bin/env ruby
# frozen_string_literal: true

# Regression suite for [000.96] Optional @<ver> on pkg: imports + structured AST
# import_decl + single-parse `hey -e`, [000.97] trimmed hey.lock.json, and
# [000.98] cross-platform Env.pid / Files.mkdir_mode / Files.chmod primitives.

require 'digest'
require 'fileutils'
require 'json'
require 'open3'
require 'tmpdir'

ROOT = File.expand_path('..', __dir__)
HEY_BIN = File.join(ROOT, 'bin', 'hey')
HEY_RUN = File.join(ROOT, 'bin', 'hey')

failures = []
pass_count = 0

define_method(:check) do |label, cond, detail = ''|
  if cond
    pass_count += 1
  else
    msg = detail.to_s.empty? ? label : "#{label} -- #{detail}"
    warn "FAIL: #{msg}"
    failures << msg
  end
end

Dir.mktmpdir('hey-pkg-lock-prim-') do |tmp|
  cache_home = File.join(tmp, 'cache')
  FileUtils.mkdir_p(cache_home)
  base_env = {
    'HEY_ROOT' => ROOT,
    'HEY_STDLIB_PATH' => File.join(ROOT, 'stdlib'),
    'HEY_CACHE_HOME' => cache_home
  }

  # ==========================================================================
  # 1. Pack & install alias_demo@1.0.0 + aardvark_dep@2.0.0 (whose dependencies
  #    mention "alias_demo" BEFORE "alias_demo" appears in lock["packages"]!)
  # ==========================================================================
  releases_dir = File.join(tmp, 'releases')
  pkg_alias = File.join(tmp, 'alias_demo')
  pkg_aardvark = File.join(tmp, 'aardvark_dep')
  project_dir = File.join(tmp, 'project')
  FileUtils.mkdir_p([File.join(pkg_alias, 'src', 'sub'), File.join(pkg_aardvark, 'src'), File.join(project_dir, 'config'), releases_dir])

  File.write(File.join(pkg_alias, 'hey-package.json'), JSON.pretty_generate({
    'manifest_version' => 1,
    'name' => 'alias_demo',
    'version' => '1.0.0',
    'description' => 'Versionless pkg: import and alias test',
    'modules' => {
      'main' => 'src/main.hey',
      'helper' => 'src/sub/helper.hey'
    },
    'files' => ['src/main.hey', 'src/sub/helper.hey'],
    'dependencies' => {}
  }))
  File.write(File.join(pkg_alias, 'src', 'main.hey'), <<~HEY)
    module AliasDemo
      exposes greet
      fn greet()
        return 'alias-main-1.0.0'
      end
    end
  HEY
  File.write(File.join(pkg_alias, 'src', 'sub', 'helper.hey'), <<~HEY)
    module AliasHelper
      exposes tag
      fn tag()
        return 'alias-helper-ok'
      end
    end
  HEY

  File.write(File.join(pkg_aardvark, 'hey-package.json'), JSON.pretty_generate({
    'manifest_version' => 1,
    'name' => 'aardvark_dep',
    'version' => '2.0.0',
    'description' => 'Sorts before alias_demo and names alias_demo in dependencies',
    'modules' => { 'main' => 'src/main.hey' },
    'files' => ['src/main.hey'],
    'dependencies' => { 'alias_demo' => '1.0.0' }
  }))
  File.write(File.join(pkg_aardvark, 'src', 'main.hey'), <<~HEY)
    import 'pkg:alias_demo/main'
    module AardvarkDep
      exposes combined
      fn combined()
        return 'aardvark+' + AliasDemo.greet()
      end
    end
  HEY

  [pkg_alias, pkg_aardvark].each do |pdir|
    _o, err, st = Open3.capture3(base_env, HEY_BIN, 'package', 'pack', pdir, '--out', releases_dir, chdir: ROOT)
    check("pack #{File.basename(pdir)}", st.success?, err)
  end

  registry = { 'registry_version' => 1, 'packages' => {} }
  [['aardvark_dep', '2.0.0'], ['alias_demo', '1.0.0']].each do |name, ver|
    rel_file = File.join(releases_dir, "#{name}-#{ver}.release.json")
    zip_file = File.join(releases_dir, "#{name}-#{ver}.zip")
    row = JSON.parse(File.read(rel_file))
    registry['packages'][name] = {
      ver => {
        'release' => rel_file,
        'release_sha256' => Digest::SHA256.file(rel_file).hexdigest,
        'archive' => zip_file,
        'archive_sha256' => row.fetch('archive_sha256'),
        'manifest_sha256' => row.fetch('manifest_sha256'),
        'content_sha256' => row.fetch('content_sha256')
      }
    }
  end
  reg_path = File.join(project_dir, 'config', 'packages-registry.json')
  File.write(reg_path, JSON.pretty_generate(registry))
  File.write(File.join(project_dir, 'hey-package.json'), JSON.pretty_generate({
    'manifest_version' => 1,
    'name' => 'consumer_app',
    'version' => '0.1.0',
    'modules' => {},
    'files' => [],
    'dependencies' => {
      'aardvark_dep' => '2.0.0',
      'alias_demo' => '1.0.0'
    }
  }))

  _o, ens_err, ens_st = Open3.capture3(base_env, HEY_BIN, 'package', 'ensure', '--project', project_dir, '--update-lock', '--registry', reg_path, chdir: ROOT)
  check('hey package ensure --update-lock succeeds', ens_st.success?, ens_err)

  # ==========================================================================
  # 2. [000.97] Verify hey.lock.json omits file_sha256 while receipt keeps it
  # ==========================================================================
  lock_path = File.join(project_dir, 'hey.lock.json')
  lock_json = JSON.parse(File.read(lock_path))
  check('hey.lock.json is lock_version 2', lock_json['lock_version'] == 2)
  %w[aardvark_dep alias_demo].each do |pkg_name|
    entry = lock_json.fetch('packages').fetch(pkg_name)
    check("hey.lock.json #{pkg_name} omits file_sha256 bloat", !entry.key?('file_sha256'), entry.keys.inspect)
    check("hey.lock.json #{pkg_name} retains version, content_sha256, archive_sha256, modules",
          entry['version'].is_a?(String) && entry['content_sha256'].to_s.length == 64 && entry['archive_sha256'].to_s.length == 64 && entry['modules'].is_a?(Hash))
  end

  receipt_path = File.join(project_dir, '.hey/packages/alias_demo/1.0.0/.hey-package-install.json')
  receipt_json = JSON.parse(File.read(receipt_path))
  check('.hey-package-install.json retains local file_sha256 map', receipt_json['file_sha256'].is_a?(Hash) && receipt_json['file_sha256'].key?('src/main.hey'))

  _o, ver_err, ver_st = Open3.capture3(base_env, HEY_BIN, 'package', 'verify', '--project', project_dir, chdir: ROOT)
  check('hey package verify accepts trimmed hey.lock.json', ver_st.success?, ver_err)

  # Backward compatibility: lockfile carrying legacy file_sha256 still verifies
  legacy_lock = Marshal.load(Marshal.dump(lock_json))
  legacy_lock['packages']['alias_demo']['file_sha256'] = receipt_json['file_sha256']
  File.write(lock_path, JSON.pretty_generate(legacy_lock))
  _o, leg_err, leg_st = Open3.capture3(base_env, HEY_BIN, 'package', 'verify', '--project', project_dir, chdir: ROOT)
  check('hey package verify remains backward-compatible with legacy file_sha256 in lock', leg_st.success?, leg_err)
  File.write(lock_path, JSON.pretty_generate(lock_json))

  # ==========================================================================
  # 3. [000.96] Versionless `pkg:` imports (`pkg:alias_demo/main`, `pkg:alias_demo`,
  #    `pkg:alias_demo/helper`, transitive `pkg:aardvark_dep/main`) in BOTH
  #    compiled (`hey check`, `hey build`, `hey`) AND interpreted (`hey`) lanes!
  # ==========================================================================
  app_src = File.join(project_dir, 'app.hey')
  File.write(app_src, <<~HEY)
    import 'pkg:alias_demo/main'
    import 'pkg:alias_demo/helper'
    import 'pkg:aardvark_dep'

    program
      says AliasDemo.greet() + '|' + AliasHelper.tag() + '|' + AardvarkDep.combined()
    end
  HEY

  expected_line = "alias-main-1.0.0|alias-helper-ok|aardvark+alias-main-1.0.0\n"

  interp_out, interp_err, interp_st = Open3.capture3(base_env, HEY_RUN, app_src, chdir: project_dir)
  check('hey resolves versionless pkg: imports + aliases (from project cwd)', interp_st.success? && interp_out == expected_line, "out=#{interp_out.inspect} err=#{interp_err}")

  interp_ext_out, interp_ext_err, interp_ext_st = Open3.capture3(base_env, HEY_RUN, app_src, chdir: ROOT)
  check('hey resolves versionless pkg: imports via ancestor hey.lock.json discovery', interp_ext_st.success? && interp_ext_out == expected_line, "out=#{interp_ext_out.inspect} err=#{interp_ext_err}")

  _o, chk_err, chk_st = Open3.capture3(base_env, HEY_BIN, 'check', app_src, chdir: ROOT)
  check('hey check resolves versionless pkg: imports + aliases', chk_st.success?, chk_err)

  app_bin = File.join(tmp, 'consumer_app_bin')
  _o, bld_err, bld_st = Open3.capture3(base_env, HEY_BIN, 'build', app_src, '-o', app_bin, chdir: ROOT)
  check('hey build compiles versionless pkg: imports + aliases', bld_st.success? && File.executable?(app_bin), bld_err)
  bin_out, bin_err, bin_st = Open3.capture3(app_bin)
  check('compiled binary outputs expected result', bin_st.success? && bin_out == expected_line, "out=#{bin_out.inspect} err=#{bin_err}")

  run_out, run_err, run_st = Open3.capture3(base_env, HEY_BIN, app_src, chdir: project_dir)
  check('hey <file.hey> launcher runs versionless pkg: imports', run_st.success? && run_out == expected_line, "out=#{run_out.inspect} err=#{run_err}")

  # Structured AST import_decl verification (decoded once in HeySyntaxTree)
  admitted_out = File.join(tmp, 'app.admitted.json')
  hey_resolve_bin = File.join(ROOT, 'build/hey-resolve')
  _o, adm_err, adm_st = Open3.capture3(base_env, hey_resolve_bin, app_src, admitted_out, chdir: project_dir)
  check('hey-resolve succeeds on versionless pkg: imports', adm_st.success? && File.file?(admitted_out), adm_err)
  adm_json = JSON.parse(File.read(admitted_out), max_nesting: false)
  unit0_forms = adm_json.dig('snapshot', 'parse_artifact', 'units', 0, 'tree', 'slots', 0).to_a
  pkg_imports = unit0_forms.select { |f| f.is_a?(Hash) && (f['kind_id'] == 4 || f['kind'] == 'import_decl') }
  check(
    'HeySyntaxTree populates structured import_kind/package_name/package_version/import_target on import_decl',
    pkg_imports.length == 3 &&
      pkg_imports[0]['slots'][10, 4] == ['pkg', 'alias_demo', '', 'main'] &&
      pkg_imports[1]['slots'][10, 4] == ['pkg', 'alias_demo', '', 'helper'] &&
      pkg_imports[2]['slots'][10, 4] == ['pkg', 'aardvark_dep', '', 'main'],
    pkg_imports.inspect
  )

  # Unpinned versionless pkg: import must fail closed in both lanes
  bad_unpinned = File.join(project_dir, 'unpinned.hey')
  File.write(bad_unpinned, "import 'pkg:not_in_lock/main'\nprogram\n  says 1\nend\n")
  _o, unp_chk_err, unp_chk_st = Open3.capture3(base_env, HEY_BIN, 'check', bad_unpinned, chdir: project_dir)
  check('unpinned versionless pkg: import fails hey check with exit 2', unp_chk_st.exitstatus == 2 && unp_chk_err.include?('not_in_lock'), unp_chk_err)
  _o, unp_int_err, unp_int_st = Open3.capture3(base_env, HEY_RUN, bad_unpinned, chdir: project_dir)
  check('unpinned versionless pkg: import fails hey', !unp_int_st.success? && unp_int_err.include?('not_in_lock'), unp_int_err)

  # Tamper detection on versionless pkg: import in both lanes
  installed_main = File.join(project_dir, '.hey/packages/alias_demo/1.0.0/src/main.hey')
  orig_main = File.read(installed_main)
  File.write(installed_main, orig_main + "\n# tampered\n")
  _o, tamp_chk_err, tamp_chk_st = Open3.capture3(base_env, HEY_BIN, 'check', app_src, chdir: project_dir)
  check('tampered package module fails hey check with checksum mismatch', tamp_chk_st.exitstatus == 2 && tamp_chk_err.include?('checksum mismatch'), tamp_chk_err)
  _o, tamp_int_err, tamp_int_st = Open3.capture3(base_env, HEY_RUN, app_src, chdir: project_dir)
  check('tampered package module fails hey with checksum mismatch', !tamp_int_st.success? && tamp_int_err.include?('checksum mismatch'), tamp_int_err)
  File.write(installed_main, orig_main)

  # Single-parse `hey -e` with relative import
  local_mod = File.join(project_dir, 'local_eval_mod.hey')
  File.write(local_mod, "module LocalEval\n  fn num()\n    return 99\n  end\nend\n")
  eval_out, eval_err, eval_st = Open3.capture3(base_env, HEY_BIN, '-e', "import './local_eval_mod.hey'\nsays LocalEval.num()", chdir: project_dir)
  check('hey -e with relative import executes cleanly via single-parse wrapper', eval_st.success? && eval_out == "99\n", "out=#{eval_out.inspect} err=#{eval_err}")

  # ==========================================================================
  # 4. [000.98] Cross-platform Env.pid(), Files.mkdir_mode, Files.chmod
  # ==========================================================================
  prim_src = File.join(tmp, 'prim_test.hey')
  sub_dir = File.join(tmp, 'mode_dir_700')
  sub_file = File.join(sub_dir, 'secret.txt')
  File.write(prim_src, <<~HEY)
    import 'stdlib:Env'
    import 'stdlib:Files'

    program
      let p = Env.pid()
      let mk = Files.mkdir_mode(#{sub_dir.inspect}, 448)
      if !mk.ok
        fail 'mkdir_mode failed: ' + mk.error
      end
      let _w = Files.write_text(#{sub_file.inspect}, 'payload')
      let ch = Files.chmod(#{sub_file.inspect}, 384)
      if !ch.ok
        fail 'chmod failed: ' + ch.error
      end
      let dmeta = Files.metadata(#{sub_dir.inspect})
      let fmeta = Files.metadata(#{sub_file.inspect})
      says [p > 0, dmeta['mode'], fmeta['mode']]
    end
  HEY

  prim_int_out, prim_int_err, prim_int_st = Open3.capture3(base_env, HEY_RUN, prim_src, chdir: ROOT)
  check('hey runs Env.pid / Files.mkdir_mode / Files.chmod cleanly', prim_int_st.success? && prim_int_out == "[true,448,384]\n", "out=#{prim_int_out.inspect} err=#{prim_int_err}")

  FileUtils.rm_rf(sub_dir)
  prim_bin = File.join(tmp, 'prim_bin')
  _o, prim_bld_err, prim_bld_st = Open3.capture3(base_env, HEY_BIN, 'build', prim_src, '-o', prim_bin, chdir: ROOT)
  check('hey build compiles Env.pid / Files.mkdir_mode / Files.chmod cleanly', prim_bld_st.success? && File.executable?(prim_bin), prim_bld_err)
  prim_nat_out, prim_nat_err, prim_nat_st = Open3.capture3(prim_bin)
  check('native compiled Env.pid / Files.mkdir_mode / Files.chmod matches exact modes', prim_nat_st.success? && prim_nat_out == "[true,448,384]\n", "out=#{prim_nat_out.inspect} err=#{prim_nat_err}")

  # ==========================================================================
  # 5. [000.99b] Web.request_from_http(raw_bytes) lossless binary Bytes + NUL
  # ==========================================================================
  web_bin_src = File.join(tmp, 'web_binary_request.hey')
  # Raw HTTP frame:
  #   "POST /upload?tag=bin HTTP/1.1\r\nHost: localhost\r\nContent-Type: application/octet-stream\r\nContent-Length: 7\r\n\r\n"
  # followed by 7 raw non-UTF-8 + NUL bytes: ff 00 fe 80 41 00 42
  raw_frame_hex = ("POST /upload?tag=bin HTTP/1.1\r\nHost: localhost\r\nContent-Type: application/octet-stream\r\nContent-Length: 7\r\n\r\n".b + "\xff\x00\xfe\x80A\x00B".b).unpack1('H*')
  File.write(web_bin_src, <<~HEY)
    import 'stdlib:Web'
    import 'stdlib:Bytes'

    program
      let raw_bytes = from_hex('#{raw_frame_hex}')
      let req = Web.request_from_http(raw_bytes)
      let body_b = bytes(req.body)
      says [req.method, req.path, Web.query_param(req, 'tag', ''), len(req.body), len(body_b), hex(body_b)]
    end
  HEY
  expected_web_out = "[\"POST\",\"/upload\",\"bin\",7,7,\"ff00fe80410042\"]\n"

  wb_int_out, wb_int_err, wb_int_st = Open3.capture3(base_env, HEY_RUN, web_bin_src, chdir: ROOT)
  check('hey Web.request_from_http(Bytes) preserves non-UTF-8 and NUL body bytes', wb_int_st.success? && wb_int_out == expected_web_out, "out=#{wb_int_out.inspect} err=#{wb_int_err}")

  wb_bin = File.join(tmp, 'web_binary_request_bin')
  _o, wb_bld_err, wb_bld_st = Open3.capture3(base_env, HEY_BIN, 'build', web_bin_src, '-o', wb_bin, chdir: ROOT)
  check('hey build compiles Web.request_from_http(Bytes) cleanly', wb_bld_st.success? && File.executable?(wb_bin), wb_bld_err)
  wb_nat_out, wb_nat_err, wb_nat_st = Open3.capture3(wb_bin)
  check('native Web.request_from_http(Bytes) preserves non-UTF-8 and NUL body bytes', wb_nat_st.success? && wb_nat_out == expected_web_out, "out=#{wb_nat_out.inspect} err=#{wb_nat_err}")

  # ==========================================================================
  # 6. Cap non-error lints on non-entry locked `.hey/packages/` units
  # ==========================================================================
  demo_src = File.join(tmp, 'demo_src')
  lint_proj = File.join(tmp, 'lint_cap_proj')
  FileUtils.mkdir_p([demo_src, File.join(lint_proj, 'config')])

  File.write(File.join(demo_src, 'hey-package.json'), JSON.pretty_generate(
    'manifest_version' => 1,
    'name' => 'demo',
    'version' => '0.1.0',
    'description' => 'Non-entry package lint cap test',
    'modules' => { 'lib' => 'lib.hey', 'bad' => 'bad.hey' },
    'files' => ['lib.hey', 'bad.hey', 'check_entry.hey'],
    'dependencies' => {}
  ))

  File.write(File.join(demo_src, 'lib.hey'), <<~HEY)
    import 'stdlib:Json'
    import 'stdlib:Text'

    module DemoPkg
      exposes compute, run_quiet
      fn compute(x)
        return x + 10
      end

      fn run_quiet(x)
        DemoPkg.compute(x)
        return x * 2
      end
    end
  HEY

  File.write(File.join(demo_src, 'check_entry.hey'), <<~HEY)
    import 'stdlib:Json'
    import 'stdlib:Text'

    fn compute_local(x)
      return x + 10
    end

    program
      compute_local(1)
      says 1
    end
  HEY

  File.write(File.join(demo_src, 'bad.hey'), <<~HEY)
    module DemoBad
      exposes broken
      fn broken()
        return nonexistent_hard_error_fn(1)
      end
    end
  HEY

  _po, dp_err, dp_st = Open3.capture3(base_env, HEY_BIN, 'package', 'pack', demo_src, '--out', releases_dir, chdir: ROOT)
  check('pack demo@0.1.0', dp_st.success?, dp_err)

  demo_rel = File.join(releases_dir, 'demo-0.1.0.release.json')
  demo_zip = File.join(releases_dir, 'demo-0.1.0.zip')
  demo_row = JSON.parse(File.read(demo_rel))
  lint_reg_path = File.join(lint_proj, 'config', 'packages-registry.json')
  File.write(lint_reg_path, JSON.pretty_generate(
    'registry_version' => 1,
    'packages' => {
      'demo' => {
        '0.1.0' => {
          'release' => demo_rel,
          'release_sha256' => Digest::SHA256.file(demo_rel).hexdigest,
          'archive' => demo_zip,
          'archive_sha256' => demo_row.fetch('archive_sha256'),
          'manifest_sha256' => demo_row.fetch('manifest_sha256'),
          'content_sha256' => demo_row.fetch('content_sha256')
        }
      }
    }
  ))
  File.write(File.join(lint_proj, 'hey-package.json'), JSON.pretty_generate(
    'manifest_version' => 1,
    'name' => 'lint_cap_consumer',
    'version' => '0.1.0',
    'modules' => {},
    'files' => [],
    'dependencies' => { 'demo' => '0.1.0' }
  ))
  _eo, de_err, de_st = Open3.capture3(base_env, HEY_BIN, 'package', 'ensure', '--project', lint_proj, '--update-lock', '--registry', lint_reg_path, chdir: ROOT)
  check('hey package ensure demo@0.1.0', de_st.success?, de_err)

  lint_pkg_dir = File.join(lint_proj, '.hey', 'packages', 'demo', '0.1.0')
  lint_check_entry = File.join(lint_pkg_dir, 'check_entry.hey')

  # (a) Clean app importing `.hey/packages/demo/0.1.0/lib.hey` emits 0 warnings
  clean_app_path = File.join(lint_proj, 'app_clean.hey')
  File.write(clean_app_path, <<~HEY)
    import 'pkg:demo/lib'

    program
      says DemoPkg.run_quiet(21)
    end
  HEY
  ca_out, ca_err, ca_st = Open3.capture3(base_env, HEY_BIN, clean_app_path, chdir: lint_proj)
  check('(a) non-entry .hey/packages unit emits 0 warnings when running app.hey',
        ca_st.success? && ca_out == "42\n" && ca_err.empty?,
        "out=#{ca_out.inspect} err=#{ca_err.inspect}")

  # (b) Entry app.hey (unit_index == 0) still emits warnings normally (and zero from lib.hey)
  noisy_app_path = File.join(lint_proj, 'app_noisy.hey')
  noisy_app_bin = File.join(lint_proj, 'app_noisy_bin')
  File.write(noisy_app_path, <<~HEY)
    import 'pkg:demo/lib'
    import 'stdlib:Crypto'

    program
      DemoPkg.compute(5)
      says DemoPkg.run_quiet(5)
    end
  HEY
  _no, na_err, na_st = Open3.capture3(base_env, HEY_BIN, 'build', noisy_app_path, '-o', noisy_app_bin, chdir: lint_proj)
  check('(b) entry app.hey (unit_index == 0) still emits unused_import and dropped_result warnings',
        na_st.success? && na_err.include?('unused_import') && na_err.include?('dropped_result') && !na_err.include?('lib.hey'),
        "err=#{na_err.inspect}")

  # (c) Building `.hey/packages/demo/0.1.0/check_entry.hey` directly (unit_index == 0) still emits warnings
  direct_entry_bin = File.join(lint_proj, 'direct_entry_bin')
  _lo, dl_err, dl_st = Open3.capture3(base_env, HEY_BIN, 'build', lint_check_entry, '-o', direct_entry_bin, chdir: lint_proj)
  check('(c) direct build on .hey/packages/.../check_entry.hey (unit_index == 0) still emits warnings',
        dl_st.success? && dl_err.include?('unused_import') && dl_err.include?('dropped_result'),
        "err=#{dl_err.inspect}")

  # (d) Hard errors inside `.hey/packages/` still fail closed
  bad_app_path = File.join(lint_proj, 'app_bad.hey')
  File.write(bad_app_path, <<~HEY)
    import 'pkg:demo/bad'

    program
      says DemoBad.broken()
    end
  HEY
  _bo, ba_err, ba_st = Open3.capture3(base_env, HEY_BIN, 'check', bad_app_path, chdir: lint_proj)
  check('(d) hard errors inside .hey/packages unit still fail closed',
        !ba_st.success? && ba_err.include?('nonexistent_hard_error_fn'),
        "exit=#{ba_st.exitstatus} err=#{ba_err.inspect}")
end

if failures.any?
  warn "optional_pkg_import_and_lock_trim_test: #{failures.length} failure(s) out of #{pass_count + failures.length} checks"
  exit 1
end

puts "optional_pkg_import_and_lock_trim_test: PASS (#{pass_count} checks)"
