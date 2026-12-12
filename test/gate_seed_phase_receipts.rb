#!/usr/bin/env ruby
# Exercise the real bootstrap orchestration with a tiny process fixture. This
# proves retained diagnostics/metrics, not the fixture's compiler correctness.
require 'tmpdir';require 'fileutils';require 'open3';require 'json';require 'digest';require 'rbconfig';require 'timeout'
root=File.expand_path('..',__dir__)
Dir.mktmpdir('seed-phase-receipt-') do |tmp|
  pipeline=tmp+'/pipeline';source=tmp+'/source.jyt'
  File.write(source,"program\n  says 1\nend\n")
  File.write(pipeline,<<~'FIXTURE')
    #!/usr/bin/env ruby
    $stdout.sync=true;$stderr.sync=true
    phase,*args=ARGV
    puts 'stdout '+phase
    5.times{|n|warn "diagnostic #{phase} #{n}"}
    sleep Float(ENV.fetch('SEED_TEST_DELAY','0'))
    exit 37 if ENV['SEED_TEST_FAIL']==phase
    Process.kill('TERM',Process.pid) if ENV['SEED_TEST_TERM']==phase
    case phase
    when 'resolve-source';File.write(args[1],'{}')
    when 'compile-c-admitted';File.write(args[1],"/* hey-mir-c: unit_kind=application */\nint unit;\n")
    else;abort 'unexpected fixture phase'
    end
  FIXTURE
  File.chmod(0755,pipeline)
  hey_boot=root+'/build/jyt-bootstrap'
  abort "missing #{hey_boot}; run ./bootstrap first" unless File.executable?(hey_boot)
  run=lambda do |label,env={}|
    work=tmp+'/'+label;FileUtils.mkdir_p(work)
    argv=[hey_boot,'lower-unit',pipeline,work,'unit',source]
    stdout,stderr,status=Open3.capture3(env,*argv,chdir:root,rlimit_core:0)
    [work,status,stdout,stderr]
  end
  phases={'resolve'=>'resolve-source','encode'=>'compile-c-admitted'}
  work,status,stdout,stderr=run.call('success')
  raise 'fixture did not exercise lowering: '+stderr unless status.success?
  phases.each do |phase,command|
    prefix=work+'/unit.'+phase
    raise 'missing retained phase stdout: '+phase unless File.file?(prefix+'.stdout.log')
    raise 'stdout was truncated' unless File.read(prefix+'.stdout.log')=="stdout #{command}\n"
    raw=File.read(prefix+'.stderr.log')
    raise 'full stderr diagnostics were discarded' unless raw.include?("diagnostic #{command} 4")
    if RUBY_PLATFORM.include?('darwin')
      raise 'raw resource timing missing' unless raw.include?('maximum resident set size') && raw.include?('instructions retired')
    else
      raise 'raw GNU resource timing missing' unless raw.include?('Maximum resident set size (kbytes):')
    end
    receipt=JSON.parse(File.read(prefix+'.receipt.json'))
    raise 'phase did not record successful execution' unless receipt['exit']==0 && receipt['state']=='passed' && receipt['elapsed_seconds']>0
    raise 'phase CPU metrics missing' unless receipt['user_seconds'].is_a?(Numeric) && receipt['system_seconds'].is_a?(Numeric)
    raise 'phase RSS metrics missing' unless receipt['max_rss_bytes'].to_i>0
    unless RUBY_PLATFORM.include?('darwin')
      raw_kib = raw[/Maximum resident set size \(kbytes\):\s*(\d+)/, 1].to_i
      raise 'GNU RSS was not converted from KiB to bytes' unless receipt['max_rss_bytes'] == raw_kib * 1024
      raise 'GNU time cannot supply instructions' unless receipt['instructions'].nil?
      raise 'wrong GNU CPU time' unless receipt['user_seconds'] == raw[/User time \(seconds\):\s*([\d.]+)/, 1].to_f
    end
    raise 'wrong producer identity' unless receipt['pipeline_sha256']==Digest::SHA256.file(pipeline).hexdigest
    raise 'wrong source identity' unless receipt['source_sha256']==Digest::SHA256.file(source).hexdigest
  end
  raise 'success removed the encoded result' unless File.file?(work+'/unit.c') && File.file?(work+'/unit.c.facts.json')
  raise 'the joined route left a physical MIR file' if File.exist?(work+'/unit.mir')
  raise 'temporary admitted snapshot was not cleaned up' if File.exist?(work+'/unit.admitted.json')
  work,status,_,stderr=run.call('failed',{'SEED_TEST_FAIL'=>'resolve-source'})
  raise 'failed phase became success' if status.success?
  receipt=JSON.parse(File.read(work+'/unit.resolve.receipt.json'))
  raise 'original failure code lost' unless receipt['exit']==37 && receipt['state']=='failed'
  raise 'failure diagnostics truncated' unless File.read(work+'/unit.resolve.stderr.log').include?('diagnostic resolve-source 4')
  raise 'failure stdout discarded' unless File.read(work+'/unit.resolve.stdout.log').include?('stdout resolve-source')
  raise 'later phase ran after a failure' if File.exist?(work+'/unit.encode.receipt.json')
  work,status,_,_=run.call('signal',{'SEED_TEST_TERM'=>'resolve-source'})
  raise 'signal became success' if status.success?
  receipt=JSON.parse(File.read(work+'/unit.resolve.receipt.json'))
  raise 'signaled command not recorded as failed' unless receipt['state']=='failed' && receipt['exit']!=0
  raise 'pre-signal stdout lost' unless File.read(work+'/unit.resolve.stdout.log').include?('stdout resolve-source')
  # Output must be visible while the phase is alive, not just after capture3 returns.
  work=tmp+'/live';FileUtils.mkdir_p(work)
  argv=[hey_boot,'lower-unit',pipeline,work,'unit',source]
  Open3.popen3({'SEED_TEST_DELAY'=>'0.5'},*argv,chdir:root,rlimit_core:0) do |input,out,err,wait|
    input.close
    Timeout.timeout(4) { sleep 0.01 until File.file?(work+'/unit.resolve.stdout.log') && File.read(work+'/unit.resolve.stdout.log').include?('stdout resolve-source') }
    raise 'stdout only published after the process ended' unless wait.alive?
    stdout=out.read;stderr=err.read
    raise 'live-output fixture failed: '+stderr unless wait.value.success?
  end
end
puts 'seed phase receipts PASS: success, full failure diagnostics, signal and live output; raw CPU/RSS/timing retained'
