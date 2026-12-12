#!/usr/bin/env ruby
require 'json'; require 'digest'; require 'fileutils'; require 'open3'; require 'shellwords'; require 'tmpdir'
root=File.expand_path('..',__dir__)
out=File.expand_path(ENV.fetch('OUT'){Dir.mktmpdir('native-string-conversion-')});FileUtils.mkdir_p(out)
# Product route only (stage 0 deleted): the instrument is the product pipeline, the probe is built by the
# product compiler, and the toolchain owner links. A missing product tool is a failure, never a skip.
hey=root+'/bin/jayotee'
toolchain=File.expand_path(ENV.fetch('TOOLCHAIN',root+'/build/jyt-toolchain'))
host=File.expand_path(ENV.fetch('PIPELINE',root+'/build/jyt-selfc-pipeline-product'))
probe=File.expand_path(ENV.fetch('PROBE',out+'/probe'))
{'toolchain'=>toolchain,'pipeline'=>host}.each{|name,path|abort "native String conversion FAIL: missing product #{name}: #{path}" unless File.executable?(path)}
env=ENV.keys.grep(/^(HEY_|HTGZ_)/).to_h{|key|[key,nil]}.merge('JYT_ROOT'=>root,'JYT_STDLIB_PATH'=>root+'/stdlib','JYT_CACHE_HOME'=>out+'/cache','JYT_COMPILER_BUILD_DIR'=>out+'/build','HEY_SELFC_SEED_COMPILER'=>toolchain,'HEY_STDLIB_HEYC'=>toolchain)
rows=[];inputs={}
record=->{File.write(out+'/receipt.json',JSON.pretty_generate(scope:'Admitted Core.to_s default call, owned String runtime result and independent physical validation; full native authority remains OPEN',inputs:inputs,rows:rows)+"\n")}
run=->(name,args,expected=0,extra={}){o,e,s=Open3.capture3(env.merge(extra),'timeout','180',*args,chdir:root,rlimit_core:0);File.write(out+'/'+name+'.stdout',o);File.write(out+'/'+name+'.stderr',e);rows<<{name:name,args:args,exit:s.exitstatus,expected:expected,signal:s.termsig};record.call;raise name+': '+o+e unless s.exitstatus==expected;[o,e]}
unless ENV['PROBE']
 run.call('build-probe',[hey,'build',root+'/test/fixtures/compiler/declared_return_shadow_probe.jyt','-o',probe])
end
paths=[__FILE__,host,probe,toolchain,root+'/test/fixtures/compiler/native_string_conversion.jyt',root+'/test/fixtures/native/native_string_conversion.c',root+'/test/fixtures/compiler/admitted_hir_boundary/main.jyt',root+'/test/fixtures/compiler/admitted_hir_boundary/labels.jyt',*Dir.glob(root+'/{stdlib,compiler/generated,compiler/schema,runtime}/**/*').select{|p|File.file?(p)&&p.match?(/\.(jyt|hey|c|h|inc|json|tsv)$/)}]
hashes=->{paths.to_h{|p|[p,Digest::SHA256.file(p).hexdigest]}};inputs=hashes.call
cc=ENV.fetch('CC','clang');profile,=run.call('target',[hey,'toolchain','--target-profile','--compiler',cc]);File.write(out+'/target.json',profile);phase=['--target-profile',out+'/target.json']
source=root+'/test/fixtures/compiler/native_string_conversion.jyt'
# This ordinary existing source was the actual cold-cache failure, not synthetic IR.
default=root+'/test/fixtures/compiler/admitted_hir_boundary/main.jyt'
run.call('default-hir',[host,'emit-hir',default,out+'/default.hir'])
run.call('default-ordered',[host,'lower-mir',out+'/default.hir',out+'/default.ordered',*phase])
run.call('default-physical',[host,'annotate-mir',default,out+'/default.ordered',out+'/default.mir',out+'/default.hir.resolution',*phase])
run.call('default-llvm',[host,'emit-llvm',out+'/default.mir',out+'/default.ll',*phase])
run.call('default-link',[hey,'link-ll',out+'/default.ll','-o',out+'/default'])
actual,=run.call('default-native',[out+'/default']);raise 'default interpolation output changed' unless actual=="item 14\nitem 14\n"
# Syntax formatting owns a compiler role, independent of lexical default-call
# exposure. Both paths still require their actual admitted semantic declaration.
sandbox=out+'/authority-root';FileUtils.mkdir_p(sandbox+'/stdlib')
Dir.children(root+'/stdlib').each do |name|
 name=='runtime_bindings' ? FileUtils.cp_r(root+'/stdlib/'+name,sandbox+'/stdlib/'+name) : File.symlink(root+'/stdlib/'+name,sandbox+'/stdlib/'+name)
end
File.symlink(root+'/compiler',sandbox+'/compiler')
prelude=sandbox+'/stdlib/runtime_bindings/JytPrelude.jyt';original_prelude=File.read(prelude);needle='implicit bare to_s extern fn to_s(value: Value) -> String = jyt_llvm_to_s_value_string(boxed) -> str intrinsic(stringify)';raise 'missing original declaration' unless original_prelude.scan(needle).size==1
{'no-implicit'=>needle.delete_prefix('implicit '),'no-declaration'=>'','wrong-result'=>needle.sub('-> String','-> Bool')}.each do |mutation,replacement|
 File.write(prelude,original_prelude.sub(needle,replacement))
 {'direct'=>"program\n says to_s(7)\nend\n",'interpolation'=>"program\n says \"v=\#{7}\"\nend\n"}.each do |kind,text|
  stem=out+'/'+mutation+'-'+kind;File.write(stem+'.jyt',text);File.write(stem+'.hir','previous complete output')
  expected=mutation=='no-implicit'&&kind=='interpolation'?0:70
  _,error=run.call(mutation+'-'+kind,[host,'emit-hir',stem+'.jyt',stem+'.hir'],expected,{'JYT_ROOT'=>sandbox,'JYT_STDLIB_PATH'=>sandbox+'/stdlib'})
  if expected==70
   raise 'original-declaration refusal replaced output' unless File.read(stem+'.hir')=='previous complete output'
   raise 'wrong syntax-owner refusal boundary' if mutation=='no-declaration'&&kind=='interpolation'&&!error.include?('runtime call has no typed declaration')
  end
 end
end
File.write(prelude,original_prelude)
run.call('hir',[host,'emit-hir',source,out+'/program.hir'])
run.call('ordered',[host,'lower-mir',out+'/program.hir',out+'/program.ordered',*phase])
run.call('physical',[host,'annotate-mir',source,out+'/program.ordered',out+'/program.mir',out+'/program.hir.resolution',*phase])
run.call('llvm',[host,'emit-llvm',out+'/program.mir',out+'/program.ll',*phase])
ordered=JSON.parse(File.read(out+'/program.ordered'));physical=JSON.parse(File.read(out+'/program.mir'))
ops=->(m){m.fetch('items').flat_map{|i|i.fetch('body')}}
selected=lambda do |m|
  tid = (m['abi_contracts'] || []).find { |c| c.dig('abi', 'symbol') == 'jyt_llvm_to_s_value_string' }&.fetch('runtime_target_id')
  ops.call(m).find { |s| s.dig('value', 'abi', 'symbol') == 'jyt_llvm_to_s_value_string' || (tid && s.dig('value', 'target', 'runtime_target_id') == tid) }
end
raise 'ordered String owner/result missing' unless selected.call(ordered).values_at('semantic_type','representation','ownership')==%w[String str owned]
raise 'physical String result lost failure or operation metadata' unless selected.call(physical).dig('value','failure_contract')=='work-unit-unwind' && selected.call(physical).dig('value','semantic_type')=='String' && selected.call(physical).dig('value','machine_signature')
mutants={}
{'ordered'=>ordered,'physical'=>physical}.each do |form,original|
 {'wrong-owner'=>->(s){s['ownership']='trivial'},'semantic-retag'=>->(s){s['semantic_type']=s['value']['semantic_type']='Value'},'wrong-result-carrier'=>->(s){s['representation']='boxed'},'wrong-symbol'=>->(s){s['value']['abi']['symbol']='hey_missing_type'},'taking-argument'=>->(s){s['value']['abi']['parameter_modes'][0]='take'},'missing-failure-contract'=>->(s){s['value'].delete('failure_contract')}}.each do |name,change|
  value=Marshal.load(Marshal.dump(original));change.call(selected.call(value));mutants[form+'-'+name]=value
 end
 value=Marshal.load(Marshal.dump(original));value['declarations'].reject!{|d|d.dig('target','runtime_target_id')==921413014};call=selected.call(value)['value'];call.delete('semantic_type');call.delete('failure_contract');call['target'].delete('operation_id');mutants[form+'-whole-contract-withdrawn']=value
end
mutants.each do |name,value|
 path=out+'/'+name+'.mir';File.write(path,JSON.generate(value));run.call(name,[host,'validate-mir',path],70)
 if name.start_with?('physical-')
  run.call(name+'-independent',[probe,'physical-check',path],70)
  File.write(path+'.ll','previous complete output');run.call(name+'-llvm',[host,'emit-llvm',path,path+'.ll',*phase],70)
  raise 'bad physical module replaced previous output' unless File.read(path+'.ll')=='previous complete output'
 end
end
app=out+'/application.jyt';File.write(app,"program\n says to_s(7)\n says to_s(\"before\\u0000after\")\nend\n")
run.call('application-hir',[host,'emit-hir',app,out+'/application.hir'])
run.call('application-ordered',[host,'lower-mir',out+'/application.hir',out+'/application.ordered',*phase])
run.call('application-physical',[host,'annotate-mir',app,out+'/application.ordered',out+'/application.mir',out+'/application.hir.resolution',*phase])
run.call('application-llvm',[host,'emit-llvm',out+'/application.mir',out+'/application.ll',*phase])
run.call('application-link',[hey,'link-ll',out+'/application.ll','-o',out+'/application'])
actual,=run.call('application-native',[out+'/application']);raise 'source native output changed' unless actual=="7\nbefore\u0000after\n"
{
 'lexical-shadow'=>["fn to_s(value) -> String\n says 'user'\n return 'shadow'\nend\nprogram\n says \"v=\#{7}\"\n says to_s(7)\nend\n","v=7\nuser\nshadow\n"],
 'concealed-default'=>["import 'stdlib:BuiltIns' conceals: [to_s]\nprogram\n says \"v=\#{7}\"\nend\n","v=7\n"],
 'dynamic-nul'=>["fn choose(take: Bool)\n if take\n return \"A\\u0000B\"\n end\n return 7\nend\nprogram\n says \"L\#{choose(true)}R\"\nend\n","LA\u0000BR\n"],
 'once-display'=>["fn effect(value)\n says 'once'\n return value\nend\nprogram\n says \"\#{effect(18446744073709551616)}:\#{effect(1.5)}\"\nend\n","once\nonce\n18446744073709551616:1.5\n"]
}.each do |name,(text,want)|
 stem=out+'/'+name;File.write(stem+'.jyt',text)
 run.call(name+'-hir',[host,'emit-hir',stem+'.jyt',stem+'.hir']);run.call(name+'-ordered',[host,'lower-mir',stem+'.hir',stem+'.ordered',*phase]);run.call(name+'-physical',[host,'annotate-mir',stem+'.jyt',stem+'.ordered',stem+'.mir',stem+'.hir.resolution',*phase]);run.call(name+'-llvm',[host,'emit-llvm',stem+'.mir',stem+'.ll',*phase]);run.call(name+'-link',[hey,'link-ll',stem+'.ll','-o',stem]);actual,=run.call(name+'-native',[stem]);raise name+' source result/effect changed' unless actual==want
 if name=='dynamic-nul'
  value=JSON.parse(File.read(stem+'.hir'))['items'].find{|i|i['name']=='choose'};raise 'dynamic String control was specialized away' unless value['semantic_result']=='Value'
 end
end
item=physical['items'].find{|i|i['name']=='native_string_conversion'};symbol=physical['links'].find{|link|link['target']==item['target']}.fetch('symbol');raise 'invalid C symbol' unless symbol.match?(/\A[A-Za-z_][A-Za-z0-9_]*\z/)
File.write(out+'/native_string_symbol.h',"#define CALL_TO_S #{symbol}\n")
failure_item=physical['items'].find{|i|i['name']=='native_string_failure'};failure_symbol=physical['links'].find{|link|link['target']==failure_item['target']}.fetch('symbol');raise 'invalid failure symbol' unless failure_symbol.match?(/\A[A-Za-z_][A-Za-z0-9_]*\z/)
File.open(out+'/native_string_symbol.h','a'){|file|file.puts "#define CALL_FAIL #{failure_symbol}"}
File.write(out+'/prototype.c',"#include \"hey_runtime.h\"\nHeyStr prototype(JytValue *v) { return jyt_llvm_to_s_value_string(v); }\n")
run.call('native-prototype',[cc,'-Werror','-Iruntime','-S','-emit-llvm',out+'/prototype.c','-o',out+'/prototype.ll'])
raise 'native String conversion reverted to a pointer' if File.read(out+'/prototype.ll').match?(/declare ptr @jyt_llvm_to_s_value_string/)
flags=->(kind){o,e,s=Open3.capture3(env,root+'/bin/subcmds/jayotee-openssl-flags',kind,chdir:root);raise e unless s.success?;Shellwords.split(o)}
cflags=flags.call('cflags');libs=flags.call('libs')
{'o0'=>%w[-O0],'o2'=>%w[-O2],'asan'=>%w[-O1 -g -fsanitize=address -fno-omit-frame-pointer],'ubsan'=>%w[-O1 -g -fsanitize=undefined -fno-sanitize-recover=all]}.each do |name,options|
 run.call(name+'-object',[cc,*options,'-c',out+'/program.ll','-o',out+'/'+name+'.o'])
 run.call(name+'-build',[cc,'-std=c11','-pthread','-DHEY_RUNTIME_TEST_HOOKS',*options,*cflags,'-Iruntime','-I'+out,'test/fixtures/native/native_string_conversion.c','runtime/jyt_str.c',out+'/'+name+'.o','-lm',*libs,'-o',out+'/'+name])
 o,e=run.call(name+'-native',[out+'/'+name],0,{'JYT_RC_ASSERT'=>'1','JYT_ALLOC_STATS'=>'1','ASAN_OPTIONS'=>'detect_stack_use_after_return=1:detect_leaks=0','UBSAN_OPTIONS'=>'halt_on_error=1'})
 raise 'native result/borrow/frame contract failed' unless o=="native String conversion PASS\n"
 stats=JSON.parse(e.lines.find{|l|l.start_with?('JYT_ALLOC_STATS ')}.delete_prefix('JYT_ALLOC_STATS '));raise 'native boxes leaked' unless stats['boxes_made']>0 && stats['boxes_made']==stats['boxes_retired'] && stats['boxes_live']==0
end
raise 'source changed under native consumer' unless hashes.call==inputs
record.call;puts "native String conversion PASS #{rows.length} commands"
