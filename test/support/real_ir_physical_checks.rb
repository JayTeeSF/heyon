# Independent invariants for selected physical SSA graphs.
def need(ok,message);raise message unless ok;end
def operations(fn);fn.fetch('blocks').flat_map{|block|block.fetch('operations')};end
def runtime_ops(fn,name);operations(fn).select{|op|mir_effective_runtime(op.fetch('attributes').fetch('physical'))==name};end
def opcode_ops(fn,name);pid=mir_pop_id(name);operations(fn).select{|op|ph=op.fetch('attributes').fetch('physical');pid>0 ? ph['pop_id']==pid : ph['opcode']==name};end
def verify_physical(module_ir)
  need(module_ir['physical_planned']==true && module_ir['ownership_planned']==false && module_ir['executable_verified']==false,'physical selection must not pretend ownership or execution is verified')
  scopes=module_ir.fetch('scopes')
  need(scopes.is_a?(Array) && !scopes.empty?,'physical module must preserve lexical scope table')
  scope_ids=scopes.map{|s|s.fetch('id')}
  need(scope_ids.uniq.length==scope_ids.length,'lexical scope identities must be unique')
  definitions=module_ir.fetch('functions').to_h{|fn|[fn.fetch('target'),fn.fetch('signature')]}
  module_ir.fetch('targets').each{|link|need(link.fetch('signature')==definitions.fetch(link.fetch('target')),'link and definition signature must agree') if definitions.key?(link.fetch('target'))}
  module_ir.fetch('functions').each do |fn|
    values=fn.fetch('values');blocks=fn.fetch('blocks');entry=fn.fetch('entry')
    need(scope_ids.include?(fn.fetch('scope')),'physical function must retain a declared lexical scope')
    need(values.map{|v|v.fetch('id')}==(0...values.length).to_a,'dense physical value ids')
    need(blocks.map{|b|b.fetch('id')}==(0...blocks.length).to_a,'dense physical block ids')
    defs={};uses=Array.new(values.length){[]};preds=Array.new(blocks.length){[]}
    fn.fetch('parameters').zip(fn.fetch('signature').fetch('parameters')).each do |id,slot|
      defs[id]=[entry,-2];need(values.fetch(id).fetch('representation')==slot.fetch('representation'),'parameter signature representation')
    end
    blocks.each do |block|
      b=block.fetch('id')
      need(scope_ids.include?(block['scope']),'every physical block including split-edge adapters must retain a declared lexical scope')
      block.fetch('parameters').each{|v|need(!defs.key?(v),'duplicate phi definition');defs[v]=[b,-1]}
      (block.fetch('operations')+[block.fetch('terminator')]).each_with_index do |op,position|
        contract=op.fetch('attributes').fetch('physical')
        need(contract.fetch('operand_representations')==op.fetch('operands').map{|id|values.fetch(id).fetch('representation')},'selected operation operand representations')
        if op['result']
          id=op.fetch('result');need(!defs.key?(id),'duplicate operation definition');defs[id]=[b,position]
          need(contract.fetch('result_representation')==values.fetch(id).fetch('representation'),'selected operation result representation')
        end
        if op.fetch('op')==MIR_OP['call']
          target=op.fetch('attributes').fetch('target')
          need(op.fetch('attributes').fetch('signature')==definitions.fetch(target),'call and definition signatures agree') if definitions.key?(target)
        end
        if op.fetch('op')==MIR_OP['return']
          expected=fn.fetch('signature').fetch('result').fetch('representation')
          need(op.fetch('operands').map{|id|values.fetch(id).fetch('representation')}==(expected==mir_rep_id('void') ? [] : [expected]),'return adaptation matches signature')
        end
        op.fetch('operands').each_with_index{|v,i|uses.fetch(v)<<{'block'=>b,'position'=>position,'operand'=>i,'edge'=>nil}}
        op.fetch('edges').each_with_index do |edge,ei|
          params=blocks.fetch(edge.fetch('target')).fetch('parameters')
          need(edge.fetch('arguments').length==params.length,'physical edge arity')
          need(edge.fetch('representations')==params.map{|id|values.fetch(id).fetch('representation')},'edge carries selected representation contract')
          need(edge.fetch('ownership')==params.map{|id|mir_managed_rep?(values.fetch(id).fetch('representation')) ? mir_own_id('transfer') : mir_own_id('none')},'edge transfer requirements preserve argument multiplicity')
          edge.fetch('arguments').zip(params).each{|a,p|need(values.fetch(a).fetch('representation')==values.fetch(p).fetch('representation'),'physical edge representation')}
          edge.fetch('arguments').each_with_index{|v,i|uses.fetch(v)<<{'block'=>b,'position'=>position,'operand'=>i,'edge'=>ei}}
          preds.fetch(edge.fetch('target'))<<b
        end
      end
    end
    need(defs.keys.sort==(0...values.length).to_a,'every physical value has one definition')
    dom=Array.new(blocks.length){(0...blocks.length).to_a};dom[entry]=[entry]
    loop do
      next_dom=dom.each_index.map{|b|b==entry ? [entry] : ([b]+preds[b].map{|p|dom[p]}.reduce{|a,c|a&c}).uniq.sort}
      break if next_dom==dom
      dom=next_dom
    end
    uses.each_with_index do |sites,id|
      db,dp=defs.fetch(id)
      sites.each{|site|b=site.fetch('block');need(dom[b].include?(db) && (db!=b || dp<site.fetch('position')),'conversion definition must dominate each use')}
    end
    need(fn.fetch('uses')==uses,'physical use index rebuilt exactly')
    need(fn.fetch('definitions').map{|d|[d.fetch('block'),d.fetch('position')]}==values.map{|v|defs.fetch(v.fetch('id'))},'physical definition index rebuilt exactly')
  end
end

