# frozen_string_literal: true
# Typed boundary controls: unchecked entry facts, callable preconditions, and bank/body disagreement.
require 'json'
require 'fileutils'
root = ARGV.fetch(0)
FileUtils.mkdir_p(root)
def copy(value) = Marshal.load(Marshal.dump(value))
def binding(id) = {unit_id: 0, node_id: id}
def origin = {unit_id: 0, node_id: 0, span: {}}
def parameter(element = nil)
  p = {binding: binding(2), semantic_type: 'Value', mode: 'borrow'}
  p[:element_type] = element if element
  p
end
def target(parts = []) = {kind: 'definition', unit_id: 0, function_id: 0, declaration: binding(1), instance: parts}
def expression(kind, type, fields = {}) = {kind: kind, semantic_type: type, origin: origin}.merge(fields)
def statement(value) = {kind: 'say', origin: origin, semantic_type: value.fetch(:semantic_type), value: value}
def base
  {metadata: {language: 'hey', unit_kind: 'application', source_identity: {path: 'typed-control.jyt', sha256: 'a' * 64}, source_graph_identity: 'b' * 64},
   declarations: [], items: [{kind: 'entry', parameters: [], body: [], semantic_result: 'Value', origin: origin}]}
end
def functions
  m = base
  items = [[], ['IntArray']].map do |parts|
    {kind: 'function', name: 'read_value', target: target(parts), parameters: [parameter(parts.empty? ? nil : 'Int')], semantic_result: 'Value', origin: origin, body: []}
  end
  bank = items.map { |f| f.slice(:target, :parameters, :semantic_result).merge(definition_ref: f[:target]) }
  m[:declarations] = [{kind: 'declaration', target: target, parameters: [parameter], semantic_result: 'Value', semantic_instances: copy(bank)}]
  m[:items] += items
  copy(m)
end
cases = []
add = ->(label, m, error = '') { cases << {label: label, module: m, error: error} }
%w[actor worker entry].each do |kind|
  m = base
  item = {kind: kind, parameters: [parameter], body: [], semantic_result: 'Value', origin: origin}
  unless kind == 'entry'
    item[:target] = {kind: kind, unit_id: 0, declaration_id: 0, declaration: binding(1)}
    m[:items] << item
  else
    m[:items] = [item]
  end
  if kind == 'worker'
    m[:declarations] = [{kind: 'declaration', target: item[:target], parameters: [parameter], semantic_result: 'Value', linkage: 'worker'}]
  end
  add.call("ordinary_#{kind}", copy(m))
  item[:parameters] = [parameter('Int')]
  add.call("forged_#{kind}_element", copy(m), 'non-function parameter carries an unproved element type')
end
m = functions
add.call('matching_instance_banks', copy(m))
# A direct recursive edge passes its proven parameter to the same element-keyed body.
m[:items][2][:body] = [statement(expression('call', 'Value', target: target(['IntArray']), arguments: [expression('name', 'Value', binding: binding(2))]))]
add.call('direct_element_call', copy(m))
# Use an ordinary caller instead, preserving the selected callee's signature and bank.
m = functions
m[:items][1][:body] = [statement(expression('call', 'Value', target: target(['IntArray']), arguments: [expression('name', 'Value', binding: binding(2))]))]
add.call('direct_call_without_element', m, 'call keyed on a list element passes a list without that element fact')
# Generic callback accepts a String list; only the fnref target changes in the mutant.
m = functions
callback = expression('fnref', 'Callable', target: target, reflection: {source: 'read_value', path: 'typed-control.jyt', line: 1})
words = expression('aggregate', 'Value', aggregate: 'list', elements: [expression('literal', 'String', literal: 'string', flavor: 'string', value: 'word')])
m[:items][0][:body] = [statement(expression('dynamic_call', 'Value', callee: callback, arguments: [words]))]
add.call('ordinary_callback_string_list', copy(m))
callback[:target] = target(['IntArray'])
add.call('element_callback_string_list', copy(m), 'function value selects an element-specialized target without an adapter')
# Check each supported element key, including after a scalar slot and before a call-shape record.
%w[IntArray FloatArray BoolArray StringArray].each do |key|
  n = copy(m)
  n[:items][0][:body][0][:value][:callee][:target] = target(['Value', key, {kind: 'call_shape', slots: []}])
  add.call("callback_#{key}_shaped", n, 'function value selects an element-specialized target without an adapter')
end
%w[removed changed added].each do |mutation|
  n = functions
  params = n[:declarations][0][:semantic_instances][mutation == 'added' ? 0 : 1][:parameters]
  if mutation == 'removed'
    params[0].delete(:element_type)
  else
    params[0][:element_type] = mutation == 'added' ? 'Int' : 'String'
  end
  add.call("bank_element_#{mutation}", n, 'semantic instance parameter element type differs from its body')
end
File.write(File.join(root, 'controls.json'), JSON.generate(cases))
