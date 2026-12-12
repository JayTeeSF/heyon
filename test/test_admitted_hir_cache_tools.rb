#!/usr/bin/env ruby
require 'minitest/autorun'
require 'open3'
require 'tmpdir'
require 'fileutils'

class AdmittedHirCacheToolsTest < Minitest::Test
  ROOT = File.expand_path('..', __dir__)
  KEYS = %w[DRIVER RESOLVER PIPELINE].map { |role| 'HEY_ADMITTED_CACHE_TOOL_' + role }

  def test_source_loaded_default_command_vectors_are_unchanged
    require_relative 'support/admitted_hir_cache_tools'
    root = '/compiler source'
    tools = AdmittedHirCacheTools.new(root:root, heyc:'/seed/heyc', environment:{})
    assert_equal 'source-loaded', tools.mode
    assert_equal({
      'driver'=>['/seed/heyc',root+'/tools/hey_selfc.hey'],
      'resolver'=>['/seed/heyc',root+'/tools/jyt_resolve_program.jyt'],
      'pipeline'=>['/seed/heyc',root+'/tools/jyt_selfc_pipeline.jyt']
    }, tools.commands)
  end

  def test_explicit_tools_are_selected_without_interpreter_or_fallback
    require_relative 'support/admitted_hir_cache_tools'
    Dir.mktmpdir('native tools ') do |dir|
      paths = KEYS.each_with_index.to_h do |key, i|
        path=dir+'/tool '+i.to_s
        File.write(path, "#!/bin/sh\nexit 0\n"); File.chmod(0o755,path)
        [key,path]
      end
      tools=AdmittedHirCacheTools.new(root:ROOT, heyc:'/must-not-run', environment:paths)
      assert_equal 'diagnostic-current-tools',tools.mode
      assert_equal paths.values.map{|p|[p]},tools.commands.values
    end
  end

  def test_wrapper_preserves_arguments_failure_status_and_event_pair
    require_relative 'support/admitted_hir_cache_tools'
    require 'json'
    Dir.mktmpdir('native wrapper ') do |dir|
      child=dir+'/child';File.write(child,"#!/bin/sh\nexit 17\n");File.chmod(0o755,child)
      tools=AdmittedHirCacheTools.new(root:ROOT, heyc:'/unused', environment:KEYS.to_h{|key|[key,child]})
      wrapper=dir+'/wrapper';events=dir+'/events'
      tools.write_wrapper(wrapper,'pipeline',events)
      _,error,status=Open3.capture3(wrapper,'one argument','$(not-a-shell)')
      assert_equal 17,status.exitstatus,error
      rows=File.readlines(events).map{|line|JSON.parse(line)}
      assert_equal %w[start end],rows.map{|r|r.fetch('event')}
      assert_equal [child,'one argument','$(not-a-shell)'],rows.first.fetch('argv')
      assert_equal 17,rows.last.fetch('exit')
      assert_operator rows.last.fetch('elapsed_seconds'),:>=,0
    end
  end

end
