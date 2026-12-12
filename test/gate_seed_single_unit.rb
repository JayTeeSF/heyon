#!/usr/bin/env ruby
# Run the real seed/bootstrap orchestration with small, instrumented compiler
# boundary fixtures. This proves scheduling and manifest order, not compilation.
require 'json'
require 'digest'
require 'fileutils'
require 'tmpdir'
require 'open3'
require 'rbconfig'
root = File.expand_path('..', __dir__)
failures = []
Dir.mktmpdir('hey-seed-single-unit-') do |tmp|
  fixture = <<~'SCRIPT'
    #!/usr/bin/env ruby
    require 'json'; require 'digest'; require 'fileutils'
    def event(started)
      File.open(ENV.fetch('SEED_ACTIVITY'), File::RDWR | File::CREAT, 0600) do |f|
        f.flock(File::LOCK_EX)
        text=f.read; j=text.empty? ? {'active'=>[], 'peak'=>0, 'events'=>[]} : JSON.parse(text)
        started ? j['active'].push(Process.pid) : j['active'].delete(Process.pid)
        j['peak']=[j['peak'],j['active'].size].max
        j['events'] << [started ? 'start' : 'finish', Process.pid, ARGV.first]
        f.rewind; f.write(JSON.generate(j)); f.truncate(f.pos)
      end
    end
    event(true)
    at_exit { event(false) }
    sleep 0.08
    if File.basename($PROGRAM_NAME) == 'clang'
      if ARGV == ['--version']; puts 'seed scheduling test compiler fixture'
      else; output=ARGV[ARGV.index('-o')+1]; File.write(output,'fixture object'); end
      exit
    end
    command, *args = ARGV
    c_body = "/* hey-mir-c: unit_kind=application */\nint seed_fixture(void) { return 0; }\n"
    case command
    when 'source-graph-hash'; puts 'fixture-graph'
    when 'resolve-source'
      source = File.expand_path(args[0])
      File.write(args[1], JSON.generate('snapshot'=>{'parse_artifact'=>{'source_identity'=>{'source_sha256'=>Digest::SHA256.file(source).hexdigest},'source_graph_sha256'=>'fixture-graph'}}))
    when 'compile-c-admitted'
      File.write(args[1], c_body)
    when 'emit-c'
      File.write(args[1], c_body)
    else; abort "unexpected fixture command #{command}"
    end
  SCRIPT
  bin=tmp+'/bin'; FileUtils.mkdir_p(bin)
  pipeline=bin+'/pipeline'; File.write(pipeline,fixture); File.chmod(0755,pipeline)
  File.write(pipeline+'.build-cache.json',JSON.generate('schema'=>'hey-native-build-inputs-v1','builder'=>'seed','seed_sha256sums_sha256'=>'4'*64))
  File.write(bin+'/clang',fixture); File.chmod(0755,bin+'/clang')
  xz, error, status = Open3.capture3('/bin/sh', '-c', 'command -v xz')
  raise error unless status.success?
  xz = xz.strip
  foreign = tmp + '/hey-lang-foreign-probe/bin'
  FileUtils.mkdir_p(foreign)
  File.write(foreign + '/xz', "#!/usr/bin/env ruby\nFile.open(ENV.fetch('SEED_COMPRESSOR_MARKER'),'a') { |f| f.puts ARGV.inspect }\nexec #{xz.dump}, *ARGV\n")
  File.chmod(0755, foreign + '/xz')
  sources=%w[first second third].map do |name|
    source=tmp+'/'+name+'.jyt'; File.write(source,"program\n  says 1\nend\n")
    physical=tmp+'/'+name+'.physical'
    File.write(physical,JSON.generate('metadata'=>{'target_abi'=>{'family'=>'c-portable'},'unit_kind'=>'application','source_identity'=>{'path'=>source,'sha256'=>Digest::SHA256.file(source).hexdigest},'source_graph_identity'=>'fixture-graph'}))
    [name,source,physical]
  end
  seed=tmp+'/old-seed'; FileUtils.mkdir_p(seed)
  File.write(seed+'/manifest.json',JSON.generate('units'=>sources.map{|name,source,_|{'name'=>name,'source'=>source,'source_sha256'=>'stale','source_graph_identity'=>'fixture-graph'}}))
  hey_boot = File.join(root, 'build/jyt-bootstrap')
  abort "missing #{hey_boot}; run ./bootstrap first" unless File.executable?(hey_boot)
  cases={
    'update-physical'=>[hey_boot,'update-seed','--out',tmp+'/physical-seed','--pipeline',pipeline,*sources.map{|name,_,p|name+'='+p}],
    'update-source'=>[hey_boot,'update-seed','--out',tmp+'/source-seed','--pipeline',pipeline,'--lower',tmp+'/source-work',*sources.map{|name,s,_|name+'='+s}],
    'bootstrap-source'=>[hey_boot,'stage1-seed','--seed',seed,'--out',tmp+'/bootstrap-seed','--pipeline',pipeline,'--work',tmp+'/bootstrap-work',*sources.map{|name,s,_|name+'='+s}]
  }
  reference_artifacts = nil
  cases.each do |label,args|
    activity=tmp+'/'+label+'.json'
    marker=tmp+'/'+label+'-foreign-xz.log'
    env={'PATH'=>foreign+':'+bin+':'+ENV.fetch('PATH'),'SEED_ACTIVITY'=>activity,'SEED_COMPRESSOR_MARKER'=>marker}
    stdout,stderr,status=Open3.capture3(env,*args,chdir:root)
    raise label+': fixture did not execute real orchestration: '+stderr unless status.success?
    raise label+': compression used a foreign executable hidden from provenance' if File.exist?(marker)
    j=JSON.parse(File.read(activity))
    raise 'worker did not finish' unless j['active'].empty?
    out=args[args.index('--out')+1]
    names=JSON.parse(File.read(out+'/manifest.json')).fetch('units').map{|u|u.fetch('name')}
raise 'unit order changed' unless names==%w[first second third]
# Every route packs the same C. The manifest names what each unit's C was encoded from: the physical MIR file
# on the file route, the ordered MIR the one process decoded on the two joined routes, and nothing else differs.
manifest=JSON.parse(File.read(out+'/manifest.json'))
raise label+': manifest format version' unless manifest['version']==3
encoded_from=label=='update-physical' ? 'physical_sha256' : 'ordered_mir_sha256'
other=(%w[physical_sha256 ordered_mir_sha256]-[encoded_from]).first
manifest.fetch('units').each do |unit|
  raise label+': unit does not record '+encoded_from unless unit[encoded_from].to_s.match?(/\A[0-9a-f]{64}\z/)
  raise label+': unit records '+other if unit.key?(other)
  unit.delete(encoded_from)
end
artifacts=(Dir.children(out)-['manifest.json']).sort.to_h { |name| [name,Digest::SHA256.file(out+'/'+name).hexdigest] }
artifacts['manifest.json without the IR digest']=Digest::SHA256.hexdigest(JSON.generate(manifest))
raise 'seed bytes differ between entry routes' if reference_artifacts && artifacts!=reference_artifacts
reference_artifacts ||= artifacts
if label!='update-physical'
  left=Dir.children(tmp+'/'+(label=='update-source' ? 'source-work' : 'bootstrap-work'))
  raise label+': the joined route left a temporary IR file: '+left.inspect if left.any? { |name| name.end_with?('.mir', '.admitted.json') }
end
    puts "#{label}: peak concurrent compiler-boundary operations=#{j['peak']}, expected=1; order=#{names.join(',')}"
    failures << label unless j['peak']==1
  end
  # A seed is a function of its inputs. Two compilers clang built from the same seed C differ in bytes (the
  # Mach-O LC_UUID and signature), so the manifest names the seed the producing compiler was built from, read from
  # that compiler's constructor receipt, and never the digest of the binary. Two such producers write one seed.
  twins=%w[twin-a twin-b].map do |name|
    twin=bin+'/'+name
    File.write(twin,fixture+"# #{name}\n"); File.chmod(0755,twin)
    File.write(twin+'.build-cache.json',JSON.generate('schema'=>'hey-native-build-inputs-v1','builder'=>'seed','seed_sha256sums_sha256'=>'5'*64))
    out=tmp+'/'+name+'-seed'
    env={'PATH'=>bin+':'+ENV.fetch('PATH'),'SEED_ACTIVITY'=>tmp+'/'+name+'.json'}
    _,stderr,status=Open3.capture3(env,hey_boot,'update-seed','--out',out,'--pipeline',twin,'--lower',tmp+'/'+name+'-work',*sources.map{|unit,s,_|unit+'='+s},chdir:root)
    raise name+': '+stderr unless status.success?
    out
  end
  differing,_=Open3.capture2e('diff','-r',*twins)
  failures << 'two producers built from one seed wrote different seeds: '+differing.lines.first(4).join.strip unless differing.empty?
  producer=JSON.parse(File.read(twins[0]+'/manifest.json')).fetch('toolchain')
  failures << 'the manifest does not name the seed its producer was built from' unless producer['producer']=={'builder'=>'seed','seed_sha256sums_sha256'=>'5'*64}
  failures << 'the manifest records the digest of the producing binary' if producer.key?('pipeline_sha256')
  # A producer whose receipt names another seed writes another manifest, and one with no receipt is refused.
  File.write(bin+'/twin-b.build-cache.json',JSON.generate('schema'=>'hey-native-build-inputs-v1','builder'=>'seed','seed_sha256sums_sha256'=>'6'*64))
  env={'PATH'=>bin+':'+ENV.fetch('PATH'),'SEED_ACTIVITY'=>tmp+'/other.json'}
  _,stderr,status=Open3.capture3(env,hey_boot,'update-seed','--out',tmp+'/other-seed','--pipeline',bin+'/twin-b','--lower',tmp+'/other-work',*sources.map{|unit,s,_|unit+'='+s},chdir:root)
  raise 'other: '+stderr unless status.success?
  failures << 'a producer built from another seed wrote the same manifest' if File.read(tmp+'/other-seed/manifest.json')==File.read(twins[0]+'/manifest.json')
  File.delete(bin+'/twin-b.build-cache.json')
  _,stderr,status=Open3.capture3(env,hey_boot,'update-seed','--out',tmp+'/bare-seed','--pipeline',bin+'/twin-b','--lower',tmp+'/bare-work',*sources.map{|unit,s,_|unit+'='+s},chdir:root)
  failures << 'a producer with no constructor receipt wrote a seed' if status.success? or !stderr.include?('constructor receipt')
end
abort 'seed scheduling RED: '+failures.join(', ') unless failures.empty?
puts 'seed single-unit scheduling PASS: three real entry routes'
