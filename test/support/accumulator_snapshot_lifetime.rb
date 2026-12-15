# Test-only LLVM def-use checks; the selected MIR binding and ownership fact
# authorize the assertion and the one omitted-retirement falsifier.
module AccumulatorSnapshotLifetime
  class Error < StandardError; end

  # symbol: the native definition the MIR link plan names for the passed fixture function.
  def self.inspect_print(llvm, fact, symbol: 'hey_fn_passed')
    binding = fact.fetch('binding')
    unless fact['ok'] == true && binding.match?(/\Ab\d+\z/) && fact['source_storage'] == 'boxed-string-accumulator' &&
        fact['raw_readout_conversion'] == 'copy-to-raw-string' && fact['raw_readout_ownership'] == 'owned'
      raise Error, 'MIR must declare an owned raw snapshot of the selected accumulator binding'
    end
    bodies = llvm.to_enum(:scan, /^define i64 @#{Regexp.escape(symbol)}\([^\n]*\) \{\n.*?^\}/m).map { Regexp.last_match }
    raise Error, 'expected exactly one passed fixture function' unless bodies.size == 1
    body = bodies.fetch(0)
    lines = body[0].lines.map(&:chomp)
    loads = {}
    snapshots = []
    cleanup = []
    lines.each_with_index do |line, index|
      load = line.match(/^  (%t\d+) = load ptr, ptr %#{Regexp.escape(binding)}\.obj$/)
      loads[load[1]] = index if load
      copy = line.match(/^  (%t\d+) = call ptr @hey_llvm_string_acc_cstr\(ptr (%t\d+)\)$/)
      snapshots << [index, copy[1]] if copy && loads.key?(copy[2])
      release = line.match(/^  call void @hey_llvm_release_value_ptr\(ptr (%t\d+)\)$/)
      cleanup << index if release && loads.key?(release[1])
    end
    raise Error, 'expected exactly one owned readout from the selected accumulator' unless snapshots.size == 1
    readout, snapshot = snapshots.fetch(0)
    prints = lines.each_index.select { |i| lines[i] == "  call i32 (ptr, ...) @printf(ptr @.fmt_str, ptr #{snapshot})" }
    retirement_line = "  call void @hey_llvm_release_string_ptr(ptr #{snapshot})"
    retirements = lines.each_index.select { |i| lines[i] == retirement_line }
    unless prints.size == 1 && retirements.size == 1 && cleanup.size == 1 &&
        readout < prints[0] && prints[0] < retirements[0] && retirements[0] < cleanup[0]
      raise Error, 'owned print snapshot must be retired exactly once after use and before accumulator cleanup'
    end
    {binding: binding, snapshot: snapshot, readout: readout, print: prints[0], retirement: retirements[0],
      box_cleanup: cleanup[0], offset: body.begin(0), removed_line: retirement_line + "\n"}
  rescue KeyError, NoMethodError => error
    raise Error, "invalid MIR snapshot fact: #{error.message}"
  end

  def self.remove_retirement(llvm, fact, symbol: 'hey_fn_passed')
    evidence = inspect_print(llvm, fact, symbol: symbol)
    start = evidence.fetch(:offset)
    function_lines = llvm[start..].lines
    index = evidence.fetch(:retirement)
    raise Error, 'retirement mutation anchor changed' unless function_lines[index] == evidence.fetch(:removed_line)
    function_lines.delete_at(index)
    [llvm[0...start] + function_lines.join, evidence]
  end
end
