# Direct tests for HeyIr graph rewrites (replace_uses, insert_before_terminator, split_edge, split_block).
# The rewrite driver is compiled once with the native pipeline product (PIPELINE, default
# build/hey-selfc-pipeline-product); without it the test stops naming the missing executable.
require 'json'
require 'open3'
require 'fileutils'
require_relative 'support/real_ir_graph_fixture'
require_relative 'support/real_ir_physical_checks'
require_relative 'support/native_hey_driver'

require 'tmpdir'
root = File.expand_path('..', __dir__)
pipeline = NativeHeyDriver.pipeline
driver = File.join(root, 'test', 'fixtures', 'compiler', 'real_ir_correction', 'ir_rewrites_driver.hey')
auto_out = !ENV.key?('OUT') || ENV['OUT'].to_s.empty?
out = if auto_out
        Dir.mktmpdir('hey-ir-rewrites-')
      else
        dir = File.expand_path(ENV.fetch('OUT'))
        raise 'fresh output directory required' if File.exist?(dir)
        FileUtils.mkdir_p(dir)
        dir
      end
at_exit { FileUtils.rm_rf(out) } if auto_out
rewrites = NativeHeyDriver.compile(driver, File.join(out, 'ir_rewrites_driver'), work: File.join(out, 'compile'), pipeline: pipeline)

clean_env = ENV.keys.grep(/\A(HEY_|HTGZ_)/).to_h { |k| [k, nil] }.merge(
  'HEY_ROOT' => root,
  'HEY_STDLIB_PATH' => File.join(root, 'stdlib'),
  'HEY_CACHE_HOME' => File.join(out, 'cache')
)

invoke = lambda do |name, action, payload|
  input = File.join(out, "#{name}.in.json")
  output = File.join(out, "#{name}.out.json")
  File.write(input, JSON.generate(payload))
  stdout, stderr, status = Open3.capture3(clean_env, rewrites, action, input, output, chdir: root)
  need(status.success?, "#{name} driver failed: #{stdout}#{stderr}")
  JSON.parse(File.read(output))
end

# 1. replace_uses updates operation operands, terminator operands, edge arguments, and owner provenance, without clobbering definitions.
g = Graph.new(0, 'Int')
old_val = g.int(10)
new_val = g.int(20)
view = g.value('Int')
g.fn[:values][view][:owner] = old_val
g.fn[:blocks][0][:operations] << {op: MIR_OP['unary'], result: view, operands: [old_val], attributes: {operator: 'negate'}, edges: [], origin: nil}
join = g.block(g.new_scope)
phi = g.phi(join, 'Int')
g.edge(0, join, [old_val])
sum = g.binary('add', phi, view, join)
g.ret(sum, join)

res = invoke.call('replace_uses_ok', 'replace_uses', {function: g.fn, from_value: old_val, to_value: new_val})
need(res['ok'] == true, "replace_uses failed: #{res.inspect}")
rewritten = res.fetch('value')
need(rewritten['blocks'][0]['operations'][0]['result'] == old_val, 'replace_uses must preserve original definition')
need(rewritten['blocks'][0]['operations'][2]['operands'] == [new_val], 'replace_uses rewrites operation operands')
need(rewritten['blocks'][0]['terminator']['edges'][0]['arguments'] == [new_val], 'replace_uses rewrites edge arguments')
need(rewritten['values'][view]['owner'] == new_val, 'replace_uses updates owner SSA provenance')
need(rewritten['uses'][old_val] == [], 'old value has zero remaining uses')

# Negative control: out-of-range value id is refused cleanly.
bad_replace = invoke.call('replace_uses_bad', 'replace_uses', {function: g.fn, from_value: old_val, to_value: 999})
need(bad_replace['ok'] == false, 'replace_uses must refuse unknown target value identity')

# 2. insert_before_terminator appends operations before terminator and updates definitions/uses while keeping scope.
g2 = Graph.new(0, 'Int')
nested_scope = g2.new_scope
b1 = g2.block(nested_scope)
a = g2.int(5)
g2.edge(0, b1)
g2.ret(a, b1)
extra = g2.value('Int')
inserted_op = {op: MIR_OP['unary'], result: extra, operands: [a], attributes: {operator: 'negate'}, edges: [], origin: nil}
res2 = invoke.call('insert_ok', 'insert_before_terminator', {function: g2.fn, block_id: b1, operations: [inserted_op]})
need(res2['ok'] == true, "insert_before_terminator failed: #{res2.inspect}")
fn2 = res2.fetch('value')
need(fn2['blocks'][b1]['scope'] == JSON.parse(JSON.generate(nested_scope)), 'insert_before_terminator preserves block scope')
need(fn2['blocks'][b1]['operations'].length == 1 && fn2['definitions'][extra] == {'block' => b1, 'position' => 0}, 'inserted operation indexed before terminator')

# 3. split_edge inserts an adapter block inheriting source block scope and forwards/updates outgoing arguments.
g3 = Graph.new(0, 'Int')
cond = g3.parameter('Bool')
branch_scope = g3.new_scope
src = g3.block(branch_scope)
join3 = g3.block
phi3 = g3.phi(join3, 'Int')
x = g3.int(3, src)
y = g3.int(4, src)
adapted = g3.value('Int')
g3.edge(0, src)
g3.term(src, 'conditional_branch', [cond], [{target: join3, arguments: [x]}, {target: join3, arguments: [y]}])
g3.ret(phi3, join3)
edge_op = {op: MIR_OP['binary'], result: adapted, operands: [x, y], attributes: {operator: 'add'}, edges: [], origin: nil}
res3 = invoke.call('split_edge_ok', 'split_edge', {function: g3.fn, block_id: src, edge_index: 0, operations: [edge_op], outgoing_arguments: [adapted]})
need(res3['ok'] == true, "split_edge failed: #{res3.inspect}")
fn3 = res3.fetch('value')
adapter_id = fn3['blocks'].length - 1
adapter = fn3['blocks'][adapter_id]
need(adapter['scope'] == JSON.parse(JSON.generate(branch_scope)), 'split_edge adapter must inherit source block scope')
need(fn3['blocks'][src]['terminator']['edges'][0] == {'target' => adapter_id, 'arguments' => []}, 'source edge redirected to adapter')
need(adapter['terminator']['edges'][0] == {'target' => join3, 'arguments' => [adapted]}, 'adapter forwards updated arguments to join')
need(fn3['predecessors'][join3].map { |p| p['block'] }.sort == [src, adapter_id].sort, 'predecessor index repaired after split_edge')

# Negative control: invalid edge index refused cleanly.
bad_edge = invoke.call('split_edge_bad', 'split_edge', {function: g3.fn, block_id: src, edge_index: 5, operations: [], outgoing_arguments: nil})
need(bad_edge['ok'] == false, 'split_edge must refuse invalid edge index')

# 4. split_block splits operations at position, preserves lexical scope on both halves, and repairs indices.
g4 = Graph.new(0, 'Int')
body_scope = g4.new_scope
blk = g4.block(body_scope)
g4.edge(0, blk)
v1 = g4.int(2, blk)
v2 = g4.int(3, blk)
v3 = g4.binary('add', v1, v2, blk)
g4.ret(v3, blk)
res4 = invoke.call('split_block_ok', 'split_block', {function: g4.fn, block_id: blk, position: 2})
need(res4['ok'] == true, "split_block failed: #{res4.inspect}")
fn4 = res4.fetch('value')
tail_id = fn4['blocks'].length - 1
need(fn4['blocks'][blk]['scope'] == JSON.parse(JSON.generate(body_scope)) && fn4['blocks'][tail_id]['scope'] == JSON.parse(JSON.generate(body_scope)), 'split_block preserves lexical scope on head and tail')
need(fn4['blocks'][blk]['operations'].length == 2 && fn4['blocks'][tail_id]['operations'].length == 1, 'split_block partitions operations cleanly')
need(fn4['definitions'][v3] == {'block' => tail_id, 'position' => 0}, 'tail definitions reindexed after split_block')

bad_pos = invoke.call('split_block_bad', 'split_block', {function: g4.fn, block_id: blk, position: 99})
need(bad_pos['ok'] == false, 'split_block must refuse out-of-range split position')

puts 'hey_ir_rewrites_test=PASS'
