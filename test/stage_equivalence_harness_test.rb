#!/usr/bin/env ruby
require 'minitest/autorun'
require 'tmpdir'
require_relative 'support/stage_equivalence'
class StageEquivalenceHarnessTest < Minitest::Test
  def test_extra_mir_statement_is_a_real_first_boundary
    row={'kind'=>'temp','binding'=>'b1','representation'=>'i64','value'=>{'kind'=>'literal','value'=>1}}
    error = assert_raises(StageEquivalence::Failure) { StageEquivalence.require_equal('mir', [row], [row,row.merge('binding'=>'b2')], 'equivalent MIR') }
    assert_equal 'mir',error.stage
    assert_equal 'JytMir',error.owner
  end
  def test_output_and_counter_fail_closed
    assert_raises(StageEquivalence::Failure) { StageEquivalence.require_equal('native',"11\n22\n","11\n11\n",'output') }
    assert_equal 12000,StageEquivalence.native_instructions(" 12000 instructions retired\n",'darwin')
    assert_equal 12000,StageEquivalence.native_instructions(" 12,000 instructions # count\n",'linux')
    assert_raises(StageEquivalence::Failure) { StageEquivalence.native_instructions('not supported','linux') }
    assert_raises(StageEquivalence::Failure) { StageEquivalence.native_instructions('12000 LLVM IR instructions','darwin') }
    assert StageEquivalence.within_budget(100,105)
    refute StageEquivalence.within_budget(100,106)
  end
  def test_boxes_live_and_missing_stats_fail
    assert_equal 0,StageEquivalence.allocation_stats("JYT_ALLOC_STATS {\"boxes_live\":0,\"boxes_made\":4,\"boxes_retired\":4}\n")['boxes_live']
    assert_raises(StageEquivalence::Failure) { StageEquivalence.allocation_stats("JYT_ALLOC_STATS {\"boxes_live\":0,\"boxes_made\":4,\"boxes_retired\":3}\n") }
    assert_raises(StageEquivalence::Failure) { StageEquivalence.allocation_stats("JYT_ALLOC_STATS {\"boxes_live\":1}\n") }
    assert_raises(StageEquivalence::Failure) { StageEquivalence.allocation_stats('') }
  end
  def test_record_inspection_keeps_semantics_identity_provenance_and_nested_statements
    row={'kind'=>'temp','binding'=>'b9','representation'=>'boxed','value'=>{'kind'=>'literal','value'=>'b9'},'origin'=>{'unit_id'=>3,'node_id'=>42}}
    records={'metadata'=>{'source'=>'original'},'items'=>[{'kind'=>'entry','body'=>[{'kind'=>'if','then_body'=>[row],'else_body'=>[]}]}]}
    before=Marshal.load(Marshal.dump(records))
    metrics=StageEquivalence.record_metrics(records)
    assert_equal 2,metrics['statement_rows']
    assert_equal({'if'=>1,'temp'=>1},metrics['statement_kinds'])
    assert_equal 1,metrics['boxed_binding_sites']
    assert_equal before,records
    changed=Marshal.load(Marshal.dump(records));changed['items'][0]['body'][0]['then_body'][0]['origin']['node_id']=43
    assert_equal StageEquivalence.comparison_only_records(records),StageEquivalence.comparison_only_records(changed)
    changed['items'][0]['body'][0]['then_body'][0]['origin']['unit_id']=4
    refute_equal StageEquivalence.comparison_only_records(records),StageEquivalence.comparison_only_records(changed)
  end
  def test_cost_checks_run_even_when_original_identity_already_differs
    Dir.mktmpdir('stage-comparison') do |root|
      [1,2].each { |n| FileUtils.mkdir_p(root+'/'+n.to_s);File.write(root+'/'+n.to_s+'/unit.mir.canonical',JSON.generate({'metadata'=>{},'items'=>[],'binding_identity'=>n})) }
      metrics={'mir'=>{'statement_rows'=>1,'statement_kinds'=>{'ret'=>1},'boxed_binding_sites'=>0},'allocation'=>{'boxes_made'=>1},'native'=>{'median'=>100}}
      left={'unit'=>'left','directory'=>root+'/1','metrics'=>metrics}
      right={'unit'=>'right','directory'=>root+'/2','metrics'=>Marshal.load(Marshal.dump(metrics))}
      right['metrics']['native']['median']=200
      result=StageEquivalence::Harness.allocate.compare('test',left,right)
      assert_equal 6,result['comparisons_checked']
      assert_equal %w[mir native],result['comparison_failures'].map { |x| x[:stage] }
      assert_match 'retired instruction budget exceeded',result['comparison_failures'].last[:error]
      right['metrics'].delete('mir')
      result=StageEquivalence::Harness.allocate.compare('missing',left,right)
      assert_equal 6,result['comparisons_checked']
      assert result['comparison_failures'].any? { |x| x[:error].include?('prerequisite unavailable') }
      File.write(root+'/2/unit.mir.canonical','{incomplete')
      result=StageEquivalence::Harness.allocate.compare('partial',left,right)
      assert_equal 6,result['comparisons_checked']
      assert result['comparison_failures'].first[:error].include?('prerequisite unavailable')
    end
  end
  def test_comparison_only_excludes_scoped_provenance_never_semantic_identity
    original={'metadata'=>{'source_identity'=>{'path'=>'a','sha256'=>'a'},'source_graph_identity'=>'a','target_abi'=>{'pointer_bits'=>64}},'annotation_state'=>{'source_identity'=>{'path'=>'a'}},'items'=>[{'kind'=>'temp','binding'=>'b1','ownership'=>'owned','target'=>{'kind'=>'definition','unit_id'=>0,'node_id'=>3},'value'=>{'kind'=>'literal','value'=>{'origin'=>{'node_id'=>5,'span'=>{'line'=>6}}}},'origin'=>{'unit_id'=>0,'node_id'=>10,'span'=>{'file_id'=>0,'line'=>1,'column'=>2,'end_line'=>1,'end_column'=>3}}}]}
    projected=StageEquivalence.comparison_only_records(original)
    changed=Marshal.load(Marshal.dump(original));changed['metadata']['source_identity']={'path'=>'b','sha256'=>'b'};changed['metadata']['source_graph_identity']='b';changed['annotation_state'].delete('source_identity');changed['items'][0]['origin']['node_id']=20;changed['items'][0]['origin']['span']['line']=22
    assert_equal projected,StageEquivalence.comparison_only_records(changed)
    %w[binding target abi owner literal-payload unit-reference].each do |mutation|
      changed=Marshal.load(Marshal.dump(original))
      case mutation
      when 'binding' then changed['items'][0]['binding']='b2'
      when 'target' then changed['items'][0]['target']['node_id']=4
      when 'abi' then changed['metadata']['target_abi']['pointer_bits']=32
      when 'owner' then changed['items'][0]['ownership']='borrowed'
      when 'literal-payload' then changed['items'][0]['value']['value']['origin']['node_id']=6
      when 'unit-reference' then changed['items'][0]['origin']['span']['file_id']=1
      end
      refute_equal projected,StageEquivalence.comparison_only_records(changed),mutation
    end
    assert_equal 10,original['items'][0]['origin']['node_id']
  end
  def test_typed_goldens_preserve_files_and_refuse_semantic_or_old_text_changes
    Dir.mktmpdir('typed-golden') do |root|
      expected=root+'/expected';actual=root+'/actual'
      File.write(expected,JSON.generate({'metadata'=>{'source_identity'=>{'path'=>'old'}},'items'=>[{'kind'=>'ret','value'=>1}]}))
      File.write(actual,JSON.generate({'metadata'=>{'source_identity'=>{'path'=>'current'}},'items'=>[{'kind'=>'ret','value'=>1}]}))
      before=[File.binread(expected),File.binread(actual)]
      harness=StageEquivalence::Harness.allocate
      harness.golden('mir',actual,expected)
      assert_equal before,[File.binread(expected),File.binread(actual)]
      File.write(actual,JSON.generate({'metadata'=>{},'items'=>[{'kind'=>'ret','value'=>2}]}))
      assert_raises(StageEquivalence::Failure) { harness.golden('mir',actual,expected) }
      File.write(expected,"hey-mir 0.1\n")
      error=assert_raises(StageEquivalence::Failure) { harness.golden('mir',actual,expected) }
      assert_match 'reviewed typed record golden required',error.message
    end
  end
  def test_reviewed_physical_records_keep_binding_target_abi_owner_and_unit_identity
    root=File.expand_path('..',__dir__)
    manifest=JSON.parse(File.read(root+'/test/fixtures/compiler/stage_equivalence/manifest.json'))
    unit=manifest.fetch('groups').find { |group| group.fetch('name')=='interpolation_concat' }.fetch('units').first
    unit.fetch('goldens').fetch('profiles').each_value do |profile|
      path=root+'/'+profile.fetch('mir');raw=File.binread(path)
      original=JSON.parse(raw,max_nesting:false)
      %w[binding target abi ownership unit-reference].each do |mutation|
        changed=Marshal.load(Marshal.dump(original))
        item=changed.fetch('items').find { |row| row['kind']=='function' && !row.fetch('parameters').empty? }
        refute_nil item,'reviewed fixture must exercise formal identity'
        case mutation
        when 'binding' then item.fetch('parameters')[0]['binding']='b999999'
        when 'target' then item.fetch('target')['function_id']+=1
        when 'abi' then item.fetch('machine_signature').fetch('result')['type']={'kind'=>'integer','bits'=>8}
        when 'ownership' then item.fetch('body').find { |row| row['ownership']=='owned' }['ownership']='borrowed'
        when 'unit-reference' then item.fetch('origin')['unit_id']+=1
        end
        refute_equal StageEquivalence.comparison_only_records(original),StageEquivalence.comparison_only_records(changed),mutation
      end
      assert_equal raw,File.binread(path)
    end
    refute_empty unit.fetch('goldens').fetch('profiles'),'reviewed physical causal fixture is required'
  end
  def test_machine_goldens_require_exact_original_profile_and_never_global_fallback
    Dir.mktmpdir('profile-goldens') do |root|
      profile=root+'/original.json';held=root+'/reviewed.json'
      File.write(profile,JSON.generate({'family'=>'aarch64','triple'=>'reviewed-target','data_layout'=>'reviewed-layout'}));FileUtils.cp(profile,held)
      sha=StageEquivalence.sha(profile)
      unit={'goldens'=>{'hir'=>'shared.hir','mir'=>'wrong-global.mir','llvm'=>'wrong-global.ll','profiles'=>{sha=>{'profile'=>'reviewed.json','mir'=>'profile.mir','llvm'=>'profile.ll'}}}}
      select=->(stage) { StageEquivalence.golden_path(root:root,unit:unit,stage:stage,profile_path:profile,profile_sha256:sha) }
      assert_equal root+'/shared.hir',select.call('hir')
      assert_equal root+'/profile.mir',select.call('mir')
      assert_equal root+'/profile.ll',select.call('llvm')
      unit['goldens']['profiles']={}
      assert_raises(StageEquivalence::Failure) { select.call('mir') }
      unit['goldens']['profiles'][sha]={'profile'=>'reviewed.json','mir'=>'profile.mir','llvm'=>'profile.ll'}
      File.write(held,'different original profile')
      assert_raises(StageEquivalence::Failure) { select.call('llvm') }
      FileUtils.cp(profile,held);File.write(profile,'changed live constructor')
      assert_raises(StageEquivalence::Failure) { select.call('mir') }
      other=root+'/unreviewed.json';File.write(other,JSON.generate({'family'=>'x86_64','triple'=>'unreviewed-linux','data_layout'=>'different-layout'}))
      error=assert_raises(StageEquivalence::Failure) { StageEquivalence.golden_path(root:root,unit:unit,stage:'mir',profile_path:other,profile_sha256:StageEquivalence.sha(other)) }
      assert_match 'missing reviewed mir golden for exact target profile',error.message
    end
  end
  def test_success_cache_authenticates_every_artifact_and_key
    Dir.mktmpdir('stage-equivalence-cache') do |root|
      cache=StageEquivalence::Cache.new(root)
      key=StageEquivalence.key({'source'=>'one','producer'=>'one','abi'=>'one','flags'=>[],'lookup_inventory'=>['existing']})
      FileUtils.mkdir_p(cache.directory(key));File.write(cache.directory(key)+'/unit.mir','verified MIR')
      cache.publish(key,{'qualification'=>'passed'})
      assert cache.fetch(key)['cache_hit']
      File.write(cache.directory(key)+'/unit.mir','unverified MIR')
      assert_nil cache.fetch(key)
      File.write(cache.directory(key)+'/unit.mir','verified MIR');File.unlink(cache.directory(key)+'/unit.mir')
      assert_nil cache.fetch(key)
      %w[source producer abi flags lookup_inventory].each do |field|
        changed={'source'=>'one','producer'=>'one','abi'=>'one','flags'=>[],'lookup_inventory'=>['existing']}.merge(field=>'changed')
        refute_equal key,StageEquivalence.key(changed),field
      end
      assert_nil cache.fetch(StageEquivalence.key('other'))
    end
  end
  def test_phase_cache_reuses_producers_but_invalidates_inputs_outputs_and_authority
    Dir.mktmpdir('stage-phase-cache') do |root|
      input=root+'/source';output=root+'/mir';File.write(input,'source')
      cache=StageEquivalence::PhaseCache.new(root+'/phases');calls=0
      producer=lambda { calls+=1;File.write(output,'MIR');['admitted-tree',''] }
      authority={'producer'=>'one','abi'=>'one','flags'=>[],'lookup_inventory'=>['existing']}
      first=cache.execute('mir',authority,[input],[output],&producer)
      refute first['cache_hit'];assert_equal 1,calls
      # Oracle coverage deliberately is not a producer input. Recheck it every run.
      2.times do
        assert_raises(StageEquivalence::Failure) { StageEquivalence.require_equal('mir','reviewed','MIR','golden') }
        assert cache.execute('mir',authority,[input],[output],&producer)['cache_hit']
      end
      assert_equal 1,calls
      File.write(output,'corrupt')
      refute cache.execute('mir',authority,[input],[output],&producer)['cache_hit']
      File.unlink(output)
      refute cache.execute('mir',authority,[input],[output],&producer)['cache_hit']
      File.write(input,'changed source')
      refute cache.execute('mir',authority,[input],[output],&producer)['cache_hit']
      %w[producer abi flags lookup_inventory].each do |field|
        refute cache.execute('mir',authority.merge(field=>'changed'),[input],[output],&producer)['cache_hit']
      end
      assert_equal 8,calls
      File.write(root+'/phases/mir.json','[]')
      refute cache.execute('mir',authority,[input],[output],&producer)['cache_hit']
      File.write(root+'/phases/mir.json','{broken')
      refute cache.execute('mir',authority,[input],[output],&producer)['cache_hit']
    end
  end
  def test_failed_producer_never_leaves_reusable_success
    Dir.mktmpdir('stage-failure-cache') do |root|
      source=root+'/source';output=root+'/out';File.write(source,'one')
      cache=StageEquivalence::PhaseCache.new(root+'/phases')
      cache.execute('resolve','producer',[source],[output]) { File.write(output,'success');'ok' }
      File.write(source,'two')
      assert_raises(StageEquivalence::Failure) do
        cache.execute('resolve','producer',[source],[output]) { raise StageEquivalence::Failure.new('resolution','failed lookup') }
      end
      refute File.exist?(root+'/phases/resolve.json')
      calls=0
      refute cache.execute('resolve','producer',[source],[output]) { calls+=1;File.write(output,'fresh');'ok' }['cache_hit']
      assert_equal 1,calls
    end
  end
  def test_zero_exit_without_output_cannot_reuse_stale_artifact
    Dir.mktmpdir('stage-stale-output') do |root|
      input=root+'/source';output=root+'/out';File.write(input,'one');File.write(output,'old')
      cache=StageEquivalence::PhaseCache.new(root+'/phases')
      assert_raises(StageEquivalence::Failure) { cache.execute('mir','new producer',[input],[output]) { 'zero without output' } }
      refute File.exist?(root+'/phases/mir.json')
    end
  end
  def test_build_receipt_source_and_binary_changes_are_rejected_before_work
    Dir.mktmpdir('stage-producer-guard') do |root|
      FileUtils.mkdir_p(root+'/stdlib');File.write(root+'/stdlib/source.jyt','source')
      binary=File.realpath('/usr/bin/true')
      tools=%w[heyc resolver pipeline probe llvm_count].to_h { |name| [name,binary] }
      receipt={'scope'=>'test guard only','sources'=>{'stdlib/source.jyt'=>'wrong'},'tools'=>tools.to_h { |name,path| [name,{'path'=>path,'sha256'=>StageEquivalence.sha(path)}] }}
      path=root+'/producer.json';File.write(path,JSON.generate(receipt))
      error=assert_raises(StageEquivalence::Failure) { StageEquivalence::Harness.new(root:root,out:root+'/out',tools:tools,producer_receipt:path) }
      assert_match 'source changed',error.message
      receipt['sources']['stdlib/source.jyt']=StageEquivalence.sha(root+'/stdlib/source.jyt')
      receipt['tools']['pipeline']['sha256']='wrong';File.write(path,JSON.generate(receipt))
      error=assert_raises(StageEquivalence::Failure) { StageEquivalence::Harness.new(root:root,out:root+'/out',tools:tools,producer_receipt:path) }
      assert_match 'component differs',error.message
    end
  end

end
