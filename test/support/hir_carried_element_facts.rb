# frozen_string_literal: true
# The carried-element facts of a decoded HIR module, as rows the controls gate compares with its expectations.
# Input (stdin): the JSON array `hey_ir_query records DUMP` prints (one row per typed record, each with its path).
# Output: one row per function item and one per call made by the entry item, in the expectations.tsv vocabulary
# (test/support/generate_hir_carried_element_controls.rb):
#   item TAB <name> TAB <instance> TAB <v> TAB <elements>
#   call TAB <link> TAB <instance>
require 'json'
rows = JSON.parse(STDIN.read)
by_path = rows.to_h { |row| [row['path'], row] }
instance_of = lambda do |target_path|
  target = by_path[target_path]
  parts = target ? Array(target['instance']).select { |part| part.is_a?(String) } : []
  parts.empty? ? '-' : parts.join(',')
end
out = []
rows.each do |row|
  next unless row['path'] =~ /\Aitems\.\d+\z/
  if row['kind'] == 'function'
    local = rows.find { |r| r['kind'] == 'local' && r['name'] == 'v' && r['path'].start_with?(row['path'] + '.body.') }
    elements = Array(row['parameters']).map { |parameter| parameter['element_type'] || '-' }.join(',')
    out << ['item', row['name'], instance_of.call(row['path'] + '.target'), local ? local['semantic_type'] : '-', elements.empty? ? '-' : elements]
  elsif row['kind'] == 'entry'
    rows.each do |call|
      next unless call['kind'] == 'call' && call['path'].start_with?(row['path'] + '.body.')
      out << ['call', call['link'].to_s, instance_of.call(call['path'] + '.target')]
    end
  end
end
out.sort.each { |row| puts row.join("\t") }
