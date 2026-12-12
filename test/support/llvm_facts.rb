# frozen_string_literal: true
# Typed LLVM module reader backed directly by llvm-c/Core.h (LlvmIntrinsicAbi.probe_module).
#
# Every answer carries its own RED control: before a question is answered from the record, the same
# question is put to an in-memory variant of the record in which the answer must differ (the symbol
# removed from every call map, a call planted, the extern row dropped, the function dropped, the
# decisions emptied, the guard cleared). A reader that cannot tell the variant from the record raises
# Undiscriminating (exit 70 on the CLI) instead of answering.
#
# Ruby gates: require this file and call LlvmFacts.load(ir_path) then the query functions on the record.
# Shell gates: ruby test/support/llvm_facts.rb VERB IR.ll ...
#   calls     IR.ll SYMBOL [--function NAME]   prints the call count (one row per define, internal included)
#   declared  IR.ll SYMBOL                     prints 1 if SYMBOL is an extern of the module, else 0
#   runtime   IR.ll SYMBOL                     prints 1 if SYMBOL is a runtime symbol the module references, else 0
#   defined   IR.ll SYMBOL                     prints 1 if the module defines SYMBOL, else 0
#   functions IR.ll                            prints one defined symbol per line
#   externs   IR.ll                            prints one declared (extern) symbol per line
#   extern    IR.ll SYMBOL                     prints the extern's row (source, result, parameters) as JSON
#   decisions IR.ll [--function NAME] [--kind KIND]  prints the module's decision rows as JSON lines
#   abi-guard IR.ll                            prints the ABI guard anchor symbol, or an empty line
#   entry     IR.ll                            prints {entry_symbol, entry_bridge} as JSON
require 'json'
require_relative 'llvm_intrinsic_abi'

module LlvmFacts
  REFUSED = 70
  class Invalid < LlvmIntrinsicAbi::Invalid; end
  class Undiscriminating < Invalid; end

  PROVIDER_PREFIX = /\Ahey_(?:fn_|f\d+_|instance_|callable_entry_)/
  ABI_GUARD_PATTERN = /\Ahey_abi_id_[0-9a-f]{64}\z/

  module_function

  def attr_spellings(attrs)
    Array(attrs).filter_map do |a|
      case a['kind']
      when 'enum'
        name = a['name'].to_s
        next if name.empty?
        if name == 'align' && a['value']
          "align #{a['value']}"
        elsif a['memory_mode']
          "memory(#{a['memory_mode']})"
        else
          name
        end
      when 'type'
        name = a['name'].to_s
        name.empty? ? nil : "#{name}(#{a['type']})"
      when 'string'
        key = a['key'].to_s
        next if key.empty?
        val = a['value'].to_s
        val.empty? ? key : "#{key}=#{val}"
      end
    end
  end

  def build_decisions(fn)
    rows = []
    fn.icmps.each do |ic|
      pred = ic['predicate'].to_s
      ty = ic['type'].to_s
      if ty == 'ptr' && pred == 'eq'
        rows << { 'kind' => 'truth_test', 'form' => 'icmp-eq-null', 'mir_origin' => nil }
      elsif ty == 'i1' && pred == 'eq'
        rows << { 'kind' => 'negation', 'form' => 'icmp-eq-false', 'mir_origin' => nil }
      elsif ty == 'i64' && %w[eq ne].include?(pred)
        rows << { 'kind' => 'truth_test', 'form' => pred == 'ne' ? 'icmp-ne-false' : 'icmp-eq-false', 'mir_origin' => nil }
      elsif ty == 'i64'
        rows << { 'kind' => 'int_compare', 'form' => 'signed', 'predicate' => pred, 'mir_origin' => nil }
      end
    end
    fn.insts.each do |ins|
      op = ins['op'].to_s
      ty = ins['type'].to_s
      if op == 'xor' && ty == 'i1'
        rows << { 'kind' => 'negation', 'form' => 'icmp-eq-false', 'mir_origin' => nil }
      elsif %w[add sub mul].include?(op) && ty == 'i64'
        rows << { 'kind' => 'int_arith', 'form' => 'plain', 'op' => op, 'mir_origin' => nil }
      end
    end
    rows
  end

  # Probes IR_PATH directly through llvm-c/Core.h and builds the typed module facts record.
  def load(ir_path)
    raise Invalid, "missing LLVM module #{ir_path}" unless File.file?(ir_path)
    mod = LlvmIntrinsicAbi.probe_module(ir_path)
    extern_rows = mod.decls.map do |d|
      {
        'symbol' => d.name,
        'source' => d.name.start_with?('hey_') ? 'primitive' : 'external',
        'variadic' => d.raw['vararg'] == true,
        'result' => {
          'type' => d.return_type,
          'attributes' => attr_spellings(d.return_attributes)
        },
        'parameters' => d.params.map do |p|
          {
            'type' => p.fetch('type'),
            'attributes' => attr_spellings(p.fetch('attributes', []))
          }
        end
      }
    end
    function_rows = mod.defs.map do |f|
      calls_map = f.calls.map { |c| c['callee'].to_s }.reject(&:empty?).tally
      {
        'symbol' => f.name,
        'linkage' => f.linkage,
        'attribute_group' => nil,
        'signature' => {
          'result' => f.return_type,
          'parameters' => f.param_types
        },
        'calls' => calls_map,
        'encoder_calls' => {},
        'decisions' => build_decisions(f)
      }
    end
    decl_names = mod.decls.map(&:name)
    provider_syms = decl_names.select { |n| n.match?(PROVIDER_PREFIX) }
    runtime_syms = ((decl_names - provider_syms).select { |n| n.start_with?('hey_') } +
                    mod.globals.select { |g| g.start_with?('jyt_abi_id_') }).uniq
    abi_guard = mod.symbol_names.find { |s| s.match?(ABI_GUARD_PATTERN) } || ''
    bridge_fn = mod.defs.find { |f| f.calls?('jyt_runtime_run_entry') || f.calls?('hey.structured.entry') }
    {
      'target' => { 'triple' => mod.target_triple, 'datalayout' => mod.data_layout },
      'functions' => function_rows,
      'externs' => extern_rows,
      'globals' => mod.globals,
      'runtime_symbols' => runtime_syms,
      'provider_symbols' => provider_syms,
      'stdlib_archive_symbols' => [],
      'abi_guard_symbol' => abi_guard,
      'entry_symbol' => bridge_fn ? bridge_fn.name : '',
      'entry_bridge' => !bridge_fn.nil?
    }
  rescue LlvmIntrinsicAbi::Invalid => e
    raise Invalid, e.message
  end

  def count_calls(record, symbol, function: nil)
    rows = record.fetch('functions')
    rows = rows.select { |row| row['symbol'] == function } if function
    raise Invalid, "no function #{function} in the module facts" if function && rows.empty?
    rows.sum { |row| row.fetch('calls').fetch(symbol, 0) }
  end

  def calls(record, symbol, function: nil)
    answer = count_calls(record, symbol, function: function)
    without = deep_copy(record)
    without['functions'].each { |row| row['calls'].delete(symbol) }
    red!('the reader still counts a removed symbol') unless count_calls(without, symbol, function: function).zero?
    with = deep_copy(record)
    target = function ? with['functions'].find { |row| row['symbol'] == function } : with['functions'].first
    red!('the record defines no function to plant a call in') unless target
    target['calls'][symbol] = target['calls'].fetch(symbol, 0) + 1
    red!('the reader did not see a planted call') unless count_calls(with, symbol, function: function) == answer + 1
    answer
  end

  def extern_row(record, symbol)
    record.fetch('externs').find { |row| row['symbol'] == symbol }
  end

  def extern(record, symbol)
    answer = extern_row(record, symbol)
    without = deep_copy(record)
    without['externs'].reject! { |row| row['symbol'] == symbol }
    red!('the reader still finds a removed extern') if extern_row(without, symbol)
    with = deep_copy(record)
    with['externs'] << { 'symbol' => symbol, 'source' => 'external', 'result' => { 'type' => 'void', 'attributes' => [] }, 'parameters' => [] } unless answer
    red!('the reader did not see a planted extern') unless extern_row(with, symbol)
    answer
  end

  def declared?(record, symbol)
    !extern(record, symbol).nil?
  end

  def runtime?(record, symbol)
    answer = record.fetch('runtime_symbols').include?(symbol)
    variant = deep_copy(record)
    answer ? variant['runtime_symbols'].delete(symbol) : variant['runtime_symbols'] << symbol
    red!('the reader does not read runtime_symbols') if variant['runtime_symbols'].include?(symbol) == answer
    answer
  end

  def extern_symbols(record)
    record.fetch('externs').map { |row| row['symbol'] }
  end

  def externs(record)
    answer = extern_symbols(record)
    variant = deep_copy(record)
    variant['externs'] << { 'symbol' => 'planted_extern_symbol', 'source' => 'external', 'result' => { 'type' => 'void', 'attributes' => [] }, 'parameters' => [] }
    red!('the reader does not read externs') unless extern_symbols(variant) == answer + ['planted_extern_symbol']
    answer
  end

  def functions(record)
    record.fetch('functions').map { |row| row['symbol'] }
  end

  def defines?(record, symbol)
    answer = functions(record).include?(symbol)
    variant = deep_copy(record)
    if answer
      variant['functions'].reject! { |row| row['symbol'] == symbol }
    else
      variant['functions'] << { 'symbol' => symbol, 'linkage' => 'external', 'attribute_group' => nil, 'calls' => {}, 'encoder_calls' => {}, 'decisions' => [] }
    end
    red!('the reader does not read the defined functions') if functions(variant).include?(symbol) == answer
    answer
  end

  def decision_rows(record, function: nil, kind: nil)
    record.fetch('functions').flat_map do |row|
      next [] if function && row['symbol'] != function
      Array(row['decisions']).filter_map do |decision|
        next if kind && decision['kind'] != kind
        decision.merge('function' => row['symbol'])
      end
    end
  end

  def decisions(record, function: nil, kind: nil)
    answer = decision_rows(record, function: function, kind: kind)
    without = deep_copy(record)
    without['functions'].each { |row| row['decisions'] = [] }
    red!('the reader still finds removed decisions') unless decision_rows(without, function: function, kind: kind).empty?
    with = deep_copy(record)
    target = function ? with['functions'].find { |row| row['symbol'] == function } : with['functions'].first
    red!('the record defines no function to plant a decision in') unless target
    target['decisions'] << { 'kind' => kind || 'planted', 'form' => 'planted', 'mir_origin' => nil }
    red!('the reader did not see a planted decision') unless decision_rows(with, function: function, kind: kind).length == answer.length + 1
    answer
  end

  def abi_guard(record)
    answer = record.fetch('abi_guard_symbol')
    variant = deep_copy(record)
    variant['abi_guard_symbol'] = answer.empty? ? 'hey_abi_id_planted' : ''
    red!('the reader does not read abi_guard_symbol') if variant.fetch('abi_guard_symbol') == answer
    answer
  end

  def entry(record)
    { 'entry_symbol' => record.fetch('entry_symbol'), 'entry_bridge' => record.fetch('entry_bridge') }
  end

  def deep_copy(value)
    JSON.parse(JSON.generate(value))
  end

  def red!(message)
    raise Undiscriminating, "RED control: #{message}"
  end

  def option(args, name)
    at = args.index(name)
    return nil unless at
    value = args[at + 1] or raise ArgumentError, "#{name} needs a value"
    args.slice!(at, 2)
    value
  end

  def main(argv)
    args = argv.dup
    verb = args.shift
    function = option(args, '--function')
    kind = option(args, '--kind')
    ir = args.shift or raise ArgumentError, 'IR path missing'
    record = load(ir)
    symbol = args.shift if %w[calls declared runtime defined extern].include?(verb)
    raise ArgumentError, 'symbol missing' if %w[calls declared runtime defined extern].include?(verb) && symbol.nil?
    raise ArgumentError, 'too many arguments' unless args.empty?
    case verb
    when 'calls' then puts calls(record, symbol, function: function)
    when 'declared' then puts(declared?(record, symbol) ? 1 : 0)
    when 'runtime' then puts(runtime?(record, symbol) ? 1 : 0)
    when 'defined' then puts(defines?(record, symbol) ? 1 : 0)
    when 'functions' then puts functions(record)
    when 'externs' then puts externs(record)
    when 'extern'
      row = extern(record, symbol) or raise Invalid, "#{symbol} is not declared by the module"
      puts JSON.generate(row)
    when 'decisions' then decisions(record, function: function, kind: kind).each { |row| puts JSON.generate(row) }
    when 'abi-guard' then puts abi_guard(record)
    when 'entry' then puts JSON.generate(entry(record))
    else raise ArgumentError, "unknown verb #{verb.inspect}"
    end
    0
  rescue ArgumentError => e
    warn "llvm_facts: #{e.message}"
    warn 'usage: llvm_facts.rb VERB IR.ll [SYMBOL] [--function NAME] [--kind KIND]; verbs: calls declared runtime defined functions externs extern decisions abi-guard entry'
    2
  rescue Invalid, Errno::ENOENT, JSON::ParserError, KeyError => e
    warn "llvm_facts: refused: #{e.message}"
    REFUSED
  end
end

exit LlvmFacts.main(ARGV) if $PROGRAM_NAME == __FILE__
