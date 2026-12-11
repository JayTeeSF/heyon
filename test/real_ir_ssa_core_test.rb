require 'json'
require 'open3'
require 'digest'
require "tmpdir"
require "fileutils"
# Compile fixtures/compiler/real_ir_correction/ssa_core_driver.hey through the
# frozen native bootstrap, then pass that executable here. This test never
# interprets Hey and does not qualify the source compiler pipeline.
# Usage: ruby test/real_ir_ssa_core_test.rb NATIVE_DRIVER [ARTIFACT_DIRECTORY]
require_relative 'support/native_hey_driver'
ROOT=File.expand_path("..", __dir__)
if ARGV.empty?
  DIR = Dir.mktmpdir("hey-ssa-core-")
  at_exit { FileUtils.rm_rf(DIR) }
  DRIVER = NativeHeyDriver.compile(
    File.join(ROOT, "test/fixtures/compiler/real_ir_correction/ssa_core_driver.hey"),
    File.join(DIR, "ssa_core_driver"),
    work: File.join(DIR, "driver-build")
  )
else
  DRIVER=File.expand_path(ARGV.shift)
  DIR=ARGV.empty? ? Dir.mktmpdir("hey-ssa-core-") : File.expand_path(ARGV.shift)
  FileUtils.mkdir_p(DIR)
  abort "SSA core driver is not executable: #{DRIVER}" unless File.executable?(DRIVER)
end
def action(op, **fields);{op:op}.merge(fields);end
def block;action('block');end
def constant(b, semantic=4, c=0);action('constant',block:b,semantic:(semantic==4 ? 'Int' : 'Bool'),constant:c);end
def write(b,v);action('write',block:b,binding:0,value:v);end
def read(b,label);action('read',block:b,binding:0,label:label);end
def seal(b);action('seal',block:b);end
def edge(from,to);action('predecessor',source:from,target:to);end
def branch(from,to);action('branch',block:from,target:to);end
def ret(b,v);action('return',block:b,value:v);end
def conditional(b,v,left,right);action('conditional',block:b,condition:v,left:left,right:right);end
def add(b,left,right);action('binary',block:b,left:left,right:right);end
def merge(b, incoming);action('merge',block:b,incoming:incoming,label:'merge');end
def need(ok,message);raise message unless ok;end
def ref(id);id;end
CASES={
 'explicit_merge'=>{
  actions:[block,block,block,block,seal(0),constant(0,3),conditional(0,0,1,2),edge(0,1),edge(0,2),seal(1),seal(2),constant(1),branch(1,3),edge(1,3),constant(2),branch(2,3),edge(2,3),seal(3),merge(3,[1,2]),ret(3,3)],
  check:lambda{|g,reads|
   need(g['blocks'][3]['parameters']==[ref(3)],'explicit merge must retain a parameter')
   need(g['blocks'][1]['terminator']['edges'][0]['arguments']==[ref(1)] && g['blocks'][2]['terminator']['edges'][0]['arguments']==[ref(2)],'explicit incoming order must follow registered predecessor order')
   need(g['blocks'][3]['terminator']['operands'][0]==ref(3),'explicit merged result must reach return')
  }},
 'explicit_trivial_merge'=>{
  actions:[block,block,block,block,seal(0),constant(0,3),constant(0),conditional(0,0,1,2),edge(0,1),edge(0,2),seal(1),seal(2),branch(2,3),edge(2,3),branch(1,3),edge(1,3),seal(3),merge(3,[1,1]),constant(3),add(3,2,3),ret(3,4)],
  check:lambda{|g,reads|
   need(g['blocks'][3]['parameters'].empty?,'explicit trivial parameter must disappear')
   need(g['blocks'][1]['terminator']['edges'][0]['arguments'].empty? && g['blocks'][2]['terminator']['edges'][0]['arguments'].empty?,'explicit trivial edge arguments must disappear')
   need(g['references'][2]==ref(1),'explicit merged identity must alias its source')
   need(g['blocks'][3]['operations'][1]['operands']==[ref(1),ref(2)] && g['blocks'][3]['terminator']['operands'][0]==ref(3),'uses after explicit trivial merge must compact')
  }},
 'explicit_merge_reversed_predecessors'=>{
  actions:[block,block,block,block,seal(0),constant(0,3),conditional(0,0,1,2),edge(0,1),edge(0,2),seal(1),seal(2),constant(1),constant(2),branch(2,3),edge(2,3),branch(1,3),edge(1,3),seal(3),merge(3,[2,1]),ret(3,3)],
  check:lambda{|g,reads|
   need(g['blocks'][1]['terminator']['edges'][0]['arguments']==[ref(1)] && g['blocks'][2]['terminator']['edges'][0]['arguments']==[ref(2)],'explicit merge must honor predecessor registration rather than block ID order')
  }},
 'explicit_merge_arity'=>{actions:[block,block,seal(0),constant(0),branch(0,1),edge(0,1),seal(1),merge(1,[0,0])],error:'ssa_merge_edges'},
 'diamond'=>{
  actions:[block,block,block,block,seal(0),constant(0,3),conditional(0,0,1,2),edge(0,1),edge(0,2),seal(1),seal(2),constant(1),write(1,1),branch(1,3),edge(1,3),constant(2),write(2,2),branch(2,3),edge(2,3),seal(3),read(3,'first'),read(3,'again'),ret(3,3)],
  check:lambda{|g,reads|
   need(g['blocks'][3]['parameters']==[ref(3)],'diamond join must retain one parameter')
   need(g['blocks'][1]['terminator']['edges'][0]['arguments']==[ref(1)] && g['blocks'][2]['terminator']['edges'][0]['arguments']==[ref(2)],'diamond edge arguments must select predecessor definitions')
   need(reads.map{|r|r['value']}==[3,3],'diamond reads must memoize')
  }},
 'trivial_diamond'=>{
  actions:[block,block,block,block,seal(0),constant(0,3),constant(0),write(0,1),conditional(0,0,1,2),edge(0,1),edge(0,2),seal(1),seal(2),branch(1,3),edge(1,3),branch(2,3),edge(2,3),read(3,'first'),read(3,'again'),constant(3),add(3,2,3),ret(3,4),seal(3)],
  check:lambda{|g,reads|
   need(g['blocks'][3]['parameters']==[],'trivial parameter must disappear')
   need(g['blocks'][1]['terminator']['edges'][0]['arguments']==[] && g['blocks'][2]['terminator']['edges'][0]['arguments']==[],'trivial edge arguments must disappear')
   need(g['references'][2]==ref(1) && g['references'][3]==ref(2) && g['references'][4]==ref(3),'removed identity must compact later values')
   need(g['blocks'][3]['operations'][1]['operands']==[ref(1),ref(2)],'operation operands must use rewritten references')
   need(g['blocks'][3]['terminator']['operands'][0]==ref(3),'return must use dense rewritten result')
   need(reads.map{|r|r['value']}==[2,2],'pending reads must reuse one incomplete parameter')
  }},
 'loop'=>{
  actions:[block,block,block,block,seal(0),constant(0),constant(0,3),write(0,0),branch(0,1),edge(0,1),read(1,'header'),read(1,'header_again'),conditional(1,1,2,3),edge(1,2),edge(1,3),seal(2),seal(3),read(2,'body'),constant(2),add(2,2,3),write(2,4),branch(2,1),edge(2,1),seal(1),read(3,'exit'),ret(3,2)],
  check:lambda{|g,reads|
   need(g['blocks'][1]['parameters']==[ref(2)],'loop header must retain carried parameter')
   need(g['blocks'][0]['terminator']['edges'][0]['arguments']==[ref(0)] && g['blocks'][2]['terminator']['edges'][0]['arguments']==[ref(4)],'loop entry/backedge arguments')
   need(reads.map{|r|r['value']}==[2,2,2,2],'loop reads must share memoized header definition')
   need(g['blocks'][3]['terminator']['operands'][0]==ref(2),'loop exit must return carried definition')
  }},
 'trivial_loop_cascade'=>{
  actions:[block,block,block,block,seal(0),constant(0),constant(0,3),write(0,0),branch(0,1),edge(0,1),read(1,'header'),read(2,'body_pending'),conditional(1,1,2,3),edge(1,2),edge(1,3),seal(2),seal(3),branch(2,1),edge(2,1),seal(1),read(3,'exit'),ret(3,2)],
  check:lambda{|g,reads|
   need(g['values'].length==2,'cascaded trivial loop parameters must both disappear')
   need(g['blocks'].all?{|b|b['parameters'].empty?},'trivial loop has no block parameters')
   need(g['references'][2]==ref(0) && g['references'][3]==ref(0),'transitive aliases must canonicalize')
   need(g['blocks'][3]['terminator']['operands'][0]==ref(0),'return of removed phi must rewrite to original definition')
  }},
 'read_memoization'=>{actions:[block,seal(0),constant(0),write(0,0),read(0,'a'),read(0,'b'),ret(0,0)],check:lambda{|g,reads|need(g['values'].length==1 && reads.map{|r|r['value']}==[0,0],'reads must not allocate copies')}},
 'undefined_sealed_entry'=>{actions:[block,seal(0),read(0,'missing')],error:'ssa_undefined_binding'},
 'undefined_incomplete_entry'=>{actions:[block,read(0,'missing'),seal(0)],error:'ssa_undefined_binding'},
 'late_predecessor'=>{actions:[block,block,seal(0),constant(0),branch(0,1),seal(1),edge(0,1)],error:'ssa_sealed_block'},
 'unfilled_predecessor'=>{actions:[block,block,edge(0,1)],error:'ssa_unfilled_predecessor'},
 'write_after_terminator'=>{actions:[block,seal(0),constant(0),ret(0,0),write(0,0)],error:'ssa_filled_block'},
 'unfinished_block'=>{actions:[block,constant(0),ret(0,0)],error:'ssa_unfinished_block'}
}

# Independent graph checks: dense identities, one defining site, dominators,
# operand availability, and predecessor argument arity. This does not implement
# construction, phi discovery, simplification or alias resolution.
def graph_check(g)
  values=g.fetch('values');blocks=g.fetch('blocks')
  need(values.map{|v|v.fetch('id')}==(0...values.length).to_a,'dense value identities')
  need(blocks.map{|b|b.fetch('id')}==(0...blocks.length).to_a,'dense block identities')
  defs={};edges=[]
  blocks.each_with_index do |b,bi|
    b.fetch('parameters').each{|v|need(!defs.key?(v),'duplicate parameter definition');defs[v]=[bi,-1]}
    b.fetch('operations').each_with_index{|op,oi|v=op.fetch('result');if v;need(!defs.key?(v),'duplicate operation definition');defs[v]=[bi,oi];end}
    b.fetch('terminator').fetch('edges').each{|e|edges<<[bi,e.fetch('target'),e.fetch('arguments')]}
  end
  need(defs.keys.sort==(0...values.length).to_a,'each published value needs one definition')
  preds=Array.new(blocks.length){[]};edges.each{|s,t,args|need(args.length==blocks[t].fetch('parameters').length,'edge argument/parameter arity');preds[t]<<s}
  dom=Array.new(blocks.length){(0...blocks.length).to_a};dom[0]=[0]
  loop do
    changed=false
    (1...blocks.length).each do |b|
      next_dom=([b]+(preds[b].empty? ? [] : preds[b].map{|p|dom[p]}.reduce{|x,y|x&y})).uniq.sort
      if next_dom!=dom[b];dom[b]=next_dom;changed=true;end
    end
    break unless changed
  end
  check_use=lambda do |v,b,position|
    need(v.is_a?(Integer)&&defs.key?(v),'use needs a defined value identity')
    db,dp=defs[v];need(dom[b].include?(db),'definition must dominate use')
    need(db!=b||dp<position,'same-block definition must precede use')
  end
  blocks.each_with_index do |b,bi|
    (b.fetch('operations')+[b.fetch('terminator')]).each_with_index{|op,oi|op.fetch('operands').each{|v|check_use.call(v,bi,oi)}}
  end
  edges.each{|s,_,args|args.each{|v|check_use.call(v,s,blocks[s].fetch('operations').length)}}
end

CASES.each{|name,c|File.write("#{DIR}/#{name}.json",JSON.pretty_generate(c[:actions])+"\n")}
results=CASES.map do |name,c|
  stdout,stderr,status=Open3.capture3(DRIVER,"#{DIR}/#{name}.json","#{DIR}/#{name}.result.json")
  File.write("#{DIR}/#{name}.stderr",stderr)
  row={name:name,exit:status.exitstatus,expected_error:c[:error],passed:false}
  begin
    need(status.success?,"native driver failed: #{stderr}")
    doc=JSON.parse(File.read("#{DIR}/#{name}.result.json"));result=doc.fetch('result')
    if c[:error]
      need(!result['ok']&&result['code']==c[:error],"expected #{c[:error]}, got #{result['code']}")
    else
      need(result['ok'],"SSA construction refused: #{result['code']} #{result['error']}")
      graph_check(result['value']);c[:check].call(result['value'],doc['reads'])
    end
    row[:passed]=true
  rescue => error
    row[:failure]=error.message
  end
  puts JSON.generate(row);row
end
File.write("#{DIR}/results.json",JSON.pretty_generate({scope:'Native SSA core unit tests; not source pipeline SSA qualification',driver_sha256:Digest::SHA256.file(DRIVER).hexdigest,current_core_source_sha256:Digest::SHA256.file(ROOT+'/stdlib/HeyMirSsa.hey').hexdigest,cases:results})+"\n")
exit(results.all?{|r|r[:passed]} ? 0 : 1)
