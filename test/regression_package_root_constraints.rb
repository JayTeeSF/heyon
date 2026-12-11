#!/usr/bin/env ruby
require 'json'
require 'digest'
require 'fileutils'
require 'open3'
driver,work=ARGV
abort 'native package driver and unique scratch root required' unless driver && work && !File.exist?(work)
driver=File.expand_path(driver)
work=File.expand_path(work)
FileUtils.mkdir_p(work)
puts "package_root_evidence=#{work}"
def run(driver,*args)
  out,err,status=Open3.capture3({'HEY_RC_ASSERT'=>'1'},driver,*args)
  raise "native package driver stderr: #{err}" unless err.empty?
  [JSON.parse(out),status.success?]
end
registry={'registry_version'=>1,'packages'=>{}}
definitions=[['z_child','1.0.0',{}],['z_child','2.0.0',{}],['a_parent','1.0.0',{'z_child'=>'>=1.0.0 <3.0.0'}],['bad_parent','1.0.0',{'z_child'=>'>=2.0.0 <3.0.0'}],
 ['chooser','2.0.0',{'z_child'=>'>=2.0.0 <3.0.0'}],['chooser','1.0.0',{'z_child'=>'1.0.0'}],['outer','1.0.0',{'chooser'=>'>=1.0.0 <3.0.0'}],
 ['cycle_a','1.0.0',{'cycle_b'=>'1.0.0'}],['cycle_b','1.0.0',{'cycle_a'=>'1.0.0'}]]
12.times do |i|
  definitions << ["chain_#{i}",'1.0.0',i==11 ? {} : {"chain_#{i+1}"=>'1.0.0'}]
end
definitions.each do |name,version,deps|
  package=File.join(work,"#{name}-#{version}")
  FileUtils.mkdir_p(File.join(package,'src'))
  File.write(File.join(package,'src/main.hey'),"module Probe\n  exposes value\n  fn value()\n    return 1\n  end\nend\n")
  File.write(File.join(package,'hey-package.json'),JSON.generate({'manifest_version'=>1,'name'=>name,'version'=>version,'modules'=>{'main'=>'src/main.hey'},'files'=>['src/main.hey'],'dependencies'=>deps}))
  packed,ok=run(driver,'pack',package,'--out',File.join(work,'releases'))
  raise "fixture pack failed: #{packed}" unless ok
  release_path=File.join(work,'releases',"#{name}-#{version}.release.json")
  release=JSON.parse(File.read(release_path))
  archive=File.join(work,'releases',release['archive'])
  entry={'release'=>release_path,'release_sha256'=>Digest::SHA256.file(release_path).hexdigest,'archive'=>archive}
  %w[archive_sha256 manifest_sha256 content_sha256].each{|key|entry[key]=release.fetch(key)}
  registry['packages'][name]||={}
  registry['packages'][name][version]=entry
end
index=File.join(work,'registry.json')
File.write(index,JSON.generate(registry))
def project(work,name,deps,index)
  path=File.join(work,name)
  FileUtils.mkdir_p(path)
  File.write(File.join(path,'app.hey'),"program\n  says 1\nend\n")
  File.write(File.join(path,'hey-package.json'),JSON.generate({'manifest_version'=>1,'name'=>name,'version'=>'0.1.0','modules'=>{'main'=>'app.hey'},'files'=>['app.hey'],'registry'=>index,'dependencies'=>deps}))
  path
end
path=project(work,'later_exact_root',{'a_parent'=>'1.0.0','z_child'=>'1.0.0'},index)
result,ok=run(driver,'ensure','--project',path,'--update-lock')
raise "RED: transitive candidate ignored later exact root constraint: #{result}" unless ok
lock=JSON.parse(File.read(File.join(path,'hey.lock.json')))
raise 'wrong child chosen' unless lock['packages']['z_child']['version']=='1.0.0'
raise 'abandoned child installed' if File.exist?(File.join(path,'.hey/packages/z_child/2.0.0'))
verified,ok=run(driver,'verify','--project',path)
raise "graph verification failed #{verified}" unless ok
bad=project(work,'unsatisfiable_roots',{'bad_parent'=>'1.0.0','z_child'=>'1.0.0'},index)
result,ok=run(driver,'ensure','--project',bad,'--update-lock')
raise 'unsatisfiable root/child constraints accepted' if ok
raise 'failed solver published a lock' if File.exist?(File.join(bad,'hey.lock.json'))
highest=project(work,'highest_compatible',{'a_parent'=>'1.0.0','z_child'=>'>=1.0.0 <3.0.0'},index)
result,ok=run(driver,'ensure','--project',highest,'--update-lock')
raise "highest compatible failed #{result}" unless ok
raise 'highest compatible changed' unless JSON.parse(File.read(File.join(highest,'hey.lock.json')))['packages']['z_child']['version']=='2.0.0'
object=project(work,'object_root',{'a_parent'=>'1.0.0','z_child'=>{'version'=>'1.0.0'}},index)
result,ok=run(driver,'ensure','--project',object,'--update-lock')
raise "object root failed #{result}" unless ok
raise 'object root version ignored' unless JSON.parse(File.read(File.join(object,'hey.lock.json')))['packages']['z_child']['version']=='1.0.0'
malformed=project(work,'malformed_root',{'a_parent'=>'1.0.0','z_child'=>true},index)
result,ok=run(driver,'ensure','--project',malformed,'--update-lock')
raise 'malformed root accepted' if ok
raise 'malformed root published lock' if File.exist?(File.join(malformed,'hey.lock.json'))
tampered=JSON.parse(JSON.generate(registry))
tampered['packages']['z_child']['1.0.0']['release_sha256']='0'*64
bad_index=File.join(work,'tampered-registry.json'); File.write(bad_index,JSON.generate(tampered))
hash_project=project(work,'tampered_release',{'a_parent'=>'1.0.0','z_child'=>'1.0.0'},bad_index)
result,ok=run(driver,'ensure','--project',hash_project,'--update-lock')
raise 'tampered release digest accepted' if ok
raise 'tampered release published lock' if File.exist?(File.join(hash_project,'hey.lock.json'))
rollback=project(work,'child_rollback',{'outer'=>'1.0.0','z_child'=>'1.0.0'},index)
result,ok=run(driver,'ensure','--project',rollback,'--update-lock')
raise "child rollback failed #{result}" unless ok
rollback_lock=JSON.parse(File.read(File.join(rollback,'hey.lock.json')))
raise 'child backtracking did not select compatible release' unless rollback_lock['packages']['chooser']['version']=='1.0.0'
result,ok=run(driver,'verify','--project',rollback)
raise "rollback graph verify failed #{result}" unless ok
cycle=project(work,'cyclic_graph',{'cycle_a'=>'1.0.0'},index)
result,ok=run(driver,'ensure','--project',cycle,'--update-lock')
raise 'cycle accepted' if ok
raise 'cycle published lock' if File.exist?(File.join(cycle,'hey.lock.json'))
raise 'cycle diagnosis lost' unless result['error'].include?('package_dependency_cycle')
deep=project(work,'deep_graph',{'chain_0'=>'1.0.0'},index)
result,ok=run(driver,'ensure','--project',deep,'--update-lock')
raise "deep graph failed #{result}" unless ok
deep_lock=JSON.parse(File.read(File.join(deep,'hey.lock.json')))
raise 'deep graph lost nodes during relocation' unless deep_lock['packages'].length==12
result,ok=run(driver,'verify','--project',deep)
raise "deep graph verify failed #{result}" unless ok
puts 'package_root_constraints=PASS later-exact-root highest-compatible object-root unsatisfiable malformed digest-refusal atomic-no-lock deep-graph-relocation child-rollback cycle-refusal'
