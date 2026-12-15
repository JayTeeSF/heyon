# Analyze artifacts emitted by the production source -> HIR -> SSA MIR -> plan-mir path.
# No constructed IR, rewritten semantic types, or LLVM/native-execution claim.
require 'json'
require 'open3'
require 'digest'
require 'fileutils'
require_relative 'support/real_ir_graph_fixture'

ROOT = File.expand_path('..', __dir__)
DRIVER = File.expand_path(ENV.fetch('FACTS_PIPELINE', NativeHeyDriver.pipeline))
auto_out = !ENV.key?('OUT') || ENV['OUT'].to_s.empty?
OUT = if auto_out
        dir = File.join(ROOT, 'build', 'evidence-out', "source-facts-#{Process.pid}")
        FileUtils.rm_rf(dir)
        dir
      else
        dir = File.expand_path(ENV.fetch('OUT'))
        raise 'fresh output directory required' if File.exist?(dir)
        dir
      end
FileUtils.mkdir_p(OUT)
at_exit { FileUtils.rm_rf(OUT) } if auto_out

def need(ok, message)
  raise message unless ok
end

def interval(a, b = a)
  { 'empty' => false, 'min' => a, 'max' => b }
end

expected = {
  'arithmetic' => interval(7), 'local_chain' => interval(8), 'local_snapshot' => interval(2),
  'branch_merge' => interval(7, 9), 'branch_early_return' => interval(7, 9),
  'branch_nested_local_call' => interval(3, 9), 'while_sum' => interval(0, 20),
  'intermediate_overflow' => interval((1 << 63) - 1), 'huge_exact_integer' => interval(1 << 200),
  'negate_minimum' => interval(1 << 63)
}
names = %w[
  arithmetic boolean float local_chain local_bool local_snapshot dynamic_parameter
  branch_merge while_sum branch_early_return branch_nested_local_call short_circuit
  dynamic_comparison index_unknown bytes_literal range_value intermediate_overflow
  huge_exact_integer negate_minimum
]

MIR_DIR = if ENV.key?('MIR_DIR') && !ENV['MIR_DIR'].to_s.empty?
            File.expand_path(ENV.fetch('MIR_DIR'))
          else
            mdir = File.join(OUT, 'mir-inputs')
            FileUtils.mkdir_p(mdir)
            fix_dir = File.join(ROOT, 'test', 'fixtures', 'compiler', 'real_ir_correction')
            names.each do |name|
              src = File.join(fix_dir, "#{name}.hey")
              hir = File.join(mdir, "#{name}.hir.json")
              mir = File.join(mdir, "#{name}.mir.json")
              _, e1, s1 = Open3.capture3(NativeHeyDriver.clean_env(OUT, DRIVER), DRIVER, 'compile-hir', src, hir, chdir: ROOT)
              raise "compile-hir failed for #{name}: #{e1}" unless s1.success?
              _, e2, s2 = Open3.capture3(NativeHeyDriver.clean_env(OUT, DRIVER), DRIVER, 'lower-mir', hir, mir, chdir: ROOT)
              raise "lower-mir failed for #{name}: #{e2}" unless s2.success?
            end
            mdir
          end

results = names.map do |name|
  input = "#{MIR_DIR}/#{name}.mir.json"
  output = "#{OUT}/#{name}.phys.json"
  _, stderr, status = Open3.capture3(NativeHeyDriver.clean_env(OUT, DRIVER), DRIVER, 'plan-mir', input, output, chdir: ROOT)
  File.write("#{OUT}/#{name}.stderr", stderr)
  row = { name: name, exit: status.exitstatus, passed: false }
  begin
    need(status.success?, stderr)
    mir = JSON.parse(File.read(input))
    facts = JSON.parse(File.read(output)).fetch('facts')
    functions = facts.fetch('functions')
    need(functions.length == mir.fetch('functions').length, 'every source function has facts')
    functions.zip(mir.fetch('functions')).each do |fn, ir|
      need(fn.fetch('target') == ir.fetch('target'), 'analysis preserves function identity')
      need(fn.fetch('ranges').length == ir.fetch('values').length, 'one range fact per SSA value')
      ir.fetch('values').each do |value|
        actual = fn.fetch('representations').fetch(value.fetch('id'))
        range = fn.fetch('ranges').fetch(value.fetch('id'))
        chosen = case value.fetch('type')
                 when mir_type_id('Int')
                   range['min'] && range['max'] && range['min'] >= -(1 << 63) && range['max'] < (1 << 63) ? mir_rep_id('i64') : mir_rep_id('managed_int')
                 when mir_type_id('Bool') then mir_rep_id('bool')
                 when mir_type_id('Float') then mir_rep_id('f64')
                 when mir_type_id('Value') then mir_rep_id('dynamic')
                 else nil
                 end
        need(actual == chosen, 'representation candidate must respect each individual semantic type and proven bounds')
      end
    end
    first = functions.find { |fn| fn.fetch('target') == { 'unit' => 0, 'id' => 0 } }
    need(first, 'source function identity must survive independently of function storage order')
    need(first.fetch('result_range') == expected.fetch(name), 'source result interval mismatch') if expected.key?(name)
    if name == 'intermediate_overflow'
      need(first.fetch('ranges').include?(interval(1 << 63)), 'overflowing intermediate stays exact')
      need(first.fetch('representations').count(mir_rep_id('managed_int')) == 1, 'overflow must not force unrelated values into managed Int')
    elsif name == 'huge_exact_integer'
      need(first.fetch('ranges').include?(interval(1 << 100)), 'large source literal survives every stage exactly')
    elsif name == 'branch_nested_local_call'
      callee = functions.find { |fn| fn.fetch('target') == { 'unit' => 0, 'id' => 1 } }
      need(callee && callee.fetch('result_range') == interval(2), 'callee contributes its return summary')
    elsif name == 'while_sum'
      need(first.fetch('representations').all? { |r| [mir_rep_id('i64'), mir_rep_id('bool')].include?(r) },
           'counted while_sum stays unboxed i64/bool')
    end
    row[:result_range] = first.fetch('result_range')
    row[:representations] = first.fetch('representations').map { |rep| rep || 'unplanned' }.tally
    row[:visits] = facts.fetch('visits')
    row[:passed] = true
  rescue => error
    row[:failure] = error.message
  end
  puts JSON.generate(row)
  row
end
File.write("#{OUT}/results.json", JSON.pretty_generate(binary_sha256: Digest::SHA256.file(DRIVER).hexdigest, scope: 'Source-produced SSA MIR integer analysis via plan-mir facts', cases: results) + "\n")
exit(results.all? { |row| row[:passed] } ? 0 : 1)
