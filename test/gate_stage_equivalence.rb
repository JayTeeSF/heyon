#!/usr/bin/env ruby
require 'tmpdir'
require_relative 'support/stage_equivalence'
root=File.expand_path('..',__dir__)
out=File.expand_path(ENV.fetch('OUT') { Dir.mktmpdir('stage-equivalence-') })
tools={
 # 'heyc' is the harness's name for the native toolchain role (`toolchain`, `toolchain --target-profile`,
 # HEY_SELFC_SEED_COMPILER): the product toolchain owner. Stage 0 (build/heyc) is deleted and is never read.
 'heyc'=>root+'/build/jyt-toolchain',
 'pipeline'=>ENV.fetch('PIPELINE',root+'/build/jyt-selfc-pipeline-product'),
 'probe'=>ENV.fetch('STAGE_PROBE',root+'/build/hey-stage-oracles-product'),
 'llvm_count'=>ENV.fetch('LLVM_INSTRUCTION_COUNT',root+'/build/llvm-stage-instruction-count')
}.transform_values { |path| File.expand_path(path) }
if !RUBY_PLATFORM.include?('darwin')
 # The repository has a tool also named perf. Require the system collector.
 tools['perf']=File.expand_path(ENV.fetch('SYSTEM_PERF','/usr/bin/perf'))
end
manifest=JSON.parse(File.read(root+'/test/fixtures/compiler/stage_equivalence/manifest.json'))
abort 'stage golden manifest requires exact-profile format2' unless manifest.fetch('format')==2
groups=ENV['GROUP'] ? manifest.fetch('groups').select { |group| group.fetch('name') == ENV.fetch('GROUP') } : manifest.fetch('groups')
abort 'no selected equivalence groups' if groups.empty?
harness=StageEquivalence::Harness.new(root:root,out:out,tools:tools,producer_receipt:File.expand_path(ENV.fetch('PRODUCER_RECEIPT',root+'/build/hey-stage-equivalence-producers.json')))
units={}
jobs=Integer(ENV.fetch('JOBS','1'))
abort 'JOBS must be1 or2' unless (1..2).cover?(jobs)
abort 'parallel unit compilation requires explicit SLOT_RUNNER; run controller outside any held slot' if jobs>1 && !ENV['SLOT_RUNNER']
queue=Queue.new
groups.flat_map { |group| group.fetch('units') }.uniq { |unit| unit.fetch('name') }.each { |unit| queue << unit }
mutex=Mutex.new
workers=Array.new(jobs) do
 Thread.new do
  loop do
   begin;unit=queue.pop(true);rescue ThreadError;break;end
   result=harness.compile(unit)
   mutex.synchronize { units[unit.fetch('name')]=result }
  end
 end
end
workers.each(&:value)

comparisons=groups.map { |group| harness.compare(group.fetch('name'),*group.fetch('units').map { |unit| units.fetch(unit.fetch('name')) }) }
harness_sources=%w[test/gate_stage_equivalence.rb test/support/stage_equivalence.rb].to_h { |path| [path,StageEquivalence.sha(root+'/'+path)] }
receipt={'harness_sources'=>harness_sources,'format'=>2,'scope'=>'all phases use explicitly selected native components; no implicit interpretation', 'producer_identity_sha256'=>StageEquivalence.sha(out+'/producer-identity.json'),'units'=>units,'groups'=>comparisons,'qualified'=>comparisons.none? { |row| row['first_failure'] }}
File.write(out+'/receipt.json',JSON.pretty_generate(receipt))
comparisons.each { |row| puts JSON.generate(row) }
puts "stage_equivalence=#{receipt['qualified'] ? 'PASS' : 'FAIL'} evidence=#{out}"
exit(receipt['qualified'] ? 0 : 1)
