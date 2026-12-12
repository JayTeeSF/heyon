#!/usr/bin/env ruby
require 'json'; require 'digest'; require 'fileutils'; require 'open3'; require 'shellwords'; require 'tmpdir'
root=File.expand_path('..',__dir__)
out=File.expand_path(ENV.fetch('OUT'){Dir.mktmpdir('native-type-result-')});FileUtils.mkdir_p(out)
# Product route only (stage 0 deleted): the product pipeline is the instrument and the toolchain owner links.
hey=root+'/bin/jayotee';toolchain=File.expand_path(ENV.fetch('TOOLCHAIN',root+'/build/jyt-toolchain'))
host=File.expand_path(ENV.fetch('PIPELINE',root+'/build/jyt-selfc-pipeline-product'))
{'toolchain'=>toolchain,'pipeline'=>host}.each{|name,path|abort "native type result FAIL: missing product #{name}: #{path}" unless File.executable?(path)}
env=ENV.keys.grep(/^(HEY_|HTGZ_)/).to_h{|key|[key,nil]}.merge('JYT_ROOT'=>root,'JYT_STDLIB_PATH'=>root+'/stdlib','JYT_CACHE_HOME'=>out+'/cache','JYT_COMPILER_BUILD_DIR'=>out+'/build','HEY_SELFC_SEED_COMPILER'=>toolchain,'HEY_STDLIB_HEYC'=>toolchain)
rows=[];inputs={}
record=->{File.write(out+'/receipt.json',JSON.pretty_generate(scope:'Admitted Core.type default call, owned String runtime result and independent physical validation; full native authority remains OPEN',inputs:inputs,rows:rows)+"\n")}
run=->(name,args,expected=0,extra={}){o,e,s=Open3.capture3(env.merge(extra),'timeout','180',*args,chdir:root,rlimit_core:0);File.write(out+'/'+name+'.stdout',o);File.write(out+'/'+name+'.stderr',e);rows<<{name:name,args:args,exit:s.exitstatus,expected:expected,signal:s.termsig};record.call;raise name+': '+o+e unless s.exitstatus==expected;[o,e]}
paths=[__FILE__,host,toolchain,root+'/test/fixtures/compiler/native_type_result.jyt',root+'/test/fixtures/native/native_type_result.c',*Dir.glob(root+'/{stdlib,compiler/generated,compiler/schema,runtime}/**/*').select{|p|File.file?(p)&&p.match?(/\.(hey|c|h|inc|json|tsv)$/)}]
hashes=->{paths.to_h{|p|[p,Digest::SHA256.file(p).hexdigest]}};inputs=hashes.call
cc=ENV.fetch('CC','clang');profile,=run.call('target',[hey,'toolchain','--target-profile','--compiler',cc]);File.write(out+'/target.json',profile);phase=['--target-profile',out+'/target.json']
source=root+'/test/fixtures/compiler/native_type_result.jyt'
run.call('hir',[host,'emit-hir',source,out+'/program.hir'])
run.call('ordered',[host,'lower-mir',out+'/program.hir',out+'/program.ordered',*phase])
run.call('physical',[host,'annotate-mir',source,out+'/program.ordered',out+'/program.mir',out+'/program.hir.resolution',*phase])
run.call('llvm',[host,'emit-llvm',out+'/program.mir',out+'/program.ll',*phase])
ordered=JSON.parse(File.read(out+'/program.ordered'));physical=JSON.parse(File.read(out+'/program.mir'))
ops=->(m){m.fetch('items').flat_map{|i|i.fetch('body')}}
selected=->(m){ops.call(m).find{|s|s.dig('value','target','runtime_target_id')==1361572173}}
raise 'ordered String owner/result missing' unless selected.call(ordered).values_at('semantic_type','representation','ownership')==%w[String str owned]
raise 'physical String result lost failure or operation metadata' unless selected.call(physical).dig('value','failure_contract')=='work-unit-unwind' && selected.call(physical).dig('value','semantic_type')=='String' && selected.call(physical).dig('value','machine_signature')
mutants={}
{'ordered'=>ordered,'physical'=>physical}.each do |form,original|
 {'wrong-owner'=>->(s){s['ownership']='trivial'},'semantic-retag'=>->(s){s['semantic_type']=s['value']['semantic_type']='Value'},'wrong-result-carrier'=>->(s){s['representation']='boxed'},'wrong-symbol'=>->(s){s['value']['abi']['symbol']='hey_missing_type'},'taking-argument'=>->(s){s['value']['abi']['parameter_modes'][0]='take'},'missing-failure-contract'=>->(s){s['value'].delete('failure_contract')}}.each do |name,change|
  value=Marshal.load(Marshal.dump(original));change.call(selected.call(value));mutants[form+'-'+name]=value
 end
 value=Marshal.load(Marshal.dump(original));value['declarations'].reject!{|d|d.dig('target','runtime_target_id')==1361572173};call=selected.call(value)['value'];call.delete('semantic_type');call.delete('failure_contract');call['target'].delete('operation_id');mutants[form+'-whole-contract-withdrawn']=value
end
mutants.each{|name,value|path=out+'/'+name+'.mir';File.write(path,JSON.generate(value));run.call(name,[host,'validate-mir',path],70)}
app=out+'/application.jyt';File.write(app,"program\n says type(7)\n says type(\"before\\u0000after\")\nend\n")
run.call('application-hir',[host,'emit-hir',app,out+'/application.hir'])
run.call('application-ordered',[host,'lower-mir',out+'/application.hir',out+'/application.ordered',*phase])
run.call('application-physical',[host,'annotate-mir',app,out+'/application.ordered',out+'/application.mir',out+'/application.hir.resolution',*phase])
run.call('application-llvm',[host,'emit-llvm',out+'/application.mir',out+'/application.ll',*phase])
run.call('application-link',[hey,'link-ll',out+'/application.ll','-o',out+'/application'])
actual,=run.call('application-native',[out+'/application']);raise 'source native output changed' unless actual=="integer\nstring\n"
item=physical['items'].find{|i|i['name']=='native_type_result'};symbol=physical['links'].find{|link|link['target']==item['target']}.fetch('symbol');raise 'invalid C symbol' unless symbol.match?(/\A[A-Za-z_][A-Za-z0-9_]*\z/)
# The C harness must declare the export with the carrier its typed ABI publishes. An unannotated public export
# returns its String boxed (result_kind boxed, semantic String): a JytValue *, never a raw JytStr pair.
export=physical['export_abis'].find{|abi|abi['target']==item['target']}
raise 'native type export ABI missing' unless export
raise "native type export result is #{export['result_kind']}, harness expects boxed" unless export['result_kind']=='boxed' && item['semantic_result']=='String'
raise 'C harness prototype does not match the boxed export result' unless File.read(root+'/test/fixtures/native/native_type_result.c').include?('extern JytValue *CALL_TYPE(JytValue *);')
File.write(out+'/native_type_symbol.h',"#define CALL_TYPE #{symbol}\n")
File.write(out+'/prototype.c',"#include \"hey_runtime.h\"\nHeyStr prototype(JytValue *v) { return jyt_llvm_type_value_string(v); }\n")
run.call('native-prototype',[cc,'-Werror','-Iruntime','-S','-emit-llvm',out+'/prototype.c','-o',out+'/prototype.ll'])
raise 'native type result reverted to a pointer' if File.read(out+'/prototype.ll').match?(/declare ptr @jyt_llvm_type_value_string/)
flags=->(kind){o,e,s=Open3.capture3(env,root+'/bin/subcmds/jayotee-openssl-flags',kind,chdir:root);raise e unless s.success?;Shellwords.split(o)}
cflags=flags.call('cflags');libs=flags.call('libs')
{'o0'=>%w[-O0],'o2'=>%w[-O2],'asan'=>%w[-O1 -g -fsanitize=address -fno-omit-frame-pointer],'ubsan'=>%w[-O1 -g -fsanitize=undefined -fno-sanitize-recover=all]}.each do |name,options|
 run.call(name+'-object',[cc,*options,'-c',out+'/program.ll','-o',out+'/'+name+'.o'])
 run.call(name+'-build',[cc,'-std=c11','-pthread','-DHEY_RUNTIME_TEST_HOOKS',*options,*cflags,'-Iruntime','-I'+out,'test/fixtures/native/native_type_result.c','runtime/jyt_str.c',out+'/'+name+'.o','-lm',*libs,'-o',out+'/'+name])
 o,e=run.call(name+'-native',[out+'/'+name],0,{'JYT_RC_ASSERT'=>'1','JYT_ALLOC_STATS'=>'1','ASAN_OPTIONS'=>'detect_stack_use_after_return=1:detect_leaks=0','UBSAN_OPTIONS'=>'halt_on_error=1'})
 raise 'native result/borrow/frame contract failed' unless o=="native type result PASS\n"
 stats=JSON.parse(e.lines.find{|l|l.start_with?('JYT_ALLOC_STATS ')}.delete_prefix('JYT_ALLOC_STATS '));raise 'native boxes leaked' unless stats['boxes_made']>0 && stats['boxes_made']==stats['boxes_retired'] && stats['boxes_live']==0
end
raise 'source changed under native consumer' unless hashes.call==inputs
record.call;puts "native type result PASS #{rows.length} commands"
