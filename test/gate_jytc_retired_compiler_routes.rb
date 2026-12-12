#!/usr/bin/env ruby
# Executed argv barriers, not a help-text or source-grep retirement claim.
# The product compile path (`bin/jayotee build`, bin/subcmds/jayotee-compile) refuses every retired backend/route option
# with exit 2 before any semantic work: nothing on stdout, the previous output untouched, no backend launched.
# Then the canonical product positives run: a build and its native output, a compiled program that receives a
# retired option spelling as data, the interpreter doing the same, the toolchain compiler query and target profile,
# and a mechanical link-ll.
# History: this gate once drove stage 0 through the same matrix plus its own subcommands (llvm-ir, build-mir,
# build-dir, --backends, the private seed build); those assertions were about runtime/heyc.c's dispatch and are
# deleted with stage 0.
# Usage: ruby test/gate_jytc_retired_compiler_routes.rb [IGNORED [OUT]]   (argument 1 is ignored: no compiler is
# selectable; the product is always bin/jayotee under this checkout)
require 'json'; require 'open3'; require 'digest'; require 'fileutils'; require 'shellwords'
HEY_RUN_BIN = File.expand_path('../bin/jayotee', __dir__)
root=File.expand_path('..',__dir__)
hey=root+'/bin/jayotee'
[hey, HEY_RUN_BIN, root+'/build/jyt-selfc', root+'/build/jyt-toolchain'].each { |tool| abort "missing product tool #{tool} (run make)" unless File.executable?(tool) }
out=File.expand_path(ARGV.fetch(1,root+'/build/regression-public-native-c-retired'))
FileUtils.mkdir_p(out)
env=ENV.keys.grep(/^(HEY_|HTGZ_)/).to_h{|k|[k,nil]}.merge('JYT_ROOT'=>root,'JYT_STDLIB_PATH'=>root+'/stdlib','JYT_COMPILER_BUILD_DIR'=>root+'/build','JYT_CACHE_HOME'=>out+'/cache/'+File.basename(root))
rows=[];failures=[]
launch_log=out+'/forbidden-backend-launches';launcher=out+'/forbidden-backend'
File.write(launcher,"#!/bin/sh\nprintf '%s\\n' launched >> #{Shellwords.escape(launch_log)}\nexit 91\n");File.chmod(0755,launcher)
forbidden={'JYT_SELFC_DRIVER'=>launcher,'JYT_LLVM_CC'=>launcher,'CLANG'=>launcher,'CC'=>launcher}
source=out+'/app.jyt';File.write(source,"program\n  says 42\nend\n")
missing=out+'/nonexistent.jyt'
raise 'missing-input fixtures unexpectedly exist' if File.exist?(missing)
# One shared matrix covers the retired dispatch spellings. build's options end
# before its source; compiler options after -o are errors, not application args.
flags=[['--llvm-direct'],['--backend','llvm-direct'],['--backend=llvm-direct'],['--emit-ll'],['--emit-llvm-ir']]
cases=[]
flags.each_with_index do |selection,n|
 [[false,missing],[true,source]].each do |present,input|
  cases<<['build-'+n.to_s+'-'+(present ? 'present':'missing'),selection,input,:retired]
 end
end
# A trailing ignored option previously entered the ordinary backend. The
# build grammar has no program-argument tail, unlike `hey FILE ARGS`.
flags.each_with_index{|selection,n|cases<<['build-trailing-'+n.to_s,selection,source,:trailing]}
# There is no --backend option at all: every backend name, retired or not, is refused.
%w[native-c native cnative c typed-ir-c typed-ir ir-c llvm llvm-direct self-hosted].each do |backend|
 [['--backend',backend],['--backend='+backend]].each_with_index{|selection,n|cases<<['build-'+backend+'-'+n.to_s,selection,source,:retired]}
end
%w[--native --cnative --native-c --typed-ir-c --ir-c --emit-c --emit-ir --emit-typed-ir --object --through-ir --through-typed-ir].each{|flag|cases<<['build-retired-'+flag,[flag],missing,:retired]}
cases.each do |name,selection,input,kind|
 path=out+'/'+name;FileUtils.mkdir_p(path);destination=path+'/output.native'
 sentinel="previous complete output\n"
 File.write(destination,sentinel)
 args=['build']
 if kind==:trailing;args += [input,'-o',destination,*selection]
 else;args += selection;args += [input,'-o',destination];end
 FileUtils.rm_f(launch_log)
 a,b,status=Open3.capture3(env.merge(forbidden),hey,*args,chdir:root,rlimit_core:0)
 File.binwrite(path+'/stdout',a);File.binwrite(path+'/stderr',b)
 expected_message=kind==:trailing ? /usage:/ : /unknown option/
 intact=File.binread(destination)==sentinel
 ok=status.exitstatus==2&&a.empty?&&b.match?(expected_message)&&intact&&!File.exist?(launch_log)
 rows<<{name:name,command:[hey,*args],expected:2,exit:status.exitstatus,signal:status.termsig,retired_before_semantic_work:ok,output_preserved:intact,backend_launched:File.exist?(launch_log)}
 failures<<name unless ok
end
File.write(out+'/receipt.json',JSON.pretty_generate(scope:'Actual product build wrong-path barriers only; canonical build/link/profile positives appended after refusals pass; no product qualification',compiler:{path:hey,sha256:Digest::SHA256.file(hey).hexdigest},dispatch_source_sha256:Digest::SHA256.file(root+'/bin/subcmds/jayotee-compile').hexdigest,rows:rows,failures:failures)+"\n")
abort 'wrong-route barriers FAILED: '+failures.join(', ') unless failures.empty?
# An absent product must fail; this gate never manufactures a pipeline or silently skips builds.
positive=env
held=[__FILE__,hey,root+'/bin/subcmds/jayotee-compile',root+'/build/jyt-selfc',root+'/build/jyt-toolchain'].to_h{|path|[File.expand_path(path),Digest::SHA256.file(path).hexdigest]}
run=lambda do |name,args,expected=0,expected_stdout=nil,extra_env={}|
 a,b,status=Open3.capture3(positive.merge(extra_env),*args,chdir:root,rlimit_core:0)
 File.binwrite(out+'/'+name+'.stdout',a);File.binwrite(out+'/'+name+'.stderr',b)
 rows<<{name:name,command:args,expected:expected,exit:status.exitstatus,signal:status.termsig}
 raise "#{name}: #{status.inspect}: #{a+b}" unless status.exitstatus==expected
 raise name+': output mismatch' if expected_stdout&&a!=expected_stdout
 a
end
native=out+'/canonical.native';run.call('canonical-build',[hey,'build',source,'-o',native]);run.call('canonical-native',[native],0,"42\n")
# A compiler-data program: exercise an actual compiler module and the program-argv boundary on the product build
# and on the interpreter (formerly a private seed build).
instrument=out+'/literal-instrument.jyt';File.write(instrument,<<~'HEY')
 import 'stdlib:JytLiteralData'
 import 'stdlib:Cli'
 program
   let decoded = JytLiteralData.double_body_bytes('a\u0000b')
   if !decoded.ok or decoded.byte_count != 3 or decoded.data[1] != 0
     fail 'literal instrument observed wrong decoded bytes'
   end
   says 'literal instrument ready'
   says Cli.args()[0]
 end
HEY
app=out+'/literal-instrument';run.call('instrument-build',[hey,'build',instrument,'-o',app]);run.call('instrument-native',[app,'--llvm-direct'],0,"literal instrument ready\n--llvm-direct\n")
run.call('program-argument-is-data',[HEY_RUN_BIN,instrument,'--llvm-direct'],0,"literal instrument ready\n--llvm-direct\n")
compiler=run.call('compiler-query',[hey,'toolchain','--compiler-path']);raise 'compiler query is not one path' unless compiler.end_with?("\n")&&compiler.count("\n")==1
compiler=compiler.byteslice(0,compiler.bytesize-1)
profile=run.call('target-profile',[hey,'toolchain','--target-profile','--compiler',compiler]);record=JSON.parse(profile);raise 'constructor returned incomplete raw profile' unless %w[family triple data_layout].all?{|key|record[key].is_a?(String)&&!record[key].empty?}
File.write(out+'/target.json',profile)
ll=out+'/mechanical.ll';File.write(ll,"define i32 @main() {\n  ret i32 0\n}\n");linked=out+'/mechanical.native'
run.call('mechanical-link',[hey,'link-ll',ll,'-o',linked]);run.call('mechanical-native',[linked])
held.each{|path,hash|raise 'held input changed '+path unless Digest::SHA256.file(path).hexdigest==hash}
File.write(out+'/receipt.json',JSON.pretty_generate(scope:'Executed product build barriers plus canonical build/native, compiled and interpreted program arguments, mechanical link and target constructor. stage0 lane retired: stage 0 deleted.',compiler:{path:hey,sha256:Digest::SHA256.file(hey).hexdigest},held_inputs:held,inputs_unchanged:true,rows:rows,failures:failures)+"\n")
puts "Wrong-route barriers and positive controls PASS #{rows.length} actual invocations"
