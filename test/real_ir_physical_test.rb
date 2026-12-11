# Native execution of physical selection with independent SSA/ABI assertions.
require 'json'
require 'open3'
require 'digest'
require 'fileutils'
require 'tmpdir'
require_relative 'support/real_ir_graph_fixture'

ROOT = File.expand_path('..', __dir__)
DEFAULT_PHYSICAL_PIPELINES = [
  File.join(ROOT, 'build', 'hey-selfc-pipeline'),
  File.join(ROOT, 'build', 'hey-selfc-pipeline-product'),
  File.join(ROOT, 'build', 'hey-selfc-pipeline-stage2'),
  File.join(ROOT, 'build', 'evidence-out', 'pipeline')
].freeze

explicit_driver = ENV['PHYSICAL_PIPELINE']
driver = if explicit_driver && !explicit_driver.empty?
           File.expand_path(explicit_driver)
         else
           found = DEFAULT_PHYSICAL_PIPELINES.find { |cand| File.executable?(cand) }
           raise "real_ir_physical_test: no executable pipeline found (set PHYSICAL_PIPELINE or build #{DEFAULT_PHYSICAL_PIPELINES.first})" unless found
           found
         end
raise "real_ir_physical_test: pipeline is not executable: #{driver}" unless File.executable?(driver)

explicit_out = ENV['OUT']
auto_out = explicit_out.nil? || explicit_out.empty?
out = if auto_out
        tmp_base = [ENV['TMPDIR'], '/tmp', File.join(ROOT, 'build', 'tmp')].compact.find do |cand|
          !cand.empty? && (FileUtils.mkdir_p(cand) || true) && File.writable?(cand)
        rescue SystemCallError
          false
        end || Dir.tmpdir
        File.join(tmp_base, "hey-real-ir-physical-test-#{Process.pid}")
      else
        File.expand_path(explicit_out)
      end
if auto_out
  FileUtils.rm_rf(out)
else
  raise 'fresh output directory required' if File.exist?(out)
end
FileUtils.mkdir_p(out)
at_exit { FileUtils.rm_rf(out) } if auto_out
require_relative "support/real_ir_physical_checks"

mir_envelope = begin
  probe_hey = File.join(out, 'envelope_probe.hey')
  probe_adm = File.join(out, 'envelope_probe.adm.json')
  probe_hir = File.join(out, 'envelope_probe.hir.json')
  File.write(probe_hey, "program\n  says 0\nend\n")
  _, e1, s1 = Open3.capture3(driver, 'resolve-source', probe_hey, probe_adm)
  raise "envelope resolve-source failed: #{e1}" unless s1.success?
  _, e2, s2 = Open3.capture3(driver, 'emit-hir', probe_adm, probe_hir)
  raise "envelope emit-hir failed: #{e2}" unless s2.success?
  hdr = JSON.parse(File.read(probe_hir))
  { format: 'hey-mir-artifact', version: 1, producer: hdr.fetch('producer'), source_identity: hdr.fetch('source_identity') }.freeze
end

cases=[]
add=lambda do |name,graphs,error:nil,targets:nil,&check|
  links=targets || graphs.map{|g|{target:g.fn[:target],signature:nil,symbol:"hey_fn_u#{g.fn[:target][:unit]}_f#{g.fn[:target][:id]}"}}
  cases<<{name:name,module:mir_envelope.merge(scopes:Graph.module_scopes(graphs),functions:graphs.map(&:fn),targets:links,entry:nil),error:error,check:check}
end
g=Graph.new;a=g.int(2);b=g.int(3);c=g.binary('multiply',a,b);g.ret(c)
add.call('native_arithmetic',[g]){|m|fn=m['functions'][0];need(operations(fn).any?{|op|op['attributes']['physical']['pop_id']==mir_pop_id('i64_multiply')},'bounded multiply selects actual native operation');need(operations(fn).none?{|op|mir_effective_runtime(op['attributes']['physical'])},'native arithmetic needs no runtime boxes')}
g=Graph.new;a=g.int((1<<63)-1);one=g.int(1);overflow_big=g.binary('add',a,one);overflow_result=g.binary('subtract',overflow_big,one);g.ret(overflow_result)
add.call('intermediate_overflow',[g]){|m|fn=m['functions'][0];need(runtime_ops(fn,'hey_llvm_i64_add_mi').length==1,'overflow must select promotion');need(runtime_ops(fn,'hey_llvm_mi_sub').length==1,'subtraction from managed Int stays exact');need(runtime_ops(fn,'hey_llvm_mi_to_i64').length==1,'bounded final result explicitly extracted');need(fn['values'][overflow_big]['representation']==mir_rep_id('managed_int') && fn['values'][overflow_result]['representation']==mir_rep_id('i64'),'representations remain per value')}
g=Graph.new;a=g.int(1<<200);g.ret(a)
add.call('huge_constant',[g]){|m|op=runtime_ops(m['functions'][0],'hey_llvm_int_literal_range_value').fetch(0);need(op['attributes']['physical']['literal']['digits']==(1<<200).to_s,'large constant uses exact counted constructor')}
g=Graph.new;p=g.parameter('Int');parameter_one=g.int(1);r=g.binary('add',p,parameter_one);g.ret(r)
add.call('general_int_parameter',[g]){|m|fn=m['functions'][0];need(fn['signature']['parameters'][0]['representation']==mir_rep_id('managed_int'),'general Int parameter has no machine-range proof');need(fn['values'][parameter_one]['representation']==mir_rep_id('i64'),'parameter does not force constant to managed');need(runtime_ops(fn,'hey_llvm_i64_to_mi').length==1,'exact operation receives explicit scalar conversion')}
g=Graph.new(0,'Bool');value=g.parameter('Value');nil_value=g.op(0,'constant','Nil',[],value:nil);equal=g.binary('equal',value,nil_value,0,'Bool');g.ret(equal)
add.call('dynamic_to_bool',[g]){|m|fn=m['functions'][0];need(fn['signature']['parameters'][0]['representation']==mir_rep_id('dynamic') && fn['signature']['result']['representation']==mir_rep_id('bool'),'mixed function ABI');need(runtime_ops(fn,'hey_llvm_value_equal_i64').length==1,'dynamic equality uses its actual borrowed runtime API')}
g=Graph.new(0,'Bool');zero=g.int(0);truth=g.op(0,'truthy','Bool',[zero]);g.ret(truth)
add.call('zero_truthy',[g]){|m|op=operations(m['functions'][0]).find{|item|item['op']==MIR_OP['truthy']};need(op['operands'].empty? && op['attributes']['value']==true,'zero is truthy, not a nonzero comparison')}
g=Graph.new(0,'Float');left=g.op(0,'constant','Float',[],value:'3ff8000000000000');right=g.op(0,'constant','Float',[],value:'4000000000000000');sum=g.binary('add',left,right,0,'Float');g.ret(sum)
add.call('checked_float_arithmetic',[g]){|m|fn=m['functions'][0];need(operations(fn).any?{|op|op['attributes']['physical']['pop_id']==mir_pop_id('f64_add') && op['attributes']['physical']['effects']['may_fail']==true},'Float operation selects unboxed f64_add while preserving finite/error contract');need(operations(fn).none?{|op|mir_effective_runtime(op['attributes']['physical'])},'unboxed Float arithmetic needs no runtime boxes')}
g=Graph.new(0,'Bool');integer=g.int((1<<53)+1);float=g.op(0,'constant','Float',[],value:'4340000000000000');comparison=g.binary('greater',integer,float,0,'Bool');g.ret(comparison)
add.call('mixed_numeric_comparison',[g]){|m|fn=m['functions'][0];need(runtime_ops(fn,'hey_llvm_numeric_greater').length==1,'mixed comparison selects exact numeric API');need(runtime_ops(fn,'hey_llvm_checked_float_f64').empty?,'integer must not first round to Float')}
callee=Graph.new(9,'Value');p=callee.parameter('Value');callee.ret(p)
caller=Graph.new(0,'Value');arg=caller.int(7);call=caller.op(0,'call','Value',[arg],target:callee.fn[:target],signature:nil);caller.ret(call)
add.call('call_argument_adapter',[caller,callee]){|m|need(runtime_ops(m['functions'][0],'hey_llvm_int_value').length==1,'call argument conversion is an actual SSA operation')}
g=Graph.new(0,'Value');cond=g.parameter('Bool');dynamic=g.parameter('Value');branch_scope=g.new_scope;branch_block=g.block(branch_scope);join=g.block;phi=g.phi(join,'Value');scalar=g.int(7,branch_block);g.edge(0,branch_block);g.term(branch_block,'conditional_branch',[cond],[{target:join,arguments:[scalar]},{target:join,arguments:[dynamic]}]);g.ret(phi,join)
expected_branch_scope=JSON.parse(JSON.generate(branch_scope))
add.call('conditional_edge_adapter',[g]) do |m|
  fn=m['functions'][0]
  need(fn['blocks'].length==4,'allocating conditional edge conversion gets its own block')
  need(fn['blocks'][branch_block]['operations'].none?{|op|op['op'] == MIR_OP['convert']},'allocation must not execute on the other edge')
  need(runtime_ops(fn,'hey_llvm_int_value').length==1,'one selected-edge adapter')
  adapter=fn['blocks'][3]
  need(adapter['scope']==expected_branch_scope,'split-edge adapter block must inherit its source block lexical scope')
  missing_scope=Marshal.load(Marshal.dump(m));missing_scope['functions'][0]['blocks'][3].delete('scope')
  rejected_missing=(verify_physical(missing_scope);false) rescue true
  need(rejected_missing,'negative control: missing adapter scope must fail physical verification')
  corrupted_scope=Marshal.load(Marshal.dump(m));corrupted_scope['functions'][0]['blocks'][3]['scope']={'kind_id'=>mir_kind_id('scope_ref'),'unit_id'=>0,'scope_id'=>9999}
  rejected_corrupted=(verify_physical(corrupted_scope);false) rescue true
  need(rejected_corrupted,'negative control: undeclared adapter scope must fail physical verification')
end
g=Graph.new(0,'Value');cond=g.parameter('Bool');both_scope=g.new_scope;both_block=g.block(both_scope);join=g.block;phi=g.phi(join,'Value');left_val=g.int(3,both_block);right_val=g.op(both_block,'constant','Bool',[],value:true);g.edge(0,both_block);g.term(both_block,'conditional_branch',[cond],[{target:join,arguments:[left_val]},{target:join,arguments:[right_val]}]);g.ret(phi,join)
expected_both_scope=JSON.parse(JSON.generate(both_scope))
add.call('both_conditional_edges_adapted',[g]) do |m|
  fn=m['functions'][0]
  need(fn['blocks'].length==5,'both converting conditional edges get isolated adapter blocks')
  need(fn['blocks'][3]['scope']==expected_both_scope && fn['blocks'][4]['scope']==expected_both_scope,'all split-edge adapter blocks preserve source block lexical scope')
end
g=Graph.new(0,'Nil');p=g.parameter('Nil');g.ret(p)
add.call('nil_signature',[g]){|m|signature=m['functions'][0]['signature'];need(signature['parameters'][0]['representation']==mir_rep_id('nil') && signature['result']['representation']==mir_rep_id('nil') && signature['abi']['result']=='i8' && !signature['abi'].key?('arguments'),'Nil unit uses valid trivial ABI, not a void argument')}
g=Graph.new(0,'UnknownSemanticType');v=g.op(0,'constant','UnknownSemanticType',[],value:'00ff');g.ret(v)
add.call('unsupported_type',[g],error:'unsupported physical')
g=Graph.new;v=g.op(0,'call','Int',[],target:{unit:7,id:9},signature:nil);g.ret(v)
add.call('unresolved_call',[g],error:'physical signature')

g=Graph.new;a=g.int(-(1<<63));b=g.int(-1);quotient=g.binary('divide',a,b);g.ret(quotient)
add.call('exact_division_overflow',[g]){|m|fn=m['functions'][0];need(runtime_ops(fn,'hey_llvm_i64_div_mi').length==1,'valid minimum/-1 must select exact promotion, not failing checked i64 division');need(operations(fn).none?{|op|op['attributes']['physical']['opcode']=='i64_divide'},'unproved division must not select raw sdiv')}
g=Graph.new;cond=g.parameter('Bool');left=g.block;right=g.block;return_small=g.int(7,left);large=g.int(1<<80,right);g.branch(0,cond,left,right);g.ret(return_small,left);g.ret(large,right)
add.call('return_adapter',[g]){|m|fn=m['functions'][0];need(fn['signature']['result']['representation']==mir_rep_id('managed_int'),'return ABI covers both return paths');need(runtime_ops(fn,'hey_llvm_i64_to_mi').length==1,'scalar return is explicitly adapted');need(fn['values'][return_small]['representation']==mir_rep_id('i64'),'scalar producer remains scalar')}
g=Graph.new;condition=g.parameter('Bool');initial=g.int(0);header=g.block;body=g.block;exit_block=g.block;loop_phi=g.phi(header);step=g.int(1,body);next_value=g.binary('add',loop_phi,step,body);g.edge(0,header,[initial]);g.branch(header,condition,body,exit_block);g.edge(body,header,[next_value]);g.ret(loop_phi,exit_block)
add.call('loop_adapter',[g]){|m|fn=m['functions'][0];need(fn['values'][loop_phi]['representation']==mir_rep_id('managed_int') && fn['values'][initial]['representation']==mir_rep_id('i64'),'loop widening and entry conversion preserve independent representations');need(fn['blocks'][0]['operations'].any?{|op|op['op'] == MIR_OP['convert']},'loop entry has a real adapter')}
g=Graph.new;unknown=g.parameter('Value');one=g.int(1);checked=g.binary('add',unknown,one,0,'Int');g.ret(checked)
add.call('dynamic_result_check',[g]){|m|fn=m['functions'][0];op=runtime_ops(fn,'hey_llvm_add_value').fetch(0);need(fn['values'][op['result']]['type']==mir_type_id('Value'),'dynamic operation result retains dynamic semantic type until checked');need(runtime_ops(fn,'hey_llvm_checked_mi_value').length==1,'concrete result requires an actual checked operation')}
g=Graph.new;v=g.op(0,'call','Int',[],target:{unit:7,id:9},signature:nil);g.ret(v)
malformed={target:{unit:7,id:9},symbol:'external',signature:{parameters:[],result:{type:mir_type_id('Int'),representation:mir_rep_id('i64'),ownership:mir_own_id('owned')},abi:{convention:'hey_internal',result:'int64_t'},effects:{may_fail:false,allocates:false}}}
add.call('malformed_external_contract',[g],error:'physical signature',targets:[malformed])

g=Graph.new(0,'Nil');returned=g.op(0,'call','Nil',[],target:{unit:7,id:9},signature:nil);g.ret(returned)
external={target:{unit:7,id:9},symbol:'external',signature:{parameters:[],result:{type:mir_type_id('Value'),representation:mir_rep_id('dynamic'),ownership:mir_own_id('owned')},abi:{convention:'hey_internal',result:'HeyValue*'},effects:{may_fail:true,allocates:true}}}
add.call('external_dynamic_nil_check',[g],targets:[external]){|m|fn=m['functions'][0];need(runtime_ops(fn,'hey_llvm_checked_nil_value').length==1,'dynamic Nil refinement preserves owned checked helper result');need(operations(fn).any?{|op|op['attributes']['physical']['pop_id']==mir_pop_id('checked_nil_unit')},'checked Nil explicitly converts to trivial unit')}
g=Graph.new;returned=g.op(0,'call','Int',[],target:{unit:7,id:9},signature:nil);g.ret(returned)
add.call('external_dynamic_int_check',[g],targets:[external]){|m|fn=m['functions'][0];call=operations(fn).find{|op|op['op'] == MIR_OP['call']};need(fn['values'][call['result']]['type']==mir_type_id('Value'),'external dynamic call result not prematurely Int');need(runtime_ops(fn,'hey_llvm_checked_mi_value').length==1,'declared Int result is checked')}
g=Graph.new(0,'Value');edge_argument=g.parameter('Value');join=g.block;first=g.phi(join,'Value');second=g.phi(join,'Value');g.edge(0,join,[edge_argument,edge_argument]);g.ret(first,join)
add.call('duplicate_managed_edge_arguments',[g]){|m|edge=m['functions'][0]['blocks'][0]['terminator']['edges'][0];need(edge['arguments']==[edge_argument,edge_argument] && edge['ownership']==[mir_own_id('transfer'),mir_own_id('transfer')],'one managed value used twice on an edge needs two distinct transfer obligations')}

float_callee=Graph.new(9,'Float');p=float_callee.parameter('Float');float_callee.ret(p)
scalar_caller=Graph.new(0,'Float');arg=scalar_caller.int(7);result_call=scalar_caller.op(0,'call','Float',[arg],target:float_callee.fn[:target],signature:nil);scalar_caller.ret(result_call)
add.call('scalar_int_to_float_contract',[scalar_caller,float_callee]){|m|fn=m['functions'][0];converted=operations(fn).find{|op|op['op'] == MIR_OP['convert'] && op.dig('attributes','physical','pop_id')==mir_pop_id('i64_to_f64')};need(!converted.nil?,'scalar Int lowers directly to infallible i64_to_f64 convert');need(fn['values'][converted['result']]['type']==mir_type_id('Float'),'numeric boundary conversion changes semantic type explicitly');need(fn['values'][converted['result']]['range']=={'empty'=>false,'min'=>nil,'max'=>nil},'Float coercion cannot retain an exact integer interval after rounding');need(converted.dig('attributes','physical','effects','may_fail')==false && converted.dig('attributes','physical','effects','allocates')==false,'direct i64_to_f64 convert is infallible and zero-allocation');need(fn['values'][converted['operands'][0]]['range']=={'empty'=>false,'min'=>7,'max'=>7},'Float coercion must preserve its source Int interval')}
managed_caller=Graph.new(0,'Float');arg=managed_caller.parameter('Int');result_call=managed_caller.op(0,'call','Float',[arg],target:float_callee.fn[:target],signature:nil);managed_caller.ret(result_call)
add.call('managed_int_to_float_contract',[managed_caller,float_callee]){|m|fn=m['functions'][0];converted=runtime_ops(fn,'hey_llvm_mi_to_f64').fetch(0);need(converted['attributes']['physical']['effects']['may_fail']==true,'large Int Float coercion preserves range failure');need(runtime_ops(fn,'hey_llvm_checked_int_i64').empty? && runtime_ops(fn,'hey_llvm_mi_to_i64').empty?,'arbitrary Int must not first narrow through machine integer')}

g=Graph.new;arg=g.parameter('Value');one=g.int(1);bounded_result=g.binary('modulo',arg,one,0,'Int');g.ret(bounded_result)
add.call('dynamic_bounded_int_refinement',[g]){|m|fn=m['functions'][0];need(runtime_ops(fn,'hey_llvm_checked_mi_value').length==1 && runtime_ops(fn,'hey_llvm_mi_to_i64').length==1,'dynamic result needs semantic Int check before range-proven native extraction');need(fn['values'][bounded_result]['representation']==mir_rep_id('i64'),'bounded Int result gets native representation')}

rows=cases.map do |c|
  input=out+'/'+c[:name]+'.mir.json';output=out+'/'+c[:name]+'.physical.json'
  File.write(input,JSON.generate(c[:module]))
  _,stderr,status=Open3.capture3(driver,'plan-mir',input,output)
  File.write(out+'/'+c[:name]+'.stderr',stderr)
  row={name:c[:name],exit:status.exitstatus,passed:false}
  begin
    if c[:error]
      need(!status.success? && stderr.include?(c[:error]) && !File.exist?(output),'unsupported case must stop explicitly')
    else
      need(status.success?,stderr)
      physical=JSON.parse(File.read(output));verify_physical(physical);c.fetch(:check).call(physical)
    end
    row[:passed]=true
  rescue => error
    row[:failure]=error.message
  end
  puts JSON.generate(row);row
end
File.write(out+'/results.json',JSON.pretty_generate(binary_sha256:Digest::SHA256.file(driver).hexdigest,scope:'Native Hey physical selection/conversions; no ownership/LLVM execution qualification',cases:rows)+"\n")
exit(rows.all?{|row|row[:passed]} ? 0 : 1)
