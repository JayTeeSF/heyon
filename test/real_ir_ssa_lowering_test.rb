# Test the production HIR->MIR boundary; no IR construction in the test.
require 'json'
require 'open3'
require 'digest'
require 'fileutils'
require 'tmpdir'
require_relative 'support/real_ir_graph_fixture'
ROOT = File.expand_path('..', __dir__)
MIR = File.expand_path(ENV.fetch('MIR_PIPELINE', NativeHeyDriver.pipeline))
auto_out = !ENV.key?('OUT') || ENV['OUT'].to_s.empty?
OUT = if auto_out
        Dir.mktmpdir('hey-ssa-lowering-')
      else
        dir = ENV.fetch('OUT')
        raise 'fresh output directory required' if File.exist?(dir)
        FileUtils.mkdir_p(dir)
        dir
      end
at_exit { FileUtils.rm_rf(OUT) } if auto_out
HIR_DIR = if ENV['HIR_DIR'].nil? || ENV['HIR_DIR'].empty?
            hdir = File.join(OUT, 'generated-hir')
            FileUtils.mkdir_p(hdir)
            fnames = %w[
              arithmetic boolean float local_chain local_bool local_snapshot dynamic_parameter
              branch_merge while_sum branch_early_return branch_nested_local_call short_circuit
              dynamic_comparison index_unknown bytes_literal range_value intermediate_overflow
              huge_exact_integer negate_minimum
            ]
            q = Queue.new
            fnames.each { |fn| q << fn }
            4.times { q << nil }
            errs = Queue.new
            Array.new(4) do
              Thread.new do
                while (fname = q.pop)
                  src = File.join(ROOT, 'test/fixtures/compiler/real_ir_correction', "#{fname}.hey")
                  hir = File.join(hdir, "#{fname}.hir.json")
                  _, e1, s1 = Open3.capture3(NativeHeyDriver.clean_env(OUT, MIR), MIR, 'compile-hir', src, hir, chdir: ROOT)
                  errs << "compile-hir #{fname}: #{e1}" unless s1.success?
                end
              end
            end.each(&:join)
            raise errs.pop until errs.empty?
            hdir
          else
            ENV.fetch('HIR_DIR')
          end
ALLOWED_TYPES = %w[Int Bool Float Value Nil String Bytes Range Unknown].map { |t| mir_type_id(t) }.freeze
def need(ok,message); raise message unless ok; end

def verify_function(fn)
  need(fn.fetch('target').keys.sort==%w[id unit], 'MIR targets carry named numeric identities')
  values=fn.fetch('values'); blocks=fn.fetch('blocks'); entry=fn.fetch('entry')
  need(!fn.key?('slots'), 'source locals must not have a slot bank')
  need(values.map{|v|v.fetch('id')}==(0...values.size).to_a,'dense values')
  need(blocks.map{|b|b.fetch('id')}==(0...blocks.size).to_a,'dense blocks')
  values.each do |v|
    need(ALLOWED_TYPES.include?(v.fetch('type')), 'values carry language types')
    need(v.fetch('representation').nil? && v.fetch('owner').nil?, 'semantic SSA precedes physical planning')
  end
  defs={};edges=[];uses=Array.new(values.length){[]}
  fn.fetch('parameters').each{|v|defs[v]=[entry,-2]}
  blocks.each_with_index do |b,bi|
    b.fetch('parameters').each{|v|need(!defs.key?(v),'duplicate definition');defs[v]=[bi,-1]}
    b.fetch('operations').each_with_index do |op,oi|
      need(!op.key?('kind') && ![MIR_OP['retain'], MIR_OP['drop'], MIR_OP['move']].include?(op.fetch('op')), 'semantic SSA must not allocate binding storage or ownership copies')
      attrs=op.fetch('attributes')
      if op.fetch('op') == MIR_OP['constant']
        need(attrs.keys==['value'], 'MIR constants own literal values, not HIR constant references')
        if values.fetch(op.fetch('result')).fetch('type')==mir_type_id('Int')
          need(attrs.fetch('value').is_a?(Integer), 'MIR integer literals are exact Int values')
        end
      elsif [MIR_OP['binary'], MIR_OP['unary']].include?(op.fetch('op'))
        need(attrs.fetch('operator').is_a?(Integer) && MirIds::BINOP.values.include?(attrs.fetch('operator')), 'MIR operations use their own named vocabulary')
      elsif op.fetch('op') == MIR_OP['call']
        need(attrs.fetch('target').keys.sort==%w[id unit], 'call targets preserve numeric identity without old HIR records')
      end
      v=op.fetch('result');next if v.nil?
      need(!defs.key?(v),'duplicate definition');defs[v]=[bi,oi]
    end
    b.fetch('terminator').fetch('edges').each{|e|edges<<[bi,e.fetch('target'),e.fetch('arguments')]}
  end
  need(defs.keys.sort==(0...values.length).to_a,'one definition per value')
  preds=Array.new(blocks.length){[]}
  edges.each do |s,t,args|
    params=blocks.fetch(t).fetch('parameters');need(args.length==params.length,'edge arity')
    args.zip(params).each{|a,p|need(values.fetch(p)['type']==mir_type_id('Value') || values.fetch(a)['type']==values.fetch(p)['type'],'edge semantic types')}
    preds[t]<<s
  end
  reached=[entry];todo=[entry]
  until todo.empty?
    at=todo.shift;edges.select{|s,_,_|s==at}.each{|_,t,_|unless reached.include?(t);reached<<t;todo<<t;end}
  end
  need(reached.sort==(0...blocks.length).to_a,'all blocks reachable')
  dom=Array.new(blocks.length){reached.sort};dom[entry]=[entry]
  loop do
    changed=false
    blocks.each_index do |b|
      next if b==entry
      next_dom=([b]+preds[b].map{|p|dom[p]}.reduce{|a,c|a&c}).uniq.sort
      if next_dom!=dom[b];dom[b]=next_dom;changed=true;end
    end
    break unless changed
  end
  check=lambda do |v,b,position,operand,edge|
    db,dp=defs.fetch(v);need(dom[b].include?(db),'definition must dominate use')
    need(db!=b||dp<position,'definition must precede same-block use')
    uses[v]<<{'block'=>b,'position'=>position,'operand'=>operand,'edge'=>edge}
  end
  blocks.each_with_index do |b,bi|
    (b.fetch('operations')+[b.fetch('terminator')]).each_with_index do |op,oi|
      op.fetch('operands').each_with_index{|v,i|check.call(v,bi,oi,i,nil)}
      op.fetch('edges').each_with_index{|edge,ei|edge.fetch('arguments').each_with_index{|v,i|check.call(v,bi,oi,i,ei)}}
    end
  end
  # Independent traversal checks that later passes can trust the maintained use index.
  need(fn.fetch('uses')==uses,'reverse use lists must include every operand and predecessor edge position')
  need(fn.fetch('definitions').map{|d|[d.fetch('block'),d.fetch('position')]}==(0...values.size).map{|v|defs.fetch(v)},'definition index must match actual defining sites')
end

names=ENV.fetch('ONLY','arithmetic,boolean,float,local_chain,local_bool,local_snapshot,dynamic_parameter,branch_merge,while_sum,branch_early_return,branch_nested_local_call,short_circuit,dynamic_comparison,index_unknown,bytes_literal,range_value,intermediate_overflow,huge_exact_integer,negate_minimum').split(',')
results=names.map do |name|
  output=OUT+'/'+name+'.mir.json';input=HIR_DIR+'/'+name+'.hir.json'
  stdout,stderr,status=Open3.capture3(MIR,'lower-mir',input,output)
  File.write(OUT+'/'+name+'.stderr',stderr)
  row={name:name,exit:status.exitstatus,passed:false}
  begin
    need(status.success?,stderr)
    mir=JSON.parse(File.read(output)); need(mir.is_a?(Hash), 'MIR must be the native Hey graph, not generated positional records')
    need(!mir.key?('constants'), 'MIR must not retain a duplicate HIR constant bank')
    hir=JSON.parse(File.read(input))
    need(mir.fetch('scopes')==hir.fetch('scopes'),'MIR must preserve lexical scope identities for region and borrow planning')
    scopes=mir.fetch('scopes').map{|scope|scope.fetch('id')}
    mir.fetch('functions').each do |fn|
      need(scopes.include?(fn.fetch('scope')),'function must keep its canonical lexical scope')
      fn.fetch('blocks').each{|block|need(scopes.include?(block.fetch('scope')),'each SSA block must retain a declared lexical scope')}
    end
    functions=mir.fetch('functions'); functions.each{|fn|verify_function(fn)}
    expected_result=mir_type_id(case name
    when 'boolean','local_bool','short_circuit','dynamic_comparison'; 'Bool'
    when 'float'; 'Float'
    when 'dynamic_parameter','index_unknown'; 'Value'
    when 'bytes_literal'; 'Bytes'
    when 'range_value'; 'Range'
    else; 'Int'
    end)
    need(functions.all?{|fn|fn.fetch('result_type')==expected_result}, 'MIR must preserve the inferred source result type')
    row[:functions]=functions.map{|fn|{values:fn.fetch('values').length,blocks:fn.fetch('blocks').length,parameters:fn.fetch('blocks').sum{|b|b.fetch('parameters').length}}}
    all_blocks=functions.flat_map{|fn|fn.fetch('blocks')}
    phis=all_blocks.sum{|b|b.fetch('parameters').length}
    need(phis==1,'branch needs exactly one selected-value join') if name=='branch_merge'
    need(phis==2,'loop needs index and total header parameters') if name=='while_sum'
    need(phis==0,'single surviving predecessor needs no join parameter') if name=='branch_early_return'
    if name=='short_circuit'
      need(phis==1,'short-circuit result needs one Bool join')
      fn=functions.fetch(0); entry=fn.fetch('blocks').fetch(fn.fetch('entry'))
      need(entry.fetch('operations').none?{|op|op.fetch('op') == MIR_OP['binary'] && op.fetch('attributes').fetch('operator')==mir_binop_id('divide')}, 'right-hand division must not execute in the entry block')
      need(entry.fetch('terminator').fetch('op')==MIR_OP['conditional_branch'],'short-circuit must branch')
      need(all_blocks.flat_map{|b|b.fetch('operations')}.count{|op|op.fetch('op') == MIR_OP['binary'] && op.fetch('attributes').fetch('operator')==mir_binop_id('divide')}==1,'right-hand expression must be lowered exactly once')
      need(fn.fetch('result_type')==mir_type_id('Bool'),'logical result is Bool')
    end
    need(functions.all?{|fn|fn.fetch('result_type')==mir_type_id('Bool')},'comparison result remains Bool with dynamic operands') if name=='dynamic_comparison'
    row[:passed]=true
  rescue => error
    row[:failure]=error.message
  end
  puts JSON.generate(row);row
end
File.write(OUT+'/results.json',JSON.pretty_generate(binary_sha256:Digest::SHA256.file(MIR).hexdigest,scope:'Production semantic SSA graph checks; physical LLVM and native execution not established',cases:results)+"\n")
exit(results.all?{|r|r[:passed]} ? 0 : 1)
