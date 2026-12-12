# WP23 orchestration only. Grammar/IR classification stays with canonical owners.
require 'digest'
require 'fileutils'
require 'json'
require 'open3'
require 'shellwords'
require_relative 'native_runtime_objects'

module StageEquivalence
  OWNERS = {'syntax'=>'JytSyntaxTree', 'resolution'=>'JytNames/JytProgramResolution', 'hir'=>'JytHir', 'mir'=>'JytMir', 'llvm'=>'JytLlvm', 'native'=>'runtime/native backend', 'cache'=>'harness identity'}.freeze
  class Failure < StandardError
    attr_reader :stage, :owner
    def initialize(stage, message)
      @stage, @owner = stage, OWNERS.fetch(stage)
      super(message)
    end
    def to_h = {stage: stage, owner: owner, error: message}
  end
  def self.sha(path) = Digest::SHA256.file(path).hexdigest
  def self.key(value) = Digest::SHA256.hexdigest(JSON.generate(value))
  # Comparison only, after each complete module was checked against its own
  # original admission. Never publish this view as IR or normalize identities.
  def self.comparison_only_records(records)
    unless records.is_a?(Hash) && records['metadata'].is_a?(Hash) && records['items'].is_a?(Array)
      raise KeyError,'comparison requires a complete validated record module'
    end
    project=lambda do |value|
      case value
      when Hash
        value.to_h do |key,child|
          if value['kind']=='literal' && key=='value'
            [key,Marshal.load(Marshal.dump(child))]
          elsif key=='origin' && value['kind'].is_a?(String) && child.is_a?(Hash)
            origin=Marshal.load(Marshal.dump(child));origin.delete('node_id')
            if origin['span'].is_a?(Hash)
              %w[line column end_line end_column].each { |position| origin['span'].delete(position) }
            end
            [key,origin]
          else
            [key,project.call(child)]
          end
        end
      when Array then value.map { |child| project.call(child) }
      else value
      end
    end
    copy=project.call(records)
    copy.fetch('metadata').delete('source_identity')
    copy.fetch('metadata').delete('source_graph_identity')
    copy['annotation_state'].delete('source_identity') if copy['annotation_state'].is_a?(Hash)
    copy
  end
  def self.record_metrics(records)
    kinds=Hash.new(0); boxed=0
    visit=lambda do |body|
      body.each do |row|
        kinds[row.fetch('kind')]+=1
        boxed+=1 if %w[temp local].include?(row['kind']) && row['representation']=='boxed'
        %w[body then_body else_body condition_body].each { |key| visit.call(row[key]) if row[key].is_a?(Array) }
      end
    end
    records.fetch('items').each { |item| visit.call(item.fetch('body',[])) }
    {'statement_rows'=>kinds.values.sum,'statement_kinds'=>kinds.sort.to_h,'boxed_binding_sites'=>boxed,
     'box_allocation_metric'=>'native JYT_ALLOC_STATS boxes_made'}
  end
  def self.require_equal(stage, expected, actual, label)
    raise Failure.new(stage, "#{label} differs") unless expected == actual
  end
  def self.golden_path(root:, unit:, stage:, profile_path:, profile_sha256:)
    goldens=unit.fetch('goldens')
    if stage=='hir'
      path=goldens.fetch('hir')
    else
      raise Failure.new('cache','original target profile changed') unless sha(profile_path)==profile_sha256
      selected=goldens.fetch('profiles',{}).fetch(profile_sha256,nil)
      raise Failure.new(stage,'missing reviewed '+stage+' golden for exact target profile '+profile_sha256) unless selected.is_a?(Hash)
      held=File.expand_path(selected.fetch('profile'),root)
      unless held.start_with?(root+'/') && File.file?(held) && sha(held)==profile_sha256 && File.binread(held)==File.binread(profile_path)
        raise Failure.new(stage,'golden target profile does not match original constructor bytes')
      end
      path=selected.fetch(stage)
    end
    full=File.expand_path(path,root)
    raise Failure.new(stage,'golden path is outside fixture repository') unless full.start_with?(root+'/')
    full
  rescue KeyError=>error
    raise Failure.new(stage,'incomplete reviewed golden selection: '+error.message)
  end
  def self.within_budget(left, right, budget = 0.05)
    return true if left == right
    return false if left <= 0 || right <= 0
    (left - right).abs.to_f / [left, right].min <= budget
  end
  def self.native_instructions(text, platform)
    if platform == 'darwin'
      match = text.match(/^\s*(\d+)\s+instructions retired\s*$/)
    else
      match = text.match(/^\s*([\d,]+)\s+instructions(?::u)?\s*(?:#.*)?$/)
    end
    raise Failure.new('native', 'dynamic retired instruction counter unavailable') unless match
    Integer(match[1].delete(','))
  end
  def self.allocation_stats(text)
    rows = text.lines.filter_map { |line| JSON.parse(line.delete_prefix('JYT_ALLOC_STATS ')) if line.start_with?('JYT_ALLOC_STATS ') }
    raise Failure.new('native', 'missing unique JYT_ALLOC_STATS receipt') unless rows.length == 1
    stats = rows.fetch(0)
    raise Failure.new('native', "boxes_live=#{stats['boxes_live'].inspect}") unless stats.fetch('boxes_live') == 0
    raise Failure.new('native', 'box credits do not balance') unless stats.fetch('boxes_made') == stats.fetch('boxes_retired')
    stats
  rescue JSON::ParserError, KeyError => error
    raise Failure.new('native', "malformed allocation receipt: #{error.message}")
  end

  class Cache
    def initialize(path)
      @path = path
      FileUtils.mkdir_p(@path)
    end
    def fetch(key)
      path = @path + '/' + key + '/receipt.json'
      return nil unless File.file?(path)
      receipt = JSON.parse(File.read(path))
      return nil unless receipt['key'] == key && receipt['complete'] == true
      artifacts = receipt.fetch('artifacts')
      return nil unless artifacts.all? { |name, sha| File.file?(File.dirname(path) + '/' + name) && StageEquivalence.sha(File.dirname(path) + '/' + name) == sha }
      receipt.merge('cache_hit'=>true, 'directory'=>File.dirname(path))
    rescue JSON::ParserError, KeyError
      nil
    end
    def directory(key) = @path + '/' + key
    def publish(key, value)
      directory = directory(key)
      artifacts = Dir[directory + '/*'].select { |path| File.file?(path) && File.basename(path) != 'receipt.json' }.sort.to_h { |path| [File.basename(path), StageEquivalence.sha(path)] }
      receipt = value.merge('key'=>key, 'complete'=>true, 'artifacts'=>artifacts)
      File.write(directory + '/receipt.json.tmp', JSON.pretty_generate(receipt))
      File.rename(directory + '/receipt.json.tmp', directory + '/receipt.json')
      receipt.merge('cache_hit'=>false, 'directory'=>directory)
    end
  end

  # Producer-success receipts are independent of oracle qualification. A strict
  # golden failure never causes a second compilation of unchanged inputs.
  class PhaseCache
    def initialize(directory)
      @directory = directory
      FileUtils.mkdir_p(directory)
    end
    def execute(label, identity, inputs, outputs)
      key = StageEquivalence.key({'identity'=>identity,'inputs'=>inputs.to_h { |path| [path,StageEquivalence.sha(path)] }})
      path = @directory+'/'+label+'.json'
      previous = JSON.parse(File.read(path)) if File.file?(path)
      if previous.is_a?(Hash) && previous['outputs'].is_a?(Hash) && previous['key'] == key && previous['outputs'].keys.sort == outputs.sort && previous['outputs'].all? { |file,sha| File.file?(file) && StageEquivalence.sha(file) == sha }
        return previous.merge('cache_hit'=>true)
      end
      # Never preserve a success receipt across a failed producer attempt.
      FileUtils.rm_f(path)
      outputs.each { |file| FileUtils.rm_f(file) }
      value = yield
      missing = outputs.reject { |file| File.file?(file) }
      raise Failure.new('cache','producer did not publish required outputs: '+missing.join(', ')) unless missing.empty?
      receipt = {'key'=>key,'outputs'=>outputs.to_h { |file| [file,StageEquivalence.sha(file)] },'value'=>value}
      File.write(path+'.tmp',JSON.pretty_generate(receipt))
      File.rename(path+'.tmp',path)
      receipt.merge('cache_hit'=>false)
    rescue JSON::ParserError
      FileUtils.rm_f(path)
      retry
    end
  end

  class Harness
    attr_reader :identity, :target_profile_sha256
    def initialize(root:, out:, tools:, producer_receipt:, platform: RUBY_PLATFORM.include?('darwin') ? 'darwin' : 'linux', samples: 3)
      @root, @out, @tools, @platform, @samples = root, out, tools, platform, samples
      @phase_receipts = {}
      @slot_runner = ENV['SLOT_RUNNER']
      raise Failure.new('cache','missing explicit shared slot runner') if @slot_runner && !File.executable?(@slot_runner)
      FileUtils.mkdir_p(out)
      @env = ENV.keys.grep(/^(HEY_|HTGZ_)/).to_h { |key| [key,nil] }.merge('HEY_SELFC_SEED_COMPILER'=>tools.fetch('heyc'), 'JYT_ROOT'=>root, 'JYT_STDLIB_PATH'=>root+'/stdlib', 'JYT_CACHE_HOME'=>out+'/runtime-cache/'+File.basename(root), 'JYT_COMPILER_BUILD_DIR'=>out+'/cc/'+File.basename(root))
      @tools.each { |name,path| raise Failure.new('cache', "missing explicit #{name} component: #{path}") unless File.executable?(path) }
      raise Failure.new('cache','missing producer build receipt: '+producer_receipt) unless File.file?(producer_receipt)
      build = JSON.parse(File.read(producer_receipt))
      source_banks = build.key?('compiler_producer_sources') ? [build.fetch('compiler_producer_sources'),build.fetch('probe_sources'),build.fetch('llvm_sources',{})] : [build.fetch('sources')]
      source_banks.each do |bank|
        bank.each do |path,sha|
          raise Failure.new('cache','producer source changed after build: '+path) unless File.file?(root+'/'+path) && StageEquivalence.sha(root+'/'+path) == sha
        end
      end
      @tools.each do |name,path|
        next if name == 'perf'
        declared = build.fetch('tools').fetch(name)
        raise Failure.new('cache','component differs from producer build receipt: '+name) unless File.expand_path(declared.fetch('path')) == path && declared.fetch('sha256') == StageEquivalence.sha(path)
      end
      # Conservative closed fixture domain: includes path inventory as well as all
      # source bytes, so added/removed lookup candidates invalidate a success.
      # Loader-admitted parse edges remain trusted; unit hashes do not authenticate
      # arbitrary edits to the parse-artifact edge bank.
      paths = Dir.chdir(root) { Dir['stdlib/**/*','compiler/**/*','runtime/**/*','tools/**/*','bin/**/*','libexec/**/*','test/fixtures/compiler/stage_equivalence/**/*.jyt'].select { |path| File.file?(path) && !path.match?(/\.expected\.|\/expected\.out$/) }.sort }
      toolchain_stdout,toolchain_stderr,toolchain_status = Open3.capture3(@env,*[@tools.fetch('heyc'),'toolchain'],chdir:root)
      raise Failure.new('cache','cannot identify native toolchain') unless toolchain_status.success?
      # The native driver is selected by the same PATH the public heyc route sees.
      # Toolchain/SDK text and driver bytes are conservative invalidation inputs.
      clang_path = ENV.fetch('PATH','').split(File::PATH_SEPARATOR).map { |dir| File.join(dir,'clang') }.find { |path| File.executable?(path) }
      raise Failure.new('cache','missing selected native clang driver') unless clang_path
      @clang=File.realpath(clang_path)
      profile_stdout,profile_stderr,profile_status=Open3.capture3(@env,@tools.fetch('heyc'),'toolchain','--target-profile','--compiler',@clang,chdir:root)
      raise Failure.new('cache','target constructor refused: '+profile_stderr) unless profile_status.success?
      @profile=JSON.parse(profile_stdout);@target_path=out+'/target.json';File.write(@target_path,profile_stdout)
      @target_profile_sha256=StageEquivalence.sha(@target_path)
      @target_flags=['--target-profile',@target_path];@native_mutex=Mutex.new
      toolchain = {'stdout'=>toolchain_stdout,'stderr'=>toolchain_stderr,'clang_realpath'=>File.realpath(clang_path),'clang_sha256'=>StageEquivalence.sha(File.realpath(clang_path)), 'environment'=>ENV.select { |key,_| key.match?(/\A(?:PATH|SDKROOT|DEVELOPER_DIR|MACOSX_DEPLOYMENT_TARGET|CC|CFLAGS|LDFLAGS|LIBRARY_PATH|CPATH)\z/) }}
      @identity = {'format'=>3, 'target_profile'=>@profile, 'target_profile_sha256'=>@target_profile_sha256, 'build_receipt_sha256'=>StageEquivalence.sha(producer_receipt), 'build_scope'=>build.fetch('scope'), 'scope'=>'WP23 closed repository fixture domain; loader edges trusted', 'root'=>root, 'sources'=>paths.to_h { |path| [path,StageEquivalence.sha(root+'/'+path)] }, 'native_toolchain'=>toolchain, 'tools'=>@tools.sort.to_h { |name,path| [name,{'path'=>path,'sha256'=>StageEquivalence.sha(path)}] }, 'flags'=>{'pipeline'=>['emit-hir','lower-mir','annotate-mir','emit-llvm'], 'link'=>[@clang,'--target='+@profile.fetch('triple'),'-Werror=override-module','-O2'], 'environment'=>@env, 'native_metric'=>'dynamic retired whole-process instructions', 'platform'=>platform, 'samples'=>samples}}
      File.write(out+'/producer-identity.json',JSON.pretty_generate(identity))
      @cache = Cache.new(out+'/units/'+File.basename(root))
    end
    def run(stage, label, args, directory, extra = {}, expected: 0)
      command = @slot_runner ? [@slot_runner,'wp23-'+label,*args] : args
      local_env = @env.merge('JYT_CACHE_HOME'=>directory+'/runtime-cache/'+File.basename(@root),'JYT_COMPILER_BUILD_DIR'=>directory+'/cc/'+File.basename(@root))
      stdout,stderr,status = Open3.capture3(local_env.merge(extra), *command, chdir:@root)
      File.write(directory+'/'+label+'.stdout',stdout)
      File.write(directory+'/'+label+'.stderr',stderr)
      raise Failure.new(stage, "#{label} exit #{status.exitstatus}, expected#{expected}: #{(stdout+stderr)[-1500..] || stdout+stderr}") unless status.exitstatus == expected
      [stdout,stderr]
    end
    def produce(stage,label,args,directory,inputs,outputs)
      cache = PhaseCache.new(directory+'/phases')
      receipt = cache.execute(label,{'producer'=>identity,'command'=>args},inputs,outputs) do
        run(stage,label,args,directory)
      end
      @phase_receipts.fetch(directory)[label] = receipt.slice('key','cache_hit','outputs')
      receipt.fetch('value')
    end
    def probe(stage, input, stem, directory, label = stage+'-probe')
      stdout, = run(stage,label,[@tools.fetch('probe'),stage,input,stem],directory)
      JSON.parse(stdout)
    rescue JSON::ParserError => error
      raise Failure.new(stage, "malformed canonical owner receipt: #{error.message}")
    end
    # JSON below is transport inspection only, after the canonical owner accepted it.
    # Preserve every field, including original identities and provenance. Never
    # normalize identities or rewrite operations to force equivalence.
    def inspect_records(stage,input,stem,directory)
      run(stage,stage+'-validate-'+File.basename(stem),[@tools.fetch('pipeline'),'validate-'+stage,input],directory)
      records=JSON.parse(File.read(input),max_nesting:false)
      File.binwrite(stem+'.'+stage+'.canonical',File.binread(input))
      StageEquivalence.record_metrics(records)
    rescue JSON::ParserError,KeyError=>error
      raise Failure.new(stage,'validated record inspection failed: '+error.message)
    end
    def native_objects
      @native_mutex.synchronize do
        unless @native_objects
          run_native=lambda { |label,argv| run('native',label,argv,@out).first }
          @native_objects=NativeRuntimeObjects.build(root:@root,out:@out+'/runtime',run:run_native,compiler:@clang,profile:@profile)
          @native_libs=Shellwords.split(run_native.call('native-tls-libs',[@root+'/bin/subcmds/jayotee-openssl-flags','libs']))+Shellwords.split(run_native.call('native-link-libs',['sh',@root+'/tools/native_link_libs.sh']))
        end
        @native_objects
      end
    end
    def original_provenance_controls(source, ordered, resolution, directory)
      FileUtils.mkdir_p(directory)
      original=JSON.parse(File.read(ordered),max_nesting:false)
      outcomes=[]
      %w[path stale-digest missing-identity graph].each do |mutation|
        changed=Marshal.load(Marshal.dump(original))
        case mutation
        when 'path' then changed['metadata']['source_identity']['path']=source+'.wrong'
        when 'stale-digest' then changed['metadata']['source_identity']['sha256']='0'*64
        when 'missing-identity' then changed['metadata'].delete('source_identity')
        when 'graph' then changed['metadata']['source_graph_identity']='0'*64
        end
        if changed['annotation_state'].is_a?(Hash) && changed['annotation_state'].key?('source_identity')
          if changed['metadata'].key?('source_identity')
            changed['annotation_state']['source_identity']=Marshal.load(Marshal.dump(changed['metadata']['source_identity']))
          else
            changed['annotation_state'].delete('source_identity')
          end
        end
        StageEquivalence.require_equal('mir',StageEquivalence.comparison_only_records(original),StageEquivalence.comparison_only_records(changed),'provenance-only comparison control')
        input=directory+'/'+mutation+'.ordered';output=directory+'/'+mutation+'.physical'
        File.write(input,JSON.generate(changed,max_nesting:false));File.write(output,'original provenance sentinel')
        argv=[@tools.fetch('pipeline'),'annotate-mir',source,input,output,resolution,*@target_flags]
        _,stderr=run('mir',mutation+'-original-context',argv,directory,expected:70)
        if mutation!='missing-identity' && !stderr.include?('MIR source identity contradicts admitted resolution')
          raise Failure.new('mir','provenance control did not reach original identity check: '+mutation)
        end
        raise Failure.new('mir','refused provenance replaced complete output') unless File.read(output)=='original provenance sentinel'
        outcomes<<{'mutation'=>mutation,'argv'=>argv,'exit'=>70,'comparison_equal'=>true,'sentinel_preserved'=>true}
      end
      File.write(directory+'/receipt.json',JSON.pretty_generate({'source'=>source,'source_sha256'=>StageEquivalence.sha(source),'ordered'=>ordered,'ordered_sha256'=>StageEquivalence.sha(ordered),'admission'=>resolution+'.admitted.json','admission_sha256'=>StageEquivalence.sha(resolution+'.admitted.json'),'outcomes'=>outcomes}))
      outcomes
    end
    def golden(stage, actual, path)
      raise Failure.new(stage, "missing reviewed #{stage} golden: #{path}") unless File.file?(path)
      if %w[hir mir].include?(stage)
        expected,current=[path,actual].map { |file| StageEquivalence.comparison_only_records(JSON.parse(File.read(file),max_nesting:false)) }
        StageEquivalence.require_equal(stage,expected,current,stage+' typed golden')
      else
        StageEquivalence.require_equal(stage,File.binread(path),File.binread(actual),stage+' golden')
      end
    rescue JSON::ParserError,KeyError=>error
      raise Failure.new(stage,'reviewed typed record golden required: '+error.message)
    end
    def compile(unit)
      source = @root+'/'+unit.fetch('source')
      raise Failure.new('cache','source outside closed fixture domain') unless source.start_with?(@root+'/test/fixtures/compiler/stage_equivalence/')
      key = StageEquivalence.key({'producer'=>identity,'source'=>source})
      directory = @cache.directory(key)
      FileUtils.mkdir_p(directory)
      File.open(directory+'/lock','w') do |lock|
        lock.flock(File::LOCK_EX)
        # Re-run verifiers/oracles/native counters; only authenticated successful
        # producer phases may be reused. Failed resolution is never cached.
        @phase_receipts ||= {}
        @phase_receipts[directory] = {}
        stem = directory+'/unit'
        result = {'unit'=>unit.fetch('name'), 'source'=>source, 'source_sha256'=>StageEquivalence.sha(source), 'metrics'=>{}, 'failures'=>[]}
        begin
          result['metrics']['syntax'] = probe('syntax',source,stem,directory)
          produce('hir','hir',[@tools.fetch('pipeline'),'emit-hir',source,stem+'.hir'],directory,[source],[stem+'.hir',stem+'.hir.resolution',stem+'.hir.resolution.admitted.json'])
          admitted = JSON.parse(File.read(stem+'.hir.resolution.admitted.json'),max_nesting:false)
          dependencies = admitted.fetch('snapshot').fetch('parse_artifact').fetch('units')
          dependencies.each do |dependency|
            path = File.expand_path(dependency.fetch('locator'),@root)
            relative = path.delete_prefix(@root+'/')
            raise Failure.new('cache','admitted dependency outside hashed closure: '+path) unless identity['sources'][relative] == dependency.fetch('digest') && StageEquivalence.sha(path) == dependency.fetch('digest')
          end
          result['dependencies'] = dependencies.map { |dependency| dependency.slice('key','locator','digest') }
          result['metrics']['hir'] = inspect_records('hir',stem+'.hir',stem,directory)
          begin;golden('hir',stem+'.hir.canonical',StageEquivalence.golden_path(root:@root,unit:unit,stage:'hir',profile_path:@target_path,profile_sha256:@target_profile_sha256));rescue Failure=>error;result['failures']<<error.to_h;end
          produce('mir','mir',[@tools.fetch('pipeline'),'lower-mir',stem+'.hir',stem+'.ordered',*@target_flags],directory,[stem+'.hir',@target_path],[stem+'.ordered'])
          result['metrics']['mir_raw'] = inspect_records('mir',stem+'.ordered',stem+'.raw',directory)
          result['metrics']['original_provenance_controls'] = original_provenance_controls(source,stem+'.ordered',stem+'.hir.resolution',directory+'/provenance-controls')
          produce('mir','physical',[@tools.fetch('pipeline'),'annotate-mir',source,stem+'.ordered',stem+'.physical',stem+'.hir.resolution',*@target_flags],directory,[source,stem+'.ordered',stem+'.hir.resolution',stem+'.hir.resolution.admitted.json',@target_path],[stem+'.physical'])
          result['metrics']['mir'] = inspect_records('mir',stem+'.physical',stem,directory)
          begin;golden('mir',stem+'.mir.canonical',StageEquivalence.golden_path(root:@root,unit:unit,stage:'mir',profile_path:@target_path,profile_sha256:@target_profile_sha256));rescue Failure=>error;result['failures']<<error.to_h;end
          produce('llvm','llvm',[@tools.fetch('pipeline'),'emit-llvm',stem+'.physical',stem+'.ll',*@target_flags],directory,[stem+'.physical',@target_path],[stem+'.ll'])
          result['metrics']['llvm_verifier'] = probe('llvm',stem+'.ll',stem,directory)
          count, = run('llvm','llvm-instructions',[@tools.fetch('llvm_count'),stem+'.ll',stem+'.canonical.ll'],directory)
          result['metrics']['llvm'] = JSON.parse(count)
          # Golden LLVM IR is canonicalized by LLVM itself, never an instruction
          # regexp or the raw emitter being treated as an independent oracle.
          begin;golden('llvm',stem+'.canonical.ll',StageEquivalence.golden_path(root:@root,unit:unit,stage:'llvm',profile_path:@target_path,profile_sha256:@target_profile_sha256));rescue Failure=>error;result['failures']<<error.to_h;end
          objects = native_objects
          produce('native','link',[@clang,'--target='+@profile.fetch('triple'),'-Werror=override-module','-O2',stem+'.ll',*objects,'-pthread',*@native_libs,'-o',stem+'.bin'],directory,[stem+'.ll',@target_path,*objects],[stem+'.bin'])
          stdout,stderr = run('native','native-allocation',[stem+'.bin'],directory,{'JYT_ALLOC_STATS'=>'1'})
          StageEquivalence.require_equal('native',File.binread(@root+'/'+unit.fetch('output')),stdout,'native output')
          result['metrics']['allocation'] = StageEquivalence.allocation_stats(stderr)
          instructions = []
          @samples.times do |sample|
            command = if @platform == 'darwin'
              ['/usr/bin/time','-l',stem+'.bin']
            else
              [@tools.fetch('perf'),'stat','--no-big-num','-e','instructions','--',stem+'.bin']
            end
            stdout,stderr = run('native','native-instructions-'+sample.to_s,command,directory)
            StageEquivalence.require_equal('native',File.binread(@root+'/'+unit.fetch('output')),stdout,'measured native output')
            instructions << StageEquivalence.native_instructions(stderr,@platform)
          end
          result['metrics']['native'] = {'metric'=>'dynamic retired whole-process instructions','samples'=>instructions,'median'=>instructions.sort.fetch(instructions.length/2)}
        rescue Failure => error
          result['failures'] << error.to_h
        rescue KeyError, JSON::ParserError, Errno::ENOENT => error
          result['failures'] << Failure.new('cache',error.message).to_h
        end
        unless identity.fetch('sources').all? { |path,sha| File.file?(@root+'/'+path) && StageEquivalence.sha(@root+'/'+path)==sha }
          result['failures'] << Failure.new('cache','source domain changed during frozen producer run').to_h
        end
        if StageEquivalence.sha(@target_path)!=@target_profile_sha256
          result['failures'] << Failure.new('cache','original target profile changed during qualification').to_h
        end
        result['phases'] = @phase_receipts.fetch(directory)
        result['first_failure'] = result['failures'].first
        result['qualification'] = result['failures'].empty? ? 'passed' : 'failed; later receipts diagnostic only'
        File.write(directory+'/diagnostic-receipt.json',JSON.pretty_generate(result))
        result.merge('cache_hit'=>result['phases'].length == 5 && result['phases'].values.all? { |phase| phase['cache_hit'] },'directory'=>directory)
      end
    end
    def compare(group, left, right)
      coverage_failure = left['first_failure'] || right['first_failure']
      observed = [left,right].to_h do |row|
        metrics=row.fetch('metrics')
        [row.fetch('unit'), {'statement_rows'=>metrics.slice('mir_raw','mir_annotated','mir').transform_values { |value| value['statement_rows'] },'static_llvm_instructions'=>metrics.dig('llvm','instructions'),'native_retired'=>metrics['native'],'native_boxes'=>metrics['allocation']}]
      end

      # Keep every required comparison active even when provenance or missing
      # reviewed goldens already establish an earlier boundary.
      checks=[['mir',lambda do
        a,b=[left,right].map { |row| JSON.parse(File.read(row.fetch('directory')+'/unit.mir.canonical'),max_nesting:false) }
        StageEquivalence.require_equal('mir',StageEquivalence.comparison_only_records(a),StageEquivalence.comparison_only_records(b),'typed MIR operation fields')
      end]]
      %w[statement_rows statement_kinds boxed_binding_sites].each do |field|
        checks<<['mir',lambda { StageEquivalence.require_equal('mir',left.fetch('metrics').fetch('mir').fetch(field),right.fetch('metrics').fetch('mir').fetch(field),field) }]
      end
      checks<<['native',lambda { StageEquivalence.require_equal('native',left.fetch('metrics').fetch('allocation').fetch('boxes_made'),right.fetch('metrics').fetch('allocation').fetch('boxes_made'),'native box allocations') }]
      checks<<['native',lambda do
        a,b=[left,right].map { |row| row.fetch('metrics').fetch('native').fetch('median') }
        raise Failure.new('native',"retired instruction budget exceeded: #{a} versus #{b}") unless StageEquivalence.within_budget(a,b)
      end]
      failures=[]
      checks.each do |stage,check|
        begin
          check.call
        rescue Errno::ENOENT,KeyError,JSON::ParserError=>error
          failures<<Failure.new(stage,'pair prerequisite unavailable: '+error.message).to_h
        rescue Failure=>error
          failures<<error.to_h
        end
      end
      result={'group'=>group,'observed'=>observed,'first_failure'=>coverage_failure || failures.first,'observed_pair_boundary'=>failures.first,'comparison_failures'=>failures,'comparisons_checked'=>checks.length,'qualification'=>(coverage_failure || !failures.empty?) ? 'incomplete oracle/equivalence coverage' : 'passed'}
      a,b=[left,right].map { |row| row.dig('metrics','native','median') }
      result['dynamic_instruction_ratio']=[a,b].max.to_f/[a,b].min if a.is_a?(Numeric)&&b.is_a?(Numeric)&&a>0&&b>0
      result
    end
  end
end
