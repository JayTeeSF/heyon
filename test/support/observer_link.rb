# frozen_string_literal: true
# =====================================================================================================
# OBSERVER LINK: symbol-level instrumentation of COMPILED OBJECTS, never of generated code text.
# =====================================================================================================
# A gate that must watch, withdraw or fault a runtime call does it at link time:
#
#   * redefine: `llvm-objcopy --redefine-sym FROM=TO` on the compiled program object, so every reference the
#     encoder emitted to FROM binds to a test observer's TO instead (the observer .o is linked beside it and
#     may forward to the real FROM). Only REFERENCES are retargeted: FROM must be undefined (U) in the input.
#   * weaken: `llvm-objcopy --weaken-symbol SYM` on a RUNTIME C object, so a fault provider's strong SYM wins at
#     link. Runtime C bodies are never inlined into Hey code, so this reaches every call. A Hey definition is
#     NEVER weakened or renamed here (coordinator ruling, Nov 6): a Hey-side fault is a source-level fault.
#
# Both operations are checked on the object's own symbol table (nm) before and after: llvm-objcopy silently
# ignores a symbol it does not find, so an unchecked rename would leave the gate green while observing nothing.
#
# Library: ObserverLink.redefine(input, output, {'hey_x' => 'gate_observe_hey_x'})
#          ObserverLink.weaken(input, output, ['hey_x'])
# CLI:     ruby test/support/observer_link.rb redefine IN.o OUT.o FROM=TO [FROM=TO...]
#          ruby test/support/observer_link.rb weaken IN.o OUT.o SYM [SYM...]
#          ruby test/support/observer_link.rb symbols IN.o           (prints "type name" per external symbol)
# Names are C names; the object format's global prefix (Mach-O `_`) is applied from the object header.
require 'open3'

module ObserverLink
  class Refused < StandardError; end

  C_NAME = /\A[A-Za-z_][A-Za-z0-9_]*\z/

  def self.tool(env_name, names)
    explicit = ENV[env_name]
    return explicit if explicit && !explicit.empty?
    names.each do |name|
      found, _err, status = Open3.capture3('sh', '-c', 'command -v "$1"', 'sh', name)
      return found.strip if status.success? && !found.strip.empty?
    end
    names.each do |name|
      found, _err, status = Open3.capture3('xcrun', '--find', name) rescue next
      return found.strip if status.success? && !found.strip.empty?
    end
    Dir.glob('/opt/homebrew/opt/llvm{,@[0-9]*}/bin/' + names.first).max_by { |p| p[/@(\d+)/, 1].to_i.then { |v| p.include?('@') ? v : 1000 } } ||
      raise(Refused, "#{names.first} is required (set #{env_name})")
  end

  def self.objcopy = @objcopy ||= tool('HEY_LLVM_OBJCOPY', %w[llvm-objcopy])
  def self.nm = @nm ||= tool('JYT_LLVM_NM', %w[llvm-nm])

  # The object header names the format; Mach-O C symbols carry a leading underscore, ELF and COFF-x64 do not.
  def self.prefix(object)
    magic = File.binread(object, 4).unpack1('N')
    case magic
    when 0xfeedfacf, 0xcffaedfe, 0xfeedface, 0xcefaedfe then '_'
    when 0x7f454c46 then ''
    else raise Refused, "#{object}: unrecognised object format (magic #{format('%08x', magic)})"
    end
  end

  def self.capture(*argv)
    out, err, status = Open3.capture3(*argv)
    raise Refused, "#{argv.join(' ')}: #{err}#{out}" unless status.success?
    out
  end

  # External symbol table: {c_name => nm type letter}; 'U' = undefined reference.
  def self.symbols(object)
    pre = prefix(object)
    capture(nm, '-P', '-g', object).lines.each_with_object({}) do |line, table|
      name, type = line.split
      next unless name && type
      next if name.end_with?(':') # archive member headers
      next unless pre.empty? || name.start_with?(pre)
      table[name.delete_prefix(pre)] = type
    end
  end

  # Mach-O `nm -P` does not mark weak definitions; the darwin listing does.
  def self.weak?(object, name)
    pre = prefix(object)
    if pre == '_'
      capture(nm, '-m', '-g', object).lines.any? { |line| line.split.last == pre + name && line.include?('weak external') }
    else
      %w[W V].include?(symbols(object)[name])
    end
  end

  def self.check_names(names)
    names.each { |name| raise Refused, "not a C symbol name: #{name.inspect}" unless name.match?(C_NAME) }
  end

  def self.redefine(input, output, mapping)
    raise Refused, 'redefine: empty mapping' if mapping.empty?
    check_names(mapping.keys + mapping.values)
    before = symbols(input)
    mapping.each do |from, to|
      raise Refused, "redefine: #{from} is not referenced by #{input} (no U entry): the observer would see nothing" unless before[from] == 'U'
      raise Refused, "redefine: #{to} already exists in #{input}" if before.key?(to)
    end
    pre = prefix(input)
    capture(objcopy, *mapping.flat_map { |from, to| ['--redefine-sym', "#{pre}#{from}=#{pre}#{to}"] }, input, output)
    after = symbols(output)
    mapping.each do |from, to|
      raise Refused, "redefine: #{from} still present in #{output}" if after.key?(from)
      raise Refused, "redefine: #{to} is not an undefined reference in #{output}" unless after[to] == 'U'
    end
    output
  end

  def self.weaken(input, output, names)
    raise Refused, 'weaken: no symbols' if names.empty?
    check_names(names)
    before = symbols(input)
    names.each do |name|
      raise Refused, "weaken: #{name} is not a strong definition in #{input}" unless before[name] && before[name] != 'U' && !weak?(input, name)
    end
    pre = prefix(input)
    capture(objcopy, *names.flat_map { |name| ['--weaken-symbol', pre + name] }, input, output)
    names.each { |name| raise Refused, "weaken: #{name} is not weak in #{output}" unless weak?(output, name) }
    output
  end
end

if $PROGRAM_NAME == __FILE__
  verb, input, output, *rest = ARGV
  begin
    case verb
    when 'redefine'
      raise ObserverLink::Refused, 'usage: redefine IN OUT FROM=TO...' unless output && !rest.empty?
      ObserverLink.redefine(input, output, rest.to_h { |pair| pair.split('=', 2).tap { |p| raise ObserverLink::Refused, "bad pair #{pair}" unless p.length == 2 } })
    when 'weaken'
      raise ObserverLink::Refused, 'usage: weaken IN OUT SYM...' unless output && !rest.empty?
      ObserverLink.weaken(input, output, rest)
    when 'symbols'
      ObserverLink.symbols(input).sort.each { |name, type| puts "#{type} #{name}" }
    else
      raise ObserverLink::Refused, 'usage: observer_link.rb redefine|weaken|symbols ...'
    end
  rescue ObserverLink::Refused => e
    warn "observer_link: REFUSED: #{e.message}"
    exit 70
  end
end
