# frozen_string_literal: true
# =====================================================================================================
# C ABI TYPES: the C toolchain's own typed description of the runtime's C declarations, per target.
# =====================================================================================================
# The single parser for the two clang outputs the typed-gates rulings admit (Coordinator, Nov 6):
#
#   * `clang -target T -Xclang -ast-dump=json -fsyntax-only HEADER`: the declared C types of every runtime
#     function (typedefs desugared by clang itself, records and enums resolved from their declarations);
#   * `clang -target T -dM -E -x c /dev/null`: the target's scalar widths and char signedness.
#
# Never clang's LLVM IR: lowered attributes (sret/byval/signext/zeroext) are NOT read from clang here. They are
# decided by the classification table of the ABI conformance harness and proven behaviourally per shape class.
#
# Output (schema hey-c-abi-types-v1), validated by CAbiTypes.validate! before anyone may read it:
#   { schema, target, sizes: {char,short,int,long,long_long,pointer,float,double,long_double,size_t,wchar_t},
#     char_signed, functions: {name => {result: TYPE, parameters: [TYPE], variadic}}, records: {name => {fields: [TYPE]}} }
#   TYPE = {kind: void|integer|bool|float|pointer|function_pointer|record|enum|array, spelling, bits?, signed?, record?,
#           count?, element?}   (array: record members only)
# Anything clang describes that the table below does not model is refused (exit 70), never guessed.
require 'json'
require 'open3'

module CAbiTypes
  class Refused < StandardError; end

  SCHEMA = 'hey-c-abi-types-v1'
  SIZE_MACROS = {
    'char' => nil, 'short' => '__SIZEOF_SHORT__', 'int' => '__SIZEOF_INT__', 'long' => '__SIZEOF_LONG__',
    'long_long' => '__SIZEOF_LONG_LONG__', 'pointer' => '__SIZEOF_POINTER__', 'float' => '__SIZEOF_FLOAT__',
    'double' => '__SIZEOF_DOUBLE__', 'long_double' => '__SIZEOF_LONG_DOUBLE__', 'size_t' => '__SIZEOF_SIZE_T__',
    'wchar_t' => '__SIZEOF_WCHAR_T__'
  }.freeze
  KINDS = %w[void integer bool float pointer function_pointer record enum array].freeze

  def self.capture(argv)
    out, err, status = Open3.capture3(*argv)
    raise Refused, "#{argv.join(' ')}: #{err.lines.first(5).join}" unless status.success?
    out
  end

  def self.macros(cc, target)
    capture([cc, '-target', target, '-dM', '-E', '-x', 'c', '/dev/null']).lines.each_with_object({}) do |line, table|
      next unless (m = /\A#define (\w+) (.*)\n?\z/.match(line))
      table[m[1]] = m[2]
    end
  end

  def self.sizes(macro)
    SIZE_MACROS.to_h do |name, key|
      next [name, 1] if key.nil?
      value = macro[key] or raise Refused, "target does not define #{key}"
      raise Refused, "#{key} is not an integer: #{value}" unless value.match?(/\A\d+\z/)
      [name, Integer(value, 10)]
    end
  end

  # Builtin spellings clang prints after desugaring, mapped to {width source, signedness}.
  def self.builtin(spelling, sizes, char_signed)
    words = spelling.split
    signed = !words.include?('unsigned')
    core = (words - %w[signed unsigned]).join(' ')
    core = 'int' if core.empty?
    width = case core
            when 'char' then signed = words.include?('signed') || (char_signed && !words.include?('unsigned')); 1
            when 'short', 'short int' then sizes['short']
            when 'int' then sizes['int']
            when 'long', 'long int' then sizes['long']
            when 'long long', 'long long int' then sizes['long_long']
            when '__int128' then 16
            end
    return { 'kind' => 'integer', 'spelling' => spelling, 'bits' => width * 8, 'signed' => signed } if width
    case spelling
    when '_Bool', 'bool' then { 'kind' => 'bool', 'spelling' => spelling, 'bits' => 8, 'signed' => false }
    when 'float' then { 'kind' => 'float', 'spelling' => spelling, 'bits' => sizes['float'] * 8 }
    when 'double' then { 'kind' => 'float', 'spelling' => spelling, 'bits' => sizes['double'] * 8 }
    when 'long double' then { 'kind' => 'float', 'spelling' => spelling, 'bits' => sizes['long_double'] * 8 }
    when 'void' then { 'kind' => 'void', 'spelling' => spelling }
    end
  end

  def self.type_record(type, context)
    spelling = (type['desugaredQualType'] || type.fetch('qualType')).gsub(/\b(const|volatile|restrict|__restrict)\b/, '').squeeze(' ').strip
    return { 'kind' => 'function_pointer', 'spelling' => spelling, 'bits' => context[:sizes]['pointer'] * 8 } if spelling.match?(/\(\*\)\s*\(/)
    # A fixed array is inline storage (only a record member can be one: clang decays an array parameter).
    if (m = /\A(.*\S)\s*\[(\d+)\]\z/.match(spelling))
      return { 'kind' => 'array', 'spelling' => spelling, 'count' => Integer(m[2], 10), 'element' => type_record({ 'qualType' => m[1] }, context) }
    end
    raise Refused, "flexible or unsized array is not modelled: #{spelling}" if spelling.end_with?('[]')
    return { 'kind' => 'pointer', 'spelling' => spelling, 'bits' => context[:sizes]['pointer'] * 8 } if spelling.end_with?('*')
    # A typedef name that clang did not desugar here (a function result is printed as written) resolves
    # through the typedef's own declaration.
    if !context[:typedef_tags]&.key?(spelling) && (aliased = context[:typedefs]&.[](spelling)) && aliased != type
      return type_record(aliased, context)
    end
    if (owned = context[:typedef_tags]&.[](spelling))
      spelling = "#{owned[:tag]} #{spelling}"
    end
    if (m = /\A(struct|union) (\w+)\z/.match(spelling))
      raise Refused, "by-value union #{m[2]} is not modelled" if m[1] == 'union'
      context[:record]&.call(m[2])
      return { 'kind' => 'record', 'spelling' => spelling, 'record' => m[2] }
    end
    raise Refused, "atomic by-value type is not modelled: #{spelling}" if spelling.start_with?('_Atomic(')
    if (m = /\Aenum (\w+)\z/.match(spelling))
      underlying = context[:enums][m[1]] or raise Refused, "enum #{m[1]} has no declaration"
      return { 'kind' => 'enum', 'spelling' => spelling, 'bits' => underlying['bits'], 'signed' => underlying['signed'] }
    end
    builtin(spelling, context[:sizes], context[:char_signed]) || raise(Refused, "unmodelled C type: #{spelling}")
  end

  # flags: extra clang arguments for the parse (for example -nostdlibinc -isystem STUBS for a cross target whose C
  # library is absent; the stubs stand in only for headers the runtime header includes, never for its own types).
  def self.describe(cc:, target:, header:, includes: [], prefix: 'hey_', sysroot: nil, flags: [])
    macro = macros(cc, target)
    size_table = sizes(macro)
    char_signed = !macro.key?('__CHAR_UNSIGNED__')
    ast = JSON.parse(capture([cc, '-target', target, *(sysroot ? ['--sysroot', sysroot] : []), *flags, '-std=c11', '-Xclang', '-ast-dump=json', '-fsyntax-only',
                              *includes.map { |dir| '-I' + dir }, header]))
    raise Refused, 'clang AST root is not a TranslationUnitDecl' unless ast['kind'] == 'TranslationUnitDecl'
    nodes = ast.fetch('inner')
    context = { sizes: size_table, char_signed: char_signed, enums: {}, typedef_tags: {}, typedefs: {} }
    # `typedef enum {..} X;` / `typedef struct {..} X;` declare an anonymous tag owned by the typedef; clang
    # links them by declaration id, and the tag is then known by the typedef's name.
    by_id = nodes.to_h { |node| [node['id'], node] }
    nodes.each do |node|
      next unless node['kind'] == 'TypedefDecl'
      context[:typedefs][node['name']] = node.fetch('type')
      owned = (node['inner'] || []).find { |t| t['kind'] == 'ElaboratedType' }&.dig('ownedTagDecl')
      next unless owned && owned['name'].to_s.empty?
      tag = by_id[owned['id']] or raise Refused, "typedef #{node['name']} owns an undeclared tag"
      tag['name'] = node['name']
      context[:typedef_tags][node['name']] = { tag: tag['kind'] == 'EnumDecl' ? 'enum' : tag.fetch('tagUsed') }
    end
    nodes.each do |node|
      next unless node['kind'] == 'EnumDecl' && node['name']
      fixed = node['fixedUnderlyingType']
      # C11 enums without a fixed type are `int` on every Hey target (clang's own choice is visible in the
      # constants' types; a non-int constant is refused rather than assumed).
      constant_types = (node['inner'] || []).map { |c| c.dig('type', 'qualType') }.uniq
      raise Refused, "enum #{node['name']} constants are not int: #{constant_types}" unless fixed || constant_types.all? { |t| t == 'int' }
      context[:enums][node['name']] = fixed ? type_record(fixed, context) : builtin('int', size_table, char_signed)
    end
    # Only records a runtime function takes or returns BY VALUE are described (recursively through their by-value
    # fields); a record reached only through a pointer has no ABI here.
    declarations = nodes.select { |node| node['kind'] == 'RecordDecl' && node['name'] && node['completeDefinition'] }.to_h { |node| [node['name'], node] }
    records = {}
    describe_record = lambda do |name, node|
      records[name] = :pending
      nested = nil
      fields = []
      (node['inner'] || []).each do |member|
        if member['kind'] == 'RecordDecl' && member['name'].to_s.empty?
          nested = member # an anonymous struct/union member; its FieldDecl follows it
        elsif member['kind'] == 'FieldDecl'
          spelling = member.dig('type', 'qualType').to_s
          if spelling.include?('(unnamed') || spelling.include?('(anonymous')
            raise Refused, "#{name}: unnamed member type without its declaration" unless nested
            inner_name = "#{name}.#{member['name'].to_s.empty? ? 'anonymous' + fields.length.to_s : member['name']}"
            describe_record.call(inner_name, nested)
            fields << { 'kind' => 'record', 'spelling' => "#{nested['tagUsed']} #{inner_name}", 'record' => inner_name }
            nested = nil
          else
            fields << type_record(member.fetch('type'), context)
          end
        end
      end
      records[name] = { 'tag' => node['tagUsed'], 'fields' => fields }
    end
    context[:record] = lambda do |name|
      next if records.key?(name)
      node = declarations[name] or raise Refused, "by-value record #{name} has no complete definition"
      describe_record.call(name, node)
    end
    functions = {}
    nodes.each do |node|
      next unless node['kind'] == 'FunctionDecl' && node['name']&.start_with?(prefix)
      parameters = (node['inner'] || []).select { |p| p['kind'] == 'ParmVarDecl' }.map { |p| type_record(p.fetch('type'), context) }
      result_spelling = node.dig('type', 'qualType')[/\A[^(]*/].strip
      result = type_record({ 'qualType' => result_spelling }, context)
      row = { 'result' => result, 'parameters' => parameters, 'variadic' => node['variadic'] == true }
      raise Refused, "#{node['name']} is declared twice with different types" if functions.key?(node['name']) && functions[node['name']] != row
      functions[node['name']] = row
    end
    describe = { 'schema' => SCHEMA, 'target' => target, 'sizes' => size_table, 'char_signed' => char_signed,
                 'functions' => functions, 'records' => records }
    validate!(describe)
  end

  def self.validate_type!(type, where, records)
    raise Refused, "#{where}: not a type record" unless type.is_a?(Hash) && KINDS.include?(type['kind']) && type['spelling'].is_a?(String)
    case type['kind']
    when 'integer', 'enum' then raise Refused, "#{where}: integer without width/signedness" unless type['bits'].is_a?(Integer) && [true, false].include?(type['signed'])
    when 'float', 'pointer', 'function_pointer', 'bool' then raise Refused, "#{where}: missing width" unless type['bits'].is_a?(Integer)
    when 'record' then raise Refused, "#{where}: by-value record #{type['record']} has no complete definition" unless records.key?(type['record'])
    when 'array'
      raise Refused, "#{where}: array outside a record" unless where.include?('.field')
      raise Refused, "#{where}: array without a count" unless type['count'].is_a?(Integer) && type['count'].positive?
      validate_type!(type['element'], where + '[]', records)
    end
  end

  def self.validate!(record)
    raise Refused, 'wrong schema' unless record['schema'] == SCHEMA
    raise Refused, 'missing target' unless record['target'].is_a?(String) && !record['target'].empty?
    raise Refused, 'size table incomplete' unless SIZE_MACROS.keys.all? { |k| record.dig('sizes', k).is_a?(Integer) }
    raise Refused, 'no functions described' if record['functions'].to_h.empty?
    records = record.fetch('records')
    records.each { |name, r| r.fetch('fields').each_with_index { |t, i| validate_type!(t, "#{name}.field#{i}", records) } }
    record['functions'].each do |name, row|
      validate_type!(row['result'], "#{name} result", records)
      row['parameters'].each_with_index { |t, i| validate_type!(t, "#{name} parameter #{i}", records) }
    end
    record
  end
end

if $PROGRAM_NAME == __FILE__
  cc = ENV.fetch('JYT_LLVM_CC', 'clang')
  target, header, *includes = ARGV
  begin
    raise CAbiTypes::Refused, 'usage: c_abi_types.rb TARGET HEADER [INCLUDE_DIR...]' unless target && header
    puts JSON.pretty_generate(CAbiTypes.describe(cc: cc, target: target, header: header, includes: includes, sysroot: ENV['HEY_ABI_SYSROOT']))
  rescue CAbiTypes::Refused => e
    warn "c_abi_types: REFUSED: #{e.message}"
    exit 70
  end
end
