#!/usr/bin/env ruby
# Actual compiler constructors and typed artifacts are the authority. Ruby only
# runs the maintained tools and checks their outputs; recipients need no Ruby.
require 'json';require 'digest';require 'fileutils';require 'open3';require 'shellwords'
root=File.expand_path('..',__dir__);out=File.expand_path(ENV.fetch('OUT'));FileUtils.mkdir_p(out)
toolchain=root+'/build/jyt-toolchain';abort "missing #{toolchain} (run make)" unless File.executable?(toolchain);interp=root+'/build/jayotee';abort "missing #{interp} (run make)" unless File.executable?(interp);driver=File.expand_path(ENV.fetch('DRIVER',root+'/build/jyt-selfc'))
requests=JSON.parse(File.read(ENV.fetch('TARGET_REQUESTS')))
rows=[];env=ENV.keys.grep(/^(HEY_|HTGZ_)/).to_h { |k| [k,nil] }.merge('JYT_ROOT'=>root,'JYT_STDLIB_PATH'=>root+'/stdlib','JYT_CACHE_HOME'=>out+'/cache','HEY_COMPILER_SIDECAR_DIR'=>out+'/sidecars','JYT_COMPILER_BUILD_DIR'=>root+'/build','JYT_SELFC_BOOTSTRAP_PIPELINE'=>ENV.fetch('PIPELINE',root+'/build/jyt-selfc-pipeline-product'),'HEY_SELFC_RESOLVER'=>ENV.fetch('RESOLVER',root+'/build/jyt-resolve'),'HEY_SELFC_PROGRESS'=>'1')
env['HEY_SELFC_SEED_COMPILER']=toolchain
run=->(name,args,want=0) do
  o,e,s=Open3.capture3(env,*args,chdir:root,rlimit_core:0)
  File.binwrite(out+'/'+name+'.stdout',o);File.binwrite(out+'/'+name+'.stderr',e)
  rows << {name:name,argv:args,exit:s.exitstatus,signal:s.termsig,expected:want}
  raise "#{name}: expected#{want}, got#{s.exitstatus}: #{e}" unless s.exitstatus==want
  o
end
begin
  source=root+'/test/fixtures/compiler/typed_host_exports/application.jyt'
  contract=->(name,params,result) { {name:name,signature:{semantic_parameters:params,semantic_result:result,parameters:params.map { 'boxed' },result_kind:'boxed',parameter_modes:params.map { 'borrow' },result_ownership:'owned'}} }
  File.write(out+'/contracts.json',JSON.generate([contract.call('manifest',[],'String'),contract.call('code',['Int'],'Int')]))
  profile_options=->(r) { ['--target-compiler',r.fetch('compiler'),'--target-triple',r.fetch('target'),*r.fetch('flags').flat_map { |flag| ['--target-flag',flag] }] }
  requests.each do |request|
    name=request.fetch('name');compiler=request.fetch('compiler');target=request.fetch('target');flags=request.fetch('flags')
    argv=[toolchain,'toolchain','--target-profile','--compiler',compiler,'--target',target,*flags.flat_map { |flag| ['--flag',flag] }]
    profile=JSON.parse(run.call(name+'-constructor',argv))
    File.write(out+'/'+name+'.target.json',JSON.generate(profile))
    raise 'constructor dropped actual target' unless profile.fetch('triple').include?(request.fetch('expected_triple_fragment'))
    options=profile_options.call(request)
    command=[driver,'--emit-mir',*options,'--export','manifest','--export','code','--host-contracts',out+'/contracts.json',source,'-o',out+'/'+name+'.mir']
    run.call(name+'-mir',command)
    module_value=JSON.parse(File.read(out+'/'+name+'.mir'))
    raise 'MIR lost original configured target' unless module_value.dig('metadata','target_abi')==profile
    raise 'published constructor differs from actual original' unless JSON.parse(File.read(out+'/'+name+'.mir.target.json'))==profile
    exports=JSON.parse(File.read(out+'/'+name+'.mir.exports'))
    raise 'host export query used another target' unless exports['target_abi']==profile
    symbols=File.readlines(out+'/'+name+'.mir.host-symbols',chomp:true)
    raise 'selected export identities changed' unless symbols==exports['exports'].map { |row| row['symbol'] }
    run.call(name+'-llvm',[driver,'emit-llvm-mir',out+'/'+name+'.mir',out+'/'+name+'.ll',*options])
    run.call(name+'-object',[compiler,'--target='+target,*flags,'-Werror=override-module','-c',out+'/'+name+'.ll','-o',out+'/'+name+'.o'])
    run.call(name+'-warm',command)
    raise 'same configured request missed MIR cache' unless File.read(out+'/'+name+'-warm.stderr').include?('selfc_phase=mir event=done detail=cache-hit')
    changed=options+['--target-flag','-DHEY_TARGET_REQUEST_CACHE=2']
    run.call(name+'-flags-changed',[driver,'--emit-mir',*changed,'--export','manifest','--export','code','--host-contracts',out+'/contracts.json',source,'-o',out+'/'+name+'-changed.mir'])
    raise 'changed flag argv reused prior MIR cache' unless File.read(out+'/'+name+'-flags-changed.stderr').include?('selfc_phase=mir event=done detail=cache-miss')
    raise 'flag-only change altered target authority' unless JSON.parse(File.read(out+'/'+name+'-changed.mir.target.json'))==profile
    bad_flags=[toolchain,'toolchain','--target-profile','--compiler',compiler,'--target',target,'--flag','-fhey-nonexistent-compiler-option']
    raise 'failed constructor emitted profile bytes' unless run.call(name+'-bad-flag',bad_flags,2)==''
  end
  identities=requests.map { |r| File.readlines(out+'/'+r.fetch('name')+'-mir.stdout').find { |line| line.start_with?('selfhost_semantic_request=') } }
  raise 'explicit targets shared the host request identity' unless identities.compact.uniq.length==requests.length
  # Keep the original physical artifact unchanged: a different original
  # constructor is rejected even when the target ABI family happens to agree.
  original=requests[0];alternate=requests[1]
  File.write(out+'/refused.ll','previous complete output')
  run.call('same-family-wrong-profile',[driver,'emit-llvm-mir',out+'/'+original.fetch('name')+'.mir',out+'/refused.ll',*profile_options.call(alternate)],70)
  raise 'profile refusal overwrote output' unless File.read(out+'/refused.ll')=='previous complete output'
  run.call('missing-explicit-profile',[driver,'emit-llvm-mir',out+'/'+original.fetch('name')+'.mir',out+'/refused.ll'],70)
  run.call('native-host-request-refusal',[driver,*profile_options.call(original),source,'-o',out+'/native-refused'],70)
  run.call('link-query-request-refusal',[driver,'--link-inputs',*profile_options.call(original)],70)
  run.call('duplicate-target',[driver,'emit-llvm-mir',out+'/'+original.fetch('name')+'.mir',out+'/refused.ll',*profile_options.call(original),'--target-triple',original.fetch('target')],70)
  run.call('missing-flag-argument',[toolchain,'toolchain','--target-profile','--compiler',original.fetch('compiler'),'--flag'],2)
  # Independently compiling the old host-profile LLVM with override errors
  # enabled must fail; it cannot count as the corrected cross-target route.
  if ENV['OLD_HOST_LLVM']
    run.call('old-host-target-refusal',[original.fetch('compiler'),'--target='+original.fetch('target'),*original.fetch('flags'),'-Werror=override-module','-c',ENV.fetch('OLD_HOST_LLVM'),'-o',out+'/old-wrong.o'],1)
  end
  # Withdraw the actual argument forwarding from a private copy of the product constructor
  # (tools/jyt_toolchain_core.jyt, run interpreted; formerly a withdrawal of runtime/heyc.c, stage 0 deleted).
  # Both parser and real Clang stay present; unsupported flags wrongly succeed
  # only when this load-bearing transport is removed.
  original_core=File.binread(root+'/tools/jyt_toolchain_core.jyt')
  anchor="set command = [...command, ...flags, '-S', '-emit-llvm', '-x', 'c', '-o', '-', input]"
  raise 'flag forwarding anchor changed' unless original_core.scan(anchor).length==1
  withdrawn=original_core.sub(anchor) { anchor.sub('...flags, ','') }
  lab=out+'/toolchain-flags-withdrawn';FileUtils.mkdir_p(lab)
  File.binwrite(lab+'/jyt_toolchain_core.jyt',withdrawn);FileUtils.cp(root+'/tools/jyt_toolchain_test.jyt',lab+'/jyt_toolchain_test.jyt')
  File.write(out+'/withdrawal-pins.json',JSON.pretty_generate(original_sha256:Digest::SHA256.hexdigest(original_core),withdrawn_sha256:Digest::SHA256.hexdigest(withdrawn))+"\n")
  result=run.call('flag-forwarding-withdrawal',[interp,lab+'/jyt_toolchain_test.jyt','toolchain','--target-profile','--compiler',original.fetch('compiler'),'--target',original.fetch('target'),'--flag','-fhey-nonexistent-compiler-option'])
  raise 'actual flag forwarding withdrawal did not expose acceptance' unless JSON.parse(result).fetch('triple').include?(original.fetch('expected_triple_fragment'))
rescue StandardError=>e
  failure=e.message
  raise
ensure
  File.write(out+'/receipt.json',JSON.pretty_generate(head:Open3.capture2('git','rev-parse','HEAD',chdir:root)[0].strip,requests:requests,rows:rows,failure:failure)+"\n")
end
puts "SDK original target profiles PASS #{rows.length} commands"
