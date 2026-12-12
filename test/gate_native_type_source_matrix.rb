#!/usr/bin/env ruby
# Required source positives from the retired textual type-emitter gate. A
# missing canonical owner/carrier remains RED; no legacy application backend.
require 'json';require 'digest';require 'fileutils';require 'open3';require 'tmpdir'
root=File.expand_path('..',__dir__);out=File.expand_path(ENV.fetch('OUT'){Dir.mktmpdir('native-type-source-')});FileUtils.mkdir_p(out)
# Product route only (stage 0 deleted): the product pipeline is the instrument and the toolchain owner links.
hey=root+'/bin/jayotee';toolchain=File.expand_path(ENV.fetch('TOOLCHAIN',root+'/build/jyt-toolchain'))
host=File.expand_path(ENV.fetch('PIPELINE',root+'/build/jyt-selfc-pipeline-product'))
{'toolchain'=>toolchain,'pipeline'=>host}.each{|name,path|abort "native type source matrix FAIL: missing product #{name}: #{path}" unless File.executable?(path)}
env=ENV.keys.grep(/^(HEY_|HTGZ_)/).to_h{|k|[k,nil]}.merge('JYT_ROOT'=>root,'JYT_STDLIB_PATH'=>root+'/stdlib','JYT_CACHE_HOME'=>out+'/cache','JYT_COMPILER_BUILD_DIR'=>out+'/build','HEY_SELFC_SEED_COMPILER'=>toolchain,'HEY_STDLIB_HEYC'=>toolchain)
rows=[];failures=[];inputs={};record=->{File.write(out+'/receipt.json',JSON.pretty_generate(scope:'Required canonical native source type-query matrix; any missing admission/semantic/physical family is RED',inputs:inputs,rows:rows,failures:failures)+"\n")}
run=->(label,args){o,e,s=Open3.capture3(env,'timeout','180',*args,chdir:root,rlimit_core:0);File.write(out+'/'+label+'.stdout',o);File.write(out+'/'+label+'.stderr',e);rows<<{name:label,args:args,exit:s.exitstatus,signal:s.termsig};record.call;raise label+': '+e+o unless s.success?;o}
names=%w[dot_type_receiver_kinds dot_type_untyped_param]
paths=[__FILE__,host,toolchain,*names.flat_map{|name|[root+'/test/fixtures/compiler/'+name+'.jyt',root+'/test/fixtures/compiler/'+name+'.expected']}]
inputs=paths.to_h{|path|[path,Digest::SHA256.file(path).hexdigest]}
profile=run.call('target',[hey,'toolchain','--target-profile','--compiler',ENV.fetch('CC','clang')]);File.write(out+'/target.json',profile);phase=['--target-profile',out+'/target.json']
names.each do |name|
 begin
  source=root+'/test/fixtures/compiler/'+name+'.jyt';prefix=out+'/'+name
  run.call(name+'-hir',[host,'emit-hir',source,prefix+'.hir'])
  run.call(name+'-ordered',[host,'lower-mir',prefix+'.hir',prefix+'.ordered',*phase])
  run.call(name+'-physical',[host,'annotate-mir',source,prefix+'.ordered',prefix+'.mir',prefix+'.hir.resolution',*phase])
  run.call(name+'-llvm',[host,'emit-llvm',prefix+'.mir',prefix+'.ll',*phase])
  run.call(name+'-link',[hey,'link-ll',prefix+'.ll','-o',prefix])
  actual=run.call(name+'-native',[prefix]);expected=File.binread(root+'/test/fixtures/compiler/'+name+'.expected')
  raise name+': pinned native transcript changed' unless actual==expected
 rescue RuntimeError => error
  failures << {fixture:name,required:true,error:error.message};record.call
 end
end
raise 'source changed under source matrix' unless inputs.all?{|path,digest|Digest::SHA256.file(path).hexdigest==digest}
record.call
abort failures.map{|row|row[:error]}.join("\n") unless failures.empty?
puts "native type source matrix PASS #{rows.length} commands"
