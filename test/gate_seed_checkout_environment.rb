#!/usr/bin/env ruby
# The real pure-C bootstrap process boundary must retain checkout-local caches after
# removing inherited Hey variables. No compiler or build is invoked here.
require 'json'
require 'open3'
require 'tmpdir'
require 'rbconfig'

root = File.expand_path('..', __dir__)
boot_bin = [File.join(root, 'build/bootstrap'), File.join(root, 'bootstrap')].find { |p| File.executable?(p) }
unless boot_bin
  Dir.mkdir(File.join(root, 'build')) unless Dir.exist?(File.join(root, 'build'))
  boot_bin = File.join(root, 'build/bootstrap')
  system(ENV.fetch('CC', 'cc'), '-O2', '-std=c11', File.join(root, 'bootstrap.c'), '-o', boot_bin) || abort('failed compiling bootstrap.c')
end

Dir.mktmpdir('hey-seed-cache-') do |cache|
  ENV['XDG_CACHE_HOME'] = cache
  ENV['JYT_ROOT'] = '/foreign/hey-lang-probe'
  ENV['JYT_CACHE_HOME'] = '/foreign/shared-cache'
  ENV['JYT_PARSER_CACHE_DIR'] = '/foreign/parser'
  ENV['HEY_UNEXPECTED_TEST_INPUT'] = 'must-not-leak'
  before = ENV.to_h
  code = 'require "json"; print JSON.generate(ENV.to_h.select { |k,_| k.start_with?("HEY_", "HTGZ_") })'
  stdout, stderr, st = Open3.capture3(boot_bin, '--clean-env-exec', '--', RbConfig.ruby, '-e', code, chdir: root)
  abort "bootstrap --clean-env-exec failed: #{stderr}" unless st.success?
  actual = JSON.parse(stdout)
  expected_cache = cache + '/Hey/' + File.basename(root)
  expected = {
    'JYT_ROOT' => root,
    'JYT_STDLIB_PATH' => root + '/stdlib',
    'JYT_COMPILER_BUILD_DIR' => root + '/build',
    'JYT_CACHE_HOME' => expected_cache,
    'JYT_PARSER_CACHE_DIR' => expected_cache + '/parser',
    'JYT_RUN_CACHE_DIR' => expected_cache + '/run',
    'JYT_SOURCE_INDEX_CACHE_DIR' => expected_cache + '/source-index',
    'JYT_RUNTIME_OBJECT_CACHE_DIR' => expected_cache + '/runtime-objects'
  }
  expected.each { |key, value| raise "#{key}: expected #{value}, got #{actual[key].inspect}" unless actual[key] == value }
  raise 'foreign variable leaked' if actual.key?('HEY_UNEXPECTED_TEST_INPUT')
  raise 'parent environment changed' unless ENV.to_h == before
  puts 'seed environment PASS: four private caches, caller preserved, foreign input removed'
end
