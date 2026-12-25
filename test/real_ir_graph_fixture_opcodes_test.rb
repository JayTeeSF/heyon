# The graph fixture's MIR opcode table (MIR_OP) must be exactly the structured HeyIr.all_ops() table stdlib/HeyIr.hey
# defines, read without calling cold HeyIr.op_name or branching on diagnostic 'unknown(' strings. A tampered table or
# malformed/non-dense opcode stream must be refused.
#   ruby test/real_ir_graph_fixture_opcodes_test.rb
require 'open3'
require 'tmpdir'
require_relative 'support/real_ir_graph_fixture'

root = File.expand_path('..', __dir__)
driver_src = File.read(HeyIrOpcodes::DRIVER)
fixture_src = File.read(File.join(root, 'test', 'support', 'real_ir_graph_fixture.rb'))
abort 'FAIL opcode_table_driver.hey must not call HeyIr.op_name' if driver_src.include?('op_name')
abort 'FAIL opcode_table_driver.hey must not branch on unknown(' if driver_src.include?('unknown(')
abort 'FAIL real_ir_graph_fixture.rb must not branch on unknown(' if fixture_src.include?('unknown(')

Dir.mktmpdir('heyir-opcodes') do |work|
  descriptors = HeyIrOpcodes.read_descriptors_from_heyir(work)
  heyir = HeyIrOpcodes.descriptors_to_table(descriptors)
  HeyIrOpcodes.check_agreement!(MIR_OP, heyir)
  terms = descriptors.select { |d| d[:terminator] }.map { |d| d[:name] }
  abort "FAIL expected 4 terminators, got #{terms.inspect}" unless terms == %w[branch conditional_branch return fail]
  puts "ok MIR_OP agrees with structured HeyIr.all_ops() (#{heyir.size} opcodes, #{terms.size} terminators)"

  # Verify HeyIr.max_op() and cold HeyIr.op_name(id) stay consistent with HeyIr.all_ops().
  probe_src = File.join(work, 'heyir_consistency_probe.hey')
  File.write(probe_src, <<~HEY)
    import '#{File.join(root, 'stdlib', 'HeyIr.hey')}'

    program
      let ops = HeyIr.all_ops()
      if HeyIr.max_op() != len(ops)
        fail 'max_op disagrees with len(all_ops)'
      end
      for entry in ops
        if HeyIr.op_name(entry.id) != entry.name
          fail 'op_name disagrees with all_ops for ' + entry.name
        end
      end
      says 'consistent'
    end
  HEY
  probe_exe = NativeHeyDriver.compile(probe_src, File.join(work, 'heyir_consistency_probe'), work: work)
  out, err, status = Open3.capture3(NativeHeyDriver.clean_env(work, NativeHeyDriver.pipeline), probe_exe, chdir: root)
  abort "FAIL HeyIr.max_op / op_name consistency probe failed: #{out}#{err}" unless status.success? && out.strip == 'consistent'
  puts 'ok HeyIr.max_op() and HeyIr.op_name() agree with HeyIr.all_ops()'

  tampered = MIR_OP.merge('return' => MIR_OP.fetch('fail'), 'fail' => MIR_OP.fetch('return'))
  begin
    HeyIrOpcodes.check_agreement!(tampered, heyir)
    abort 'FAIL negative control: a table with return and fail swapped was accepted'
  rescue RuntimeError => e
    want = "return: test table #{heyir.fetch('fail')}, HeyIr #{heyir.fetch('return')}"
    abort "FAIL negative control: refusal did not name #{want.inspect}: #{e.message}" unless e.message.include?(want)
    puts "ok negative control refused swapped table: #{e.message}"
  end

  begin
    HeyIrOpcodes.parse("1 constant operation\n3 binary operation\n")
    abort 'FAIL negative control: non-dense opcode ids were accepted'
  rescue RuntimeError => e
    abort "FAIL negative control: expected dense-id refusal, got #{e.message}" unless e.message.include?('dense')
    puts "ok negative control refused non-dense opcode ids: #{e.message}"
  end
end
puts "PASS graph fixture opcode table is HeyIr.all_ops()"
