# frozen_string_literal: true
require 'fileutils'
require 'json'
require 'minitest/autorun'
require 'open3'
require 'tmpdir'

class ModuleClosureManifestToolTest < Minitest::Test
  ROOT = File.expand_path('..', __dir__)
  TOOL = File.join(ROOT, 'build/hey-bootstrap')

  def setup
    @root = Dir.mktmpdir('hey-module-closure-')
    FileUtils.mkdir_p(File.join(@root, 'stdlib'))
    source('Alpha', "# hey-module-abi: compiled-in\n# hey-module-abi-reason: α authority\nmodule Alpha\nend\n")
    source('Default', "module Default\nend\n")
  end

  def teardown
    FileUtils.remove_entry(@root)
  end

  def source(name, text)
    File.write(File.join(@root, 'stdlib', name + '.hey'), text)
  end

  def run_tool(*args)
    env = ENV.to_h.reject { |key, _| key.start_with?('HEY_') }
    Open3.capture3(env, TOOL, 'module-closure', '--root', @root, *args)
  end

  def manifest_path
    File.join(@root, 'compiler/generated/module_closure_manifest.json')
  end

  def test_deterministic_write_verify_and_declaration_derived_json
    out, err, result = run_tool('--write')
    assert result.success?, err
    assert_match(/wrote compiler\/generated\/module_closure_manifest\.json/, out)
    first = File.binread(manifest_path)
    out, err, result = run_tool('--write')
    assert result.success?, err
    assert_equal first, File.binread(manifest_path)
    assert_match(/unchanged compiler\/generated\/module_closure_manifest\.json/, out)
    out, err, result = run_tool('--verify')
    assert result.success?, err
    assert_match(/ok compiler\/generated\/module_closure_manifest\.json/, out)
    out, err, result = run_tool('--json')
    assert result.success?, err
    manifest = JSON.parse(out)
    assert_equal 'compiled-in', manifest.fetch('authority').fetch('default_stance')
    assert_equal 'tools/hey_bootstrap.hey', manifest.fetch('authority').fetch('generator')
    assert_equal ['Alpha'], manifest.fetch('compiled_in').map { |row| row.fetch('module') }
    assert_equal "α authority", manifest.fetch('compiled_in').first.fetch('reason')
    assert_includes first, '\u03b1'
  end

  def test_verify_refuses_drift_and_does_not_repair_files
    _, err, result = run_tool('--write')
    assert result.success?, err
    File.write(manifest_path, 'changed')
    _, err, result = run_tool('--verify')
    refute result.success?
    assert_match(/drift compiler\/generated\/module_closure_manifest\.json/i, err)
    assert_equal 'changed', File.read(manifest_path)
  end

  def test_unknown_stance_and_no_compiled_in_declarations_refuse
    source('Alpha', "# hey-module-abi: made-up\n")
    _, err, result = run_tool('--write')
    refute result.success?
    assert_match(/unknown hey-module-abi stance/, err)
    source('Alpha', "module Alpha\nend\n")
    _, err, result = run_tool('--write')
    refute result.success?
    assert_match(/Refusing to write an empty manifest/, err)
    refute File.exist?(manifest_path)
  end

  def test_list_does_not_mutate_files
    out, err, result = run_tool('--list')
    assert result.success?, err
    assert_match(/Alpha\s+α authority/, out)
    refute File.exist?(manifest_path)
  end

  def test_production_manifest_matches_checkout
    FileUtils.remove_entry(@root)
    FileUtils.mkdir_p(@root)
    FileUtils.cp_r(File.join(ROOT, 'stdlib'), @root)
    FileUtils.mkdir_p(File.join(@root, 'compiler/generated'))
    FileUtils.cp(File.join(ROOT, 'compiler/generated/module_closure_manifest.json'), File.join(@root, 'compiler/generated'))
    before = File.binread(manifest_path)
    _, err, result = run_tool('--write')
    assert result.success?, err
    assert_equal before, File.binread(manifest_path)
    _, err, result = run_tool('--verify')
    assert result.success?, err
  end
end
