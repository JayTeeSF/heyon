# frozen_string_literal: true
# Which symbols does one compiled function reference? Answered from the OBJECT FILE's own tables, never
# from compiler IR or assembly text (lesson 97): the symbol table gives the function's address range in
# the text section, and the relocation table gives every symbol the code in that range refers to. Calls
# the optimiser inlined leave no relocation, so "the specialised function publishes no owner frame"
# becomes "no relocation inside it names jyt_frame_cleanup_push" -- a fact of the built object.
#
#   ObjectReferences.referenced(object, function)  -> sorted symbol names (platform prefix stripped)
#   ObjectReferences.functions(object)             -> the text-section function symbols with their ranges
#
# Mach-O (darwin) and ELF objects are read through llvm-objdump -t / -r. A function the object does not
# define raises; so does a text section whose relocations cannot be attributed.
require 'open3'
require File.expand_path('observer_link', __dir__)

module ObjectReferences
  class Refused < StandardError; end
  TEXT_SECTIONS = ['__TEXT,__text', '.text'].freeze

  module_function

  def objdump
    @objdump ||= ObserverLink.tool('HEY_LLVM_OBJDUMP', %w[llvm-objdump])
  end

  def capture(*argv)
    out, err, status = Open3.capture3(*argv)
    raise Refused, "#{argv.first(2).join(' ')} failed: #{err.strip}" unless status.success?
    out
  end

  def strip(name, prefix)
    prefix.empty? ? name : name.delete_prefix(prefix)
  end

  # {name => {start:, finish:}} for every function symbol in the text section; `finish` is the next
  # function's start (ELF sizes are used when present), or nil for the last one.
  def functions(object)
    prefix = ObserverLink.prefix(object)
    rows = []
    capture(objdump, '-t', object).each_line do |line|
      # Mach-O: ADDR flags F __TEXT,__text name ; ELF: ADDR flags F .text SIZE name
      next unless (m = line.match(/\A([0-9a-f]{8,16})\s+(\S+)\s+F\s+(\S+)\s+(?:([0-9a-f]{8,16})\s+)?(\S+)\s*\z/))
      next unless TEXT_SECTIONS.include?(m[3])
      rows << { name: strip(m[5], prefix), start: m[1].hex, size: m[4]&.hex, local: m[2].include?('l') }
    end
    raise Refused, "#{object}: no function symbols in its text section" if rows.empty?
    rows.sort_by! { |row| row[:start] }
    table = {}
    rows.each_with_index do |row, index|
      following = rows[(index + 1)..].find { |other| other[:start] > row[:start] }
      finish = row[:size] ? row[:start] + row[:size] : following&.fetch(:start)
      table[row[:name]] = { start: row[:start], finish: finish }
    end
    table
  end

  # Every relocation in the text section: [{offset:, symbol:}].
  def text_relocations(object)
    prefix = ObserverLink.prefix(object)
    relocations = []
    section = nil
    capture(objdump, '-r', object).each_line do |line|
      if (m = line.match(/\ARELOCATION RECORDS FOR \[([^\]]+)\]:/))
        section = m[1]
        next
      end
      next unless section && (section == '__text' || section == '.text' || section == '.rela.text' || section == '.rel.text')
      next unless (m = line.match(/\A([0-9a-f]{8,16})\s+(\S+)\s+(\S+)/))
      value = m[3].sub(/[+-]0x[0-9a-f]+\z/, '')
      relocations << { offset: m[1].hex, symbol: strip(value, prefix) }
    end
    relocations
  end

  # The symbols FUNCTION's code refers to, by relocation, sorted and unique.
  def referenced(object, function)
    range = functions(object).fetch(function) { raise Refused, "#{object}: no function #{function} in its text section" }
    text_relocations(object).select { |r| r[:offset] >= range[:start] && (range[:finish].nil? || r[:offset] < range[:finish]) }
                           .map { |r| r[:symbol] }.uniq.sort
  end
end

if $PROGRAM_NAME == __FILE__
  object, function = ARGV
  begin
    raise ObjectReferences::Refused, 'usage: object_references.rb OBJECT FUNCTION' unless object && function
    puts ObjectReferences.referenced(object, function)
  rescue ObjectReferences::Refused => e
    warn "object_references: REFUSED: #{e.message}"
    exit 70
  end
end
