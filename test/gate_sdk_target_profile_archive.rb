#!/usr/bin/env ruby
# File-contract fixture only: no compiled stdlib/archive/SDK acceptance claim.
require 'json'
require 'digest'
require 'fileutils'
require 'open3'
HEY_RUN_BIN = ENV.fetch('HEY_RUN', File.expand_path('../build/jayotee', __dir__))
root = File.expand_path('..', __dir__)
seed = File.expand_path(ENV.fetch('HEYC'))
out = File.expand_path(ENV.fetch('OUT'))
sdk = out+'/sdk'
raise 'fresh archive fixture required' if File.exist?(sdk)
%w[bin libexec/jyt lib/hey/runtime lib/hey/toolchain stdlib].each { |dir| FileUtils.mkdir_p(sdk+'/'+dir) }
%w[bin/jayotee bin/jayotee-selfc bin/jayotee-package libexec/jyt/jyt-toolchain libexec/jyt/jyt-full libexec/jyt/jyt-resolve libexec/jyt-target-profile].each { |file| FileUtils.cp(seed,sdk+'/'+file) }
%w[jyt_runtime.o].each { |file| File.write(sdk+'/lib/hey/runtime/'+file,"packaging fixture only\n") }
File.write(sdk+'/lib/hey/toolchain/STATUS.md',"Target: linux-x64\nself_contained_sdk=true\nPackaging fixture only; not product qualification.\n")
File.write(sdk+'/stdlib/fixture.jyt',"# packaging fixture only\n")
env = ENV.keys.grep(/^(HEY_|HTGZ_)/).to_h { |key| [key,nil] }.merge('JYT_ROOT'=>root,'JYT_STDLIB_PATH'=>root+'/stdlib')
rows = []; failures = []
run = lambda do |name,args,expected=0|
  stdout,stderr,status = Open3.capture3(env,*args,chdir:root)
  File.write(out+'/'+name+'.log',stdout+stderr)
  rows << {name:name,exit:status.exitstatus,signal:status.termsig,expected:expected,command:args}
  failures << "#{name}: expected #{expected}, got #{status.inspect}: #{stdout+stderr}" unless Array(expected).include?(status.exitstatus)
  [stdout,stderr]
end
tool = [HEY_RUN_BIN,root+'/tools/jyt_target_archive.jyt']
archive = out+'/complete.tar.gz'
run.call('pack-present',tool+['pack','--sdk',sdk,'--target','linux-x64','--out',archive])
run.call('verify-present',tool+['verify','--archive',archive,'--target','linux-x64','--extract-to',out+'/verified'])
required = %w[libexec/jyt-target-profile libexec/jyt/jyt-full libexec/jyt/jyt-resolve]
payload = Dir.glob(out+'/verified/hey-*').find { |path| File.directory?(path) } || raise('no verified payload')
required.each_with_index do |relative,index|
  held = out+'/withheld-'+index.to_s
  File.rename(sdk+'/'+relative,held)
  begin
    stdout,stderr = run.call('pack-missing-'+index.to_s,tool+['pack','--sdk',sdk,'--target','linux-x64','--out',out+'/missing-'+index.to_s+'.tar.gz'],[1,70])
    failures << "pack missing #{relative} lacked exact refusal" unless (stdout+stderr).include?('missing '+relative)
  ensure
    File.rename(held,sdk+'/'+relative)
  end
  # Honest checksums alone cannot replace a mandatory native tool. Preserve the
  # original good archive; each omission gets its own fully resealed candidate.
  raise 'mandatory tool absent from original checksum inventory' unless File.read(payload+'/SHA256SUMS').include?('./'+relative)
  candidate_parent = out+'/candidate-'+index.to_s
  FileUtils.mkdir_p(candidate_parent)
  candidate = candidate_parent+'/'+File.basename(payload)
  FileUtils.cp_r(payload,candidate)
  File.delete(candidate+'/'+relative)
  files = Dir.glob(candidate+'/**/*',File::FNM_DOTMATCH).select { |path| File.file?(path) && path != candidate+'/SHA256SUMS' }.sort
  File.write(candidate+'/SHA256SUMS',files.map { |path| Digest::SHA256.file(path).hexdigest+'  ./'+path.delete_prefix(candidate+'/')+"\n" }.join)
  checksum_command = ENV.fetch('PATH').split(File::PATH_SEPARATOR).any? { |dir| File.executable?(File.join(dir,'sha256sum')) } ? ['sha256sum','-c','SHA256SUMS'] : ['shasum','-a','256','-c','SHA256SUMS']
  _,error,valid = Open3.capture3(*checksum_command,chdir:candidate)
  raise 'resealed checksum fixture is invalid: '+error unless valid.success?
  resealed = out+'/resealed-missing-'+index.to_s+'.tar.gz'
  _,error,packed = Open3.capture3('tar','-czf',resealed,'-C',candidate_parent,File.basename(candidate))
  raise error unless packed.success?
  stdout,stderr = run.call('verify-resealed-missing-'+index.to_s,tool+['verify','--archive',resealed,'--target','linux-x64','--extract-to',out+'/refused-'+index.to_s],[1,70])
  failures << "verify missing #{relative} lacked exact refusal" unless (stdout+stderr).include?('missing '+relative)
end
File.write(out+'/receipt.json',JSON.pretty_generate(scope:'Actual existing Hey archive pack/verify on labelled packaging payloads; valid recomputed checksums must not replace required constructor presence; no product/library/SDK qualification',
  seed_sha256:Digest::SHA256.file(seed).hexdigest,resealed_checksums_valid:true,rows:rows,failures:failures)+"\n")
abort failures.join("\n") unless failures.empty?
puts 'SDK target-profile archive contract: 8 cases passed'
