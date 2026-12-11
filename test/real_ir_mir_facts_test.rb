# Native execution of Hey's range/dataflow pass on explicit SSA graphs via plan-mir facts.
require 'json'
require 'digest'
require 'fileutils'
require 'open3'
require 'timeout'
require_relative 'support/real_ir_graph_fixture'

ROOT = File.expand_path('..', __dir__)
DRIVER = File.expand_path(ENV.fetch('FACTS_PIPELINE', NativeHeyDriver.pipeline))
auto_out = !ENV.key?('OUT') || ENV['OUT'].to_s.empty?
OUT = if auto_out
        dir = File.join(ROOT, 'build', 'evidence-out', "mir-facts-#{Process.pid}")
        FileUtils.rm_rf(dir)
        dir
      else
        dir = File.expand_path(ENV.fetch('OUT'))
        raise 'fresh output directory required' if File.exist?(dir)
        dir
      end
FileUtils.mkdir_p(OUT)
at_exit { FileUtils.rm_rf(OUT) } if auto_out

def need(ok, message); raise message unless ok; end
def interval(a, b = a); { 'empty' => false, 'min' => a, 'max' => b }; end
def top; interval(nil, nil); end

MIR_ENVELOPE = begin
  probe_hey = File.join(OUT, 'envelope_probe.hey')
  probe_hir = File.join(OUT, 'envelope_probe.hir.json')
  File.write(probe_hey, "program\n  says 0\nend\n")
  _, e1, s1 = Open3.capture3(NativeHeyDriver.clean_env(OUT, DRIVER), DRIVER, 'compile-hir', probe_hey, probe_hir, chdir: ROOT)
  raise "envelope compile-hir failed: #{e1}" unless s1.success?
  hdr = JSON.parse(File.read(probe_hir))
  { format: 'hey-mir-artifact', version: 1, producer: hdr.fetch('producer'), source_identity: hdr.fetch('source_identity') }.freeze
end

R_I64  = mir_rep_id('i64')
R_MI   = mir_rep_id('managed_int')
R_BOOL = mir_rep_id('bool')
R_F64  = mir_rep_id('f64')
R_DYN  = mir_rep_id('dynamic')

CASES = {}
def example(name, graphs, &check)
  links = graphs.map { |g| { target: g.fn[:target], signature: nil, symbol: "hey_fn_u#{g.fn[:target][:unit]}_f#{g.fn[:target][:id]}" } }
  mod = MIR_ENVELOPE.merge(scopes: Graph.module_scopes(graphs), functions: graphs.map(&:fn), targets: links, entry: nil)
  CASES[name] = { module: mod, check: check }
end

g=Graph.new;a=g.int(2);b=g.int(3);c=g.binary('multiply',a,b);d=g.binary('add',c,a);g.ret(d)
example('chain',[g]){|f|need(f[0]['ranges']==[interval(2),interval(3),interval(6),interval(8)],'facts must flow through computed operands');need(f[0]['representations']==[R_I64,R_I64,R_I64,R_I64],'bounded arithmetic is scalar')}
max=(1<<63)-1
min=-(1<<63)
g=Graph.new;a=g.int(max);b=g.int(1);c=g.binary('add',a,b);d=g.binary('subtract',c,b);g.ret(d)
example('intermediate_overflow',[g]){|f|need(f[0]['ranges']==[interval(max),interval(1),interval(1<<63),interval(max)],'intermediate overflow must stay exact');need(f[0]['representations']==[R_I64,R_I64,R_MI,R_I64],'one large Int must not box the whole function')}
g=Graph.new;a=g.int(1<<100);b=g.int(1<<100);huge_product=g.binary('multiply',a,b);g.ret(huge_product)
example('huge_exact_integer',[g]){|f|need(f[0]['ranges'][huge_product]==interval(1<<200),'analysis arithmetic must not truncate or use Float');need(f[0]['representations']==[R_MI,R_MI,R_MI],'huge Int values remain managed')}
g=Graph.new;a=g.int(min);negated_minimum=g.op(0,'unary','Int',[a],operator:'negate');g.ret(negated_minimum)
example('negate_minimum',[g]){|f|need(f[0]['ranges'][negated_minimum]==interval(1<<63),'negating minimum Int64 must promote');need(f[0]['representations']==[R_I64,R_MI],'negation overflow cannot wrap')}
g=Graph.new(0,'Bool');a=g.parameter('Value');b=g.op(0,'constant','Float',[],value:'3ff8000000000000');c=g.int(7);d=g.binary('less',a,c,0,'Bool');g.ret(d)
example('mixed_representations',[g]){|f|need(f[0]['representations']==[R_DYN,R_F64,R_I64,R_BOOL],'dynamic input must not box unrelated scalar results')}

g=Graph.new;condition=g.parameter('Bool');join=g.block;left=g.block;right=g.block
acyclic_phi=g.phi(join);one=g.int(1,join);result=g.binary('add',acyclic_phi,one,join)
a=g.int(7,left);b=g.int(9,right);g.branch(0,condition,left,right);g.edge(left,join,[a]);g.edge(right,join,[b]);g.ret(result,join)
example('acyclic_join_reordered',[g]){|f|need(f[0]['ranges'][acyclic_phi]==interval(7,9),'join must include both incoming edges');need(f[0]['ranges'][result]==interval(8,10),'join facts must wake dependent operations');need(f[0]['representations'][result]==R_I64,'acyclic join must not widen')}

def loop_graph(step)
  g=Graph.new;condition=g.parameter('Bool');initial=g.int(0);header=g.block;body=g.block;exit_block=g.block;p=g.phi(header)
  amount=g.int(step,body);next_value=g.binary('add',p,amount,body);g.edge(0,header,[initial]);g.branch(header,condition,body,exit_block);g.edge(body,header,[next_value]);g.ret(p,exit_block)
  [g,p,amount]
end
g,growing_phi,amount=loop_graph(1)
example('growing_loop',[g]){|f|need(f[0]['ranges'][growing_phi]==interval(0,nil),'increasing loop must widen without assuming a trip count');need(f[0]['representations'][growing_phi]==R_MI && f[0]['representations'][amount]==R_I64,'widening is per value')}
g,decreasing_phi,_=loop_graph(-1)
example('decreasing_loop',[g]){|f|need(f[0]['ranges'][decreasing_phi]==interval(nil,0),'decreasing loop must preserve the finite upper bound')}
g,stable_phi,_=loop_graph(0)
example('stable_loop',[g]){|f|need(f[0]['ranges'][stable_phi]==interval(0),'unchanged loop facts must not widen merely because a cycle exists');need(f[0]['representations'][stable_phi]==R_I64,'stable integer loop stays scalar')}

callee=Graph.new(8);x=callee.int(2);y=callee.int(3);z=callee.binary('multiply',x,y);callee.ret(z)
caller=Graph.new(2);known_call=caller.op(0,'call','Int',[],target:{unit:0,id:8},signature:nil);one=caller.int(1);answer=caller.binary('add',known_call,one);caller.ret(answer)
example('callee_result',[caller,callee]){|f|need(f[0]['result_range']==interval(7),'callee summary must propagate back to an earlier caller');need(f[0]['representations'][known_call]==R_I64,'known bounded call result is scalar')}
callee=Graph.new(8);p=callee.parameter('Int');one=callee.int(1);r=callee.binary('add',p,one);callee.ret(r)
caller=Graph.new(2);a=caller.int(3);v=caller.op(0,'call','Int',[a],target:{unit:0,id:8},signature:nil);caller.ret(v)
example('no_caller_narrowing',[caller,callee]){|f|need(f[1]['ranges'][p]==top && f[0]['result_range']==top,'one observed caller cannot constrain a general function parameter');need(f[1]['representations']==[R_MI,R_I64,R_MI],'unknown Int does not force its constant operand into a managed carrier')}

g=Graph.new;condition=g.parameter('Bool');base=g.block;recursive=g.block;g.branch(0,condition,base,recursive);one=g.int(1,base);g.ret(one,base)
r=g.op(recursive,'call','Int',[condition],target:{unit:0,id:0},signature:nil);step=g.int(1,recursive);next_value=g.binary('add',r,step,recursive);g.ret(next_value,recursive)
example('recursive_summary',[g]){|f|need(f[0]['result_range']==interval(1,nil),'recursive return summary must widen soundly and terminate')}
g=Graph.new;r=g.op(0,'call','Int',[],target:{unit:0,id:0},signature:nil);g.ret(r)
example('unseeded_recursive_cycle',[g]){|f|need(f[0]['result_range']==top,'uninitialized recursion is not a proof of a constant or machine-sized value');need(f[0]['representations']==[R_MI],'uninitialized must not become zero')}
g=Graph.new;a=g.int(min);b=g.int(-1);r=g.binary('divide',a,b);g.ret(r)
example('unsupported_transfer_is_conservative',[g]){|f|need(f[0]['ranges'][r]==top,'a missing divide transfer must not assert a machine-sized result');need(f[0]['representations'][r]==R_MI,'valid Int division overflow needs exact carrier')}

callee=Graph.new(1_000_000_000);callee.fn[:target][:unit]=1_000_000_000
sparse_value=callee.int(42);callee.ret(sparse_value)
caller=Graph.new(2);sparse_call=caller.op(0,'call','Int',[],target:callee.fn[:target],signature:nil);caller.ret(sparse_call)
example('sparse_target_identities',[caller,callee]){|f|need(f[0]['result_range']==interval(42),'sparse identities must resolve without allocating up to their numeric maximum')}

g=Graph.new;condition=g.parameter('Bool');left=g.block;right=g.block;join=g.block
factor_a=g.phi(join);factor_b=g.phi(join);signed_product=g.binary('multiply',factor_a,factor_b,join)
left_a=g.int(-3,left);left_b=g.int(-4,left);right_a=g.int(2,right);right_b=g.int(5,right)
g.branch(0,condition,left,right);g.edge(left,join,[left_a,left_b]);g.edge(right,join,[right_a,right_b]);g.ret(signed_product,join)
example('signed_interval_product',[g]){|f|need(f[0]['ranges'][signed_product]==interval(-15,12),'signed interval product must bound all endpoint combinations')}

recursive_fn=Graph.new(23);recursive_fn.fn[:target][:unit]=7
unseeded=recursive_fn.op(0,'call','Int',[],target:recursive_fn.fn[:target],signature:nil);recursive_fn.ret(unseeded)
caller=Graph.new(4);unknown=caller.op(0,'call','Int',[],target:recursive_fn.fn[:target],signature:nil);unit_one=caller.int(1);sum=caller.binary('add',unknown,unit_one);caller.ret(sum)
example('unseeded_cycle_caller',[caller,recursive_fn]){|f|need(f[0]['result_range']==top && f[0]['representations']==[R_MI,R_I64,R_MI],'bottom finalization must propagate outside the recursive component')}

first=Graph.new(0);second=Graph.new(42);second.fn[:target][:unit]=9;second_condition=second.parameter('Bool')
condition=first.parameter('Bool');base=first.block;recursive=first.block;first.branch(0,condition,base,recursive)
seed=first.int(1,base);first.ret(seed,base)
mutual_call=first.op(recursive,'call','Int',[condition],target:second.fn[:target],signature:nil);step=first.int(1,recursive);mutual_next=first.binary('add',mutual_call,step,recursive);first.ret(mutual_next,recursive)
back_call=second.op(0,'call','Int',[second_condition],target:first.fn[:target],signature:nil);second.ret(back_call)
example('mutual_recursion_across_units',[second,first]){|f|need(f.all?{|fn|fn['result_range']==interval(1,nil)},'return summaries must widen a mutual recursive SCC across unit identities')}

def run_case(name, c)
  input = "#{OUT}/#{name}.mir.json"
  output = "#{OUT}/#{name}.phys.json"
  File.write(input, JSON.generate(c.fetch(:module)))
  status = nil
  pid = Process.spawn(NativeHeyDriver.clean_env(OUT, DRIVER), DRIVER, 'plan-mir', input, output, out: "#{OUT}/#{name}.stdout", err: "#{OUT}/#{name}.stderr", chdir: ROOT)
  begin
    Timeout.timeout(15) { _, status = Process.wait2(pid) }
  rescue Timeout::Error
    Process.kill('KILL', pid)
    Process.wait(pid)
    raise
  end
  stderr = File.read("#{OUT}/#{name}.stderr")
  row = { name: name, exit: status.exitstatus, passed: false }
  begin
    need(status.success?, stderr)
    facts = JSON.parse(File.read(output)).fetch('facts')
    c.fetch(:check).call(facts.fetch('functions'))
    row[:passed] = true
    row[:visits] = facts.fetch('visits')
  rescue => e
    row[:failure] = e.message
  end
  row
rescue Timeout::Error
  { name: name, passed: false, failure: 'analysis did not converge' }
end

selected = ENV.key?('ONLY') ? CASES.select { |name, _| ENV.fetch('ONLY').split(',').include?(name) } : CASES
results = selected.map { |name, c| row = run_case(name, c); puts JSON.generate(row); row }
File.write("#{OUT}/results.json", JSON.pretty_generate(binary_sha256: Digest::SHA256.file(DRIVER).hexdigest, scope: 'Native Hey SSA range analysis via plan-mir facts', cases: results) + "\n")
exit(results.all? { |r| r[:passed] } ? 0 : 1)
