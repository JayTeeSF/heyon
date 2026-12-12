#!/usr/bin/env ruby
# A program never writes a type (Maintainer ruling): a parameter or result annotation, or a storage marker, on any
# non-extern function, worker or actor is refused before anything runs on both the launcher and the compiler pipeline.
# Unannotated declarations and toolchain tools are admitted cleanly.
#
#   PIPELINE=<hey-selfc pipeline built from this tree> HEYC=<heyc built from this tree> OUT=<dir> ruby test/gate_user_annotations_refused.rb
require 'open3'; require 'fileutils'
HEY_RUN_BIN = ENV.fetch('HEY_RUN', File.expand_path('../build/jayotee', __dir__))
root = File.expand_path('..', __dir__)
out = File.expand_path(ENV.fetch('OUT')); FileUtils.mkdir_p(out)
heyc = File.realpath(ENV.fetch('HEYC')); pipeline = File.realpath(ENV.fetch('PIPELINE'))
env = ENV.keys.grep(/^(HEY_|HTGZ_)/).to_h { |k, _| [k, nil] }.merge('JYT_ROOT'=>root, 'JYT_STDLIB_PATH'=>root+'/stdlib',
  'JYT_CACHE_HOME'=>out+'/cache', 'JYT_COMPILER_BUILD_DIR'=>out+'/build', 'HEY_SELFC_SEED_COMPILER'=>heyc)
message = 'a program does not write types'
fixtures = root+'/test/fixtures/compiler/user_annotations/'
refused = %w[function_parameter function_result storage_marker worker_parameter actor_parameter module_function]
failures = []; commands = 0
check = lambda do |name, argv, refuse|
  commands += 1
  o, e, s = Open3.capture3(env, 'timeout', '180', *argv, chdir:root)
  File.binwrite(out+'/'+name+'.stderr', e)
  if refuse
    failures << "#{name}: admitted" if s.success?
    failures << "#{name}: refused for another reason: #{e[0,200]}" unless e.include?(message)
    failures << "#{name}: ran before the refusal: #{o[0,80].inspect}" unless o.empty?
  elsif refuse == false
    failures << "#{name}: refused: #{e[0,200]}" unless s.success?
    failures << "#{name}: refused as annotated" if e.include?(message)
  else
    failures << "#{name}: refused as annotated" if e.include?(message)
  end
end
refused.each do |name|
  check.("interpret-#{name}", [HEY_RUN_BIN, fixtures+name+'.jyt'], true)
  check.("admit-#{name}", [pipeline, 'resolve-source', fixtures+name+'.jyt', out+"/#{name}.admitted"], true)
end
project = out+'/project'; FileUtils.mkdir_p(project+'/tools'); FileUtils.cp(fixtures+'function_parameter.jyt', project+'/tools/own.jyt')
commands += 1
['interpret', 'admit'].each do |route|
  argv = route=='interpret' ? [HEY_RUN_BIN, 'tools/own.jyt'] : [pipeline, 'resolve-source', 'tools/own.jyt', out+'/own.admitted']
  _, e, s = Open3.capture3(env, 'timeout', '180', *argv, chdir:project)
  failures << "project-tools-#{route}: a program's own tools/ was admitted with annotations" if s.success? || !e.include?(message)
end
linked = out+'/linked-project'; FileUtils.mkdir_p(linked+'/tools'); File.symlink(root+'/stdlib', linked+'/stdlib')
FileUtils.cp(fixtures+'function_parameter.jyt', linked+'/tools/own.jyt')
{'interpret'=>[HEY_RUN_BIN, 'tools/own.jyt'], 'admit'=>[pipeline, 'resolve-source', 'tools/own.jyt', out+'/linked-own.admitted']}.each do |route, argv|
  commands += 1
  _, e, s = Open3.capture3(env.merge('JYT_ROOT'=>linked, 'JYT_STDLIB_PATH'=>linked+'/stdlib'), 'timeout', '180', *argv, chdir:linked)
  failures << "linked-stdlib-#{route}: a link allowed annotations" if s.success? || !e.include?(message)
end
check.('interpret-admitted', [HEY_RUN_BIN, fixtures+'admitted.jyt'], false)
check.('admit-admitted', [pipeline, 'resolve-source', fixtures+'admitted.jyt', out+'/admitted.admitted'], false)
check.('admit-toolchain-tool', [pipeline, 'resolve-source', root+'/tools/jyt_timeout.jyt', out+'/tool.admitted'], false)
abort("user annotation refusal FAIL\n" + failures.join("\n")) unless failures.empty?
puts "user annotation refusal PASS #{commands} commands"
