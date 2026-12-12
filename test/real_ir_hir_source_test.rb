# Exercise actual source admission and HIR production using one fresh native
# phase driver or canonical pipeline. No schema rewriting or synthetic HIR.
# HIR_PIPELINE=/path/to/native OUT=/new/artifact/directory ruby test/real_ir_hir_source_test.rb
require 'json'
require 'digest'
require 'open3'
require 'fileutils'
require 'tmpdir'
require_relative 'support/native_hey_driver'
ROOT=File.expand_path('..', __dir__)
auto_out = !ENV.key?('OUT') || ENV['OUT'].to_s.empty?
BASE = if auto_out
         Dir.mktmpdir('hey-hir-source-')
       else
         dir = File.expand_path(ENV.fetch('OUT'))
         raise 'fresh output directory required' if File.exist?(dir)
         FileUtils.mkdir_p(dir)
         dir
       end
at_exit { FileUtils.rm_rf(BASE) } if auto_out
DRIVER=File.expand_path(ENV.fetch('HIR_PIPELINE', NativeHeyDriver.pipeline))
cases=ENV.fetch("ONLY", "local_chain local_bool local_snapshot arithmetic boolean float dynamic_parameter branch_merge while_sum branch_early_return branch_nested_local_call short_circuit dynamic_comparison index_unknown bytes_literal range_value intermediate_overflow huge_exact_integer negate_minimum").split
def need(ok,message);raise message unless ok;end
results=cases.map do |name|
  source="#{ROOT}/test/fixtures/compiler/real_ir_correction/#{name}.jyt"
  admitted="#{BASE}/#{name}.admitted.json";hir="#{BASE}/#{name}.hir.json"
  row={name:name,source:source,stages:[],passed:false}
  [['resolve-source',source,admitted],['emit-hir',admitted,hir]].each do |phase,input,output|
    stdout,stderr,status=Open3.capture3(DRIVER,phase,input,output)
    File.write("#{BASE}/#{name}.#{phase}.stderr",stderr)
    row[:stages]<<{phase:phase,exit:status.exitstatus,error:stderr.strip}
    break unless status.success?
  end
  if row[:stages].length==2 && row[:stages].all?{|s|s[:exit]==0}
    begin
      snapshot=JSON.parse(File.read(admitted));h=JSON.parse(File.read(hir))
      need([5, 6].include?(snapshot.fetch('version')) && !snapshot.key?('schema'),'AST admission must not depend on a generated IR schema')
      snapshot.fetch('snapshot').fetch('parse_artifact').fetch('units').each do |unit|
        need(!unit.key?('compatibility'),'the canonical AST must not carry a duplicate compatibility tree')
        source=unit.fetch('source')
        need(Digest::SHA256.hexdigest(source.fetch('text'))==unit.fetch('digest') && source.fetch('digest')==unit.fetch('digest'),'diagnostic source must match its captured digest')
      end
      need(h.is_a?(Hash) && h.fetch('kind_id')==73,'published HIR must be a native closed-integer-tagged Hey record')
      need(!h.key?('schema_hash'),'generated schema hashes must not govern native HIR')
      need(h.fetch('source_identity')==snapshot.fetch('snapshot').fetch('parse_artifact').fetch('source_identity'),'HIR must retain canonical AST provenance')
      expected=case name;when 'local_bool','boolean','short_circuit','dynamic_comparison';3;when 'float';5;when 'index_unknown';20;when 'bytes_literal';7;when 'range_value';13;when 'dynamic_parameter';20;else;4;end
      row[:expected_function_result]=expected
      row[:type_precision_matches]=h.fetch('functions').all?{|f|f.fetch('result_type')==expected}
      need(row[:type_precision_matches],"function result type must be #{expected}")
      statements=h.fetch('statements');bindings=h.fetch('bindings')
      if name=='branch_merge'
        need(statements.count{|s|s.fetch('kind_id')==53}==1,'one structured conditional')
        need(statements.count{|s|s.fetch('kind_id')==52}==2,'two branch assignments')
      elsif name=='while_sum'
        need(statements.count{|s|s.fetch('kind_id')==54}==1,'one structured loop')
        need(statements.count{|s|s.fetch('kind_id')==52}==2,'two loop-carried assignments')
      elsif name=='branch_early_return'
        need(statements.count{|s|s.fetch('kind_id')==56}==2,'both early and continuation returns survive')
      elsif name=='branch_nested_local_call'
        need(statements.count{|s|s.fetch('kind_id')==53}==2,'nested branches survive')
        need(h.fetch('nodes').any?{|n|n.fetch('kind_id')==36 && n.fetch('header').fetch('semantic_type')==4},'nested later-callee result must be inferred Int')
      elsif name=='local_snapshot'
        binds=statements.select{|s|s.fetch('kind_id')==51}
        x=bindings.find{|b|b.fetch('id')==binds[0].fetch('binding')};y=bindings.find{|b|b.fetch('id')==binds[1].fetch('binding')}
        need(x.fetch('semantic_type')==20 && y.fetch('semantic_type')==4,'reassignment must widen x without changing the earlier y snapshot')
      end
      scopes=snapshot['snapshot']['resolution']['units'][0]['scope_table']
      statements.each do |s|
        ids=if s.fetch('kind_id')==53;need(s.fetch('then_scope')!=s.fetch('else_scope'),'if arms need distinct scopes');[s.fetch('then_scope').fetch('scope_id'),s.fetch('else_scope').fetch('scope_id')];elsif s.fetch('kind_id')==54;[s.fetch('body_scope').fetch('scope_id')];else;[];end
        ids.each{|id|need(scopes[id]['node_id']==s.fetch('header').fetch('origin').fetch('node_id'),'body scope must name its exact statement origin')}
        next unless s.fetch('kind_id')==52
        binding=bindings.find{|b|b.fetch('id')==s.fetch('binding')};need(binding && binding.fetch('mutable'),'assignment requires mutable binding authority')
      end
      row[:function_results]=h.fetch('functions').map{|f|f.fetch('result_type')};row[:statement_kinds]=statements.map{|s|s.fetch('kind_id')}.tally;row[:passed]=true
    rescue=>error
      row[:failure]=error.message
    end
  end
  puts JSON.generate(row);$stdout.flush;row
end
File.write("#{BASE}/results.json",JSON.pretty_generate({scope:'Fresh native source resolution and structured HIR; no MIR or LLVM claim',driver:DRIVER,driver_sha256:Digest::SHA256.file(DRIVER).hexdigest,cases:results})+"\n")
exit(results.all?{|r|r[:passed]} ? 0 : 1)
