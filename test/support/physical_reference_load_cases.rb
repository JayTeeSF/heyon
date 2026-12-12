# Complete-module mutations of an actual qualified framed caller. No compiler
# producer/planner is used to establish the expected ownership rules.
module PhysicalReferenceLoadCases
  def self.copy(value) = Marshal.load(Marshal.dump(value))
  def self.walk(value, &block)
    if value.is_a?(Hash)
      block.call(value);value.each_value{|v|walk(v,&block)}
    elsif value.is_a?(Array)
      value.each{|v|walk(v,&block)}
    end
  end
  def self.fresh(m)
    used={};walk(m){|h|used[h['binding']]=true if h['binding']};n=900001;n+=1 while used['b'+n.to_s];'b'+n.to_s
  end
  def self.box_store(body) = body.find{|s|s['kind']=='machine_store'&&s.dig('value','representation')=='boxed'}
  def self.box_release(body, binding) = body.find{|s|s.dig('value','abi','symbol')=='jyt_llvm_release_value_ptr'&&s.dig('value','arguments',0,'binding')==binding}
  def self.add_box_shadow(m)
    body=m['items'][0]['body'];push=body.find{|s|s.dig('value','abi','symbol')=='jyt_frame_cleanup_push'};original=box_store(body);address=copy(original['address']);address['binding']=fresh(m)
    original_allocation=body.find{|s|s['binding']==original['address']['binding']}
    allocation=copy(original_allocation);allocation['binding']=address['binding']
    # Define the new address before the descriptor-vector initializer uses it.
    body.insert(body.index(original_allocation)+1,allocation)
    [push['value']['arguments'][1],push['value']['arguments'][2]].each do |array|
      binding=array['binding'];decl=body.find{|s|s['binding']==binding};count=decl['value']['storage_type']['count']+1;decl['value']['storage_type']['count']=count
      walk(m){|h|h['machine_type']['pointee']['count']=count if h['binding']==binding&&h.dig('machine_type','pointee','kind')=='array'}
    end
    pointers=body.find{|s|s['kind']=='machine_array_store'&&s['address']['binding']==push['value']['arguments'][1]['binding']};pointers['values']<<copy(address)
    kinds=body.find{|s|s['kind']=='machine_array_store'&&s['address']['binding']==push['value']['arguments'][2]['binding']};tag=kinds['values'].find{|r|body.find{|s|s['binding']==r['binding']}.dig('value','value')==118};kinds['values']<<copy(tag)
    body.find{|s|s['binding']==push['value']['arguments'][3]['binding']}['value']['value']+=1
    [body,original,address]
  end
  def self.load(binding, source, ownership, mode=nil)
    node={'kind'=>'machine_load','address'=>copy(source['address']),'storage_type'=>{'kind'=>'pointer'},'alignment'=>8};node['mode']=mode if mode
    {'kind'=>'temp','binding'=>binding,'representation'=>'boxed','semantic_type'=>source['value']['semantic_type'],'ownership'=>ownership,'value'=>node}
  end
  def self.finish_extra(body, original, address, reference)
    release=copy(box_release(body,original['value']['binding']));release['value']['arguments'][0]=copy(reference);release['value']['machine_arguments'][0]=copy(reference) if release['value']['machine_arguments']
    clear=body.find{|s|s['kind']=='machine_clear'&&s['address']['binding']==original['address']['binding']};body.insert(body.index(clear)+1,release,{'kind'=>'machine_clear','address'=>copy(address),'storage_type'=>{'kind'=>'pointer'},'alignment'=>8})
  end
  def self.duplicate_credit(input, stale:false)
    m=copy(input);body,original,address=add_box_shadow(m);binding=fresh(m);reference=copy(original['value']);reference['binding']=binding
    loaded=load(binding,original,'owned');stored=copy(original);stored['address']=copy(address);stored['value']=copy(reference)
    insertion=stale ? body.index(box_release(body,original['value']['binding']))+1 : body.index(original)+1
    body.insert(insertion,loaded,stored);finish_extra(body,original,address,reference);m
  end
  def self.borrow(input, stale:false)
    m=copy(input);body=m['items'][0]['body'];original=box_store(body);binding=fresh(m);reference=copy(original['value']);reference['binding']=binding;body.insert(body.index(original)+1,load(binding,original,'borrowed','borrow'))
    unbox=body.find{|s|s.dig('value','abi','symbol')=='jyt_llvm_string_unbox'};unbox['value']['arguments'][0]=copy(reference);unbox['value']['machine_arguments'][0]=copy(reference)
    if stale
      index=body.index(unbox);group=body.slice!(index,4);clear=body.find{|s|s['kind']=='machine_clear'&&s['address']['binding']==original['address']['binding']};body.insert(body.index(clear)+1,*group)
    end
    m
  end
  def self.non_string_unbox(input, abi, semantic='Value')
    m=copy(input);body,original,address=add_box_shadow(m);scalar=fresh(m)
    boolean=abi.fetch('parameters')==['bool'];representation=boolean ? 'bool' : 'i64';scalar_type=boolean ? 'Bool' : 'Int'
    body.insert(body.index(original)+1,{'kind'=>'temp','binding'=>scalar,'representation'=>representation,'semantic_type'=>scalar_type,'ownership'=>'trivial','value'=>{'kind'=>'literal','literal'=>boolean ? 'bool' : 'int','value'=>boolean ? true : 42,'semantic_type'=>scalar_type}})
    binding=fresh(m);reference={'kind'=>'name','binding'=>binding,'representation'=>'boxed','semantic_type'=>semantic};argument={'kind'=>'name','binding'=>scalar,'representation'=>representation,'semantic_type'=>scalar_type}
    boxed={'kind'=>'temp','binding'=>binding,'representation'=>'boxed','semantic_type'=>semantic,'ownership'=>'owned','value'=>{'kind'=>'physical_call','target'=>{'kind'=>'runtime','runtime_target_id'=>abi['runtime_target_id']},'abi'=>copy(abi),'arguments'=>[argument]}}
    stored=copy(original);stored['address']=copy(address);stored['value']=copy(reference);scalar_row=body.find{|s|s['binding']==scalar};body.insert(body.index(scalar_row)+1,boxed,stored)
    unbox=body.find{|s|s.dig('value','abi','symbol')=='jyt_llvm_string_unbox'};unbox['value']['arguments'][0]=copy(reference);unbox['value']['machine_arguments'][0]=copy(reference);finish_extra(body,original,address,reference);m
  end
  def self.scalar_box_positive(input, abi, semantic)
    m=non_string_unbox(input,abi,semantic);body=m['items'][0]['body'];original=box_store(body)
    unbox=body.find{|s|s.dig('value','abi','symbol')=='jyt_llvm_string_unbox'}
    unbox['value']['arguments'][0]=copy(original['value']);unbox['value']['machine_arguments'][0]=copy(original['value']);m
  end
  def self.publication_write(input, part, clear:false)
    m=copy(input);body=m['items'][0]['body'];push=body.find{|s|s.dig('value','abi','symbol')=='jyt_frame_cleanup_push'};address=push['value']['arguments'][part]
    if clear
      declaration=body.find{|s|s['binding']==address['binding']};operation={'kind'=>'machine_clear','address'=>copy(address),'storage_type'=>copy(declaration['value']['storage_type']),'alignment'=>declaration['value']['alignment']}
    else
      operation=copy(body.find{|s|s['kind']=='machine_array_store'&&s['address']['binding']==address['binding']});operation['values'][0]=copy(operation['values'][1])
    end
    body.insert(body.index(push)+1,operation);m
  end
  def self.kind_width(input, bits)
    m=copy(input);body=m['items'][0]['body'];push=body.find{|s|s.dig('value','abi','symbol')=='jyt_frame_cleanup_push'};binding=push['value']['arguments'][2]['binding'];allocation=body.find{|s|s['binding']==binding};allocation['value']['storage_type']['element']['bits']=bits;allocation['value']['alignment']=bits/8
    walk(m){|h|h['machine_type']['pointee']['element']['bits']=bits if h['binding']==binding&&h.dig('machine_type','pointee','kind')=='array'}
    store=body.find{|s|s['kind']=='machine_array_store'&&s['address']['binding']==binding};store['element_type']['bits']=bits;store['alignment']=bits/8;bindings=store['values'].map{|r|r['binding']};walk(m){|h|h['machine_type']['bits']=bits if bindings.include?(h['binding'])&&h.dig('machine_type','kind')=='integer'};m
  end
end
