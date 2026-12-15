# Execute Hey's production SCC traversal; compare with independent reachability.
# Replaces the discarded Python review experiment. Ruby's PRNG produces a new
# reproducible corpus with the original seed, sizes and edge probability.
require 'json'
require 'digest'
require 'fileutils'
require 'timeout'
require 'tmpdir'
require_relative 'support/native_hey_driver'

ROOT = File.expand_path('..', __dir__)
auto_out = !ENV.key?('OUT') || ENV['OUT'].to_s.empty?
out = if auto_out
        Dir.mktmpdir('hey-dep-cycles-')
      else
        dir = File.expand_path(ENV.fetch('OUT'))
        raise 'fresh output directory required' if File.exist?(dir)
        FileUtils.mkdir_p(dir)
        dir
      end
at_exit { FileUtils.rm_rf(out) } if auto_out
driver = if ENV.key?('FACTS_PIPELINE') && !ENV['FACTS_PIPELINE'].to_s.empty?
           File.expand_path(ENV.fetch('FACTS_PIPELINE'))
         else
           NativeHeyDriver.compile(
             File.join(ROOT, 'test/fixtures/compiler/real_ir_correction/mir_facts_driver.hey'),
             File.join(out, 'mir_facts_driver'),
             work: File.join(out, 'driver-build')
           )
         end

def cyclic_by_reachability(inputs)
  inputs.each_index.map do |root|
    pending=inputs.fetch(root).dup
    visited=Array.new(inputs.length,false)
    until pending.empty?
      vertex=pending.pop
      next if visited.fetch(vertex)
      visited[vertex]=true
      pending.concat(inputs.fetch(vertex))
    end
    visited.fetch(root)
  end
end

cases=[
  {name:'empty',inputs:[]},
  {name:'isolated',inputs:[[]]},
  {name:'self_loop',inputs:[[0]]},
  {name:'two_node_cycle',inputs:[[1],[0]]},
  {name:'cycle_with_acyclic_dependents',inputs:[[1],[0],[1],[2]]},
  {name:'disconnected_components',inputs:[[1],[0],[],[3]]},
  {name:'acyclic_diamond',inputs:[[1,2],[3],[3],[]]}
]
rng=Random.new(431)
40.times do |size|
  50.times do |sample|
    inputs=Array.new(size){(0...size).select{rng.rand<0.09}}
    cases<<{name:"random_#{size}_#{sample}",inputs:inputs}
  end
end
long_size=2048
chain=Array.new(long_size){|id|id+1<long_size ? [id+1] : []}
cases<<{name:'long_acyclic_chain',inputs:chain}
cases<<{name:'long_cycle',inputs:chain[0...-1]+[[0]]}
input=out+'/graphs.json'
output=out+'/cycles.json'
File.write(input,JSON.generate(cases))
receipt={scope:'Native Hey dependency-cycle traversal compared with Ruby reachability; no Python model',
         random_seed:431,random_graphs:2000,sizes:[0,39],samples_per_size:50,edge_probability:0.09,
         ruby_version:RUBY_VERSION,input_sha256:Digest::SHA256.file(input).hexdigest,
         binary_sha256:Digest::SHA256.file(driver).hexdigest,passed:false}
begin
  pid=Process.spawn(driver,'cyclic-dependencies',input,output,out:out+'/stdout',err:out+'/stderr')
  begin
    _,status=Timeout.timeout(60){Process.wait2(pid)}
  rescue Timeout::Error
    Process.kill('KILL',pid)
    Process.wait(pid)
    raise 'native graph traversal did not finish'
  end
  receipt[:exit]=status.exitstatus
  raise File.read(out+'/stderr') unless status.success?
  actual=JSON.parse(File.read(output))
  raise 'driver must return one result per graph' unless actual.length==cases.length
  receipt[:cases]=cases.zip(actual).map do |graph,result|
    expected=cyclic_by_reachability(graph.fetch(:inputs))
    passed=result.fetch('name')==graph.fetch(:name) && result.fetch('cyclic')==expected
    row={name:graph.fetch(:name),vertices:expected.length,passed:passed}
    unless passed
      row[:expected]=expected
      row[:actual]=result
    end
    row
  end
  receipt[:passed]=receipt.fetch(:cases).all?{|row|row.fetch(:passed)}
rescue => error
  receipt[:failure]=error.message
ensure
  File.write(out+'/results.json',JSON.pretty_generate(receipt)+"\n")
end
puts JSON.generate(receipt.reject{|key,_|key==:cases}.merge(cases:cases.length,passing:receipt.fetch(:cases,[]).count{|row|row[:passed]}))
exit(receipt[:passed] ? 0 : 1)
