# Physical selection over actual source-produced SSA artifacts.
require 'json'
require 'open3'
require 'digest'
require 'fileutils'
require 'tmpdir'
require_relative 'support/real_ir_graph_fixture'
require_relative 'support/real_ir_physical_checks'
ROOT = File.expand_path('..', __dir__)
driver = File.expand_path(ENV.fetch('PHYSICAL_PIPELINE', NativeHeyDriver.pipeline))
auto_out = !ENV.key?('OUT') || ENV['OUT'].to_s.empty?
out = if auto_out
        Dir.mktmpdir('hey-source-physical-')
      else
        dir = File.expand_path(ENV.fetch('OUT'))
        raise 'fresh output directory required' if File.exist?(dir)
        FileUtils.mkdir_p(dir)
        dir
      end
at_exit { FileUtils.rm_rf(out) } if auto_out
mir_dir = ENV['MIR_DIR']
if mir_dir.nil? || mir_dir.empty?
  mir_dir = File.join(out, 'generated-mir')
  FileUtils.mkdir_p(mir_dir)
  fixture_names = %w[
    local_chain local_bool local_snapshot arithmetic boolean float dynamic_parameter
    branch_merge while_sum branch_early_return branch_nested_local_call short_circuit
    dynamic_comparison index_unknown bytes_literal range_value intermediate_overflow
    huge_exact_integer negate_minimum
  ]
  q = Queue.new
  fixture_names.each { |fn| q << fn }
  4.times { q << nil }
  errs = Queue.new
  Array.new(4) do
    Thread.new do
      while (fname = q.pop)
        src = File.join(ROOT, 'test/fixtures/compiler/real_ir_correction', "#{fname}.hey")
        hir = File.join(mir_dir, "#{fname}.hir.json")
        mir = File.join(mir_dir, "#{fname}.mir.json")
        _, e1, s1 = Open3.capture3(NativeHeyDriver.clean_env(out, driver), driver, 'compile-hir', src, hir, chdir: ROOT)
        errs << "compile-hir #{fname}: #{e1}" unless s1.success?
        next unless s1.success?
        _, e2, s2 = Open3.capture3(NativeHeyDriver.clean_env(out, driver), driver, 'lower-mir', hir, mir, chdir: ROOT)
        errs << "lower-mir #{fname}: #{e2}" unless s2.success?
      end
    end
  end.each(&:join)
  raise errs.pop until errs.empty?
end
unsupported={}
inputs=Dir.glob(mir_dir+'/*.mir.json').sort
raise 'expected the 19 source fixtures' unless inputs.length==19
rows=inputs.map do |input|
  name=File.basename(input,'.mir.json');output=out+'/'+name+'.physical.json'
  _,stderr,status=Open3.capture3(driver,'plan-mir',input,output)
  File.write(out+'/'+name+'.stderr',stderr)
  row={name:name,exit:status.exitstatus,passed:false}
  begin
    if unsupported.key?(name)
      need(!status.success? && stderr.include?(unsupported.fetch(name)) && !File.exist?(output),'unsupported source family must remain an explicit refusal')
      row[:status]='unsupported'
    else
      need(status.success?,stderr)
      original=JSON.parse(File.read(input));physical=JSON.parse(File.read(output));verify_physical(physical)
      need(physical.fetch('source_identity')==original.fetch('source_identity'),'source identity survives physical selection')
      need(physical.fetch('scopes')==original.fetch('scopes'),'lexical scope table survives physical selection')
      need(physical.fetch('functions').map{|fn|fn.fetch('target')}==original.fetch('functions').map{|fn|fn.fetch('target')},'function identities survive physical selection')
      row[:status]='planned'
      row[:conversions]=physical.fetch('functions').sum{|fn|operations(fn).count{|op|op.fetch('op') == MIR_OP['convert']}}
      row[:runtime_operations]=physical.fetch('functions').sum{|fn|operations(fn).count{|op|op.fetch('attributes').fetch('physical')['runtime']}}
    end
    row[:passed]=true
  rescue => error
    row[:failure]=error.message
  end
  puts JSON.generate(row);row
end
File.write(out+'/results.json',JSON.pretty_generate(binary_sha256:Digest::SHA256.file(driver).hexdigest,scope:'Source SSA to selected physical operations; 16 supported fixtures and 3 explicit unsupported families, no ownership/LLVM execution',cases:rows)+"\n")
exit(rows.all?{|row|row[:passed]} ? 0 : 1)
