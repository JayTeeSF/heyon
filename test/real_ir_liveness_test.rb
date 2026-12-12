# Fixed expected sets exercise native Hey liveness; Ruby does not solve dataflow.
# Usage: ruby test/real_ir_liveness_test.rb NATIVE_DRIVER OUTPUT_DIRECTORY
# To inspect fixtures before a coordinated build: --fixtures-only OUTPUT_DIRECTORY
require 'json'
require 'fileutils'
require 'digest'
require 'timeout'
require_relative 'support/real_ir_graph_fixture'

def op(position, before, after)
  {position: position, before: before, after: after}
end
def edge(id, target, arguments, live)
  {edge: id, target: target, arguments: arguments, live: live}
end
def block(id, live_in, live_out, operations, edges = [])
  {id: id, live_in: live_in, live_out: live_out, edges: edges, operations: operations}
end
CASES = {}
def example(name, graph, expected)
  CASES[name] = {function: graph.fn, expected: expected}
end

# Each branch uses a different incoming credit; the branch condition dies here.
g = Graph.new(0, 'Value')
c = g.parameter('Bool'); x = g.parameter('Value'); y = g.parameter('Value')
left = g.block; right = g.block
g.branch(0, c, left, right)
l = g.op(left, 'call', 'Value', [x], target: {unit: 0, id: 90})
r = g.op(right, 'call', 'Value', [y], target: {unit: 0, id: 91})
g.ret(l, left); g.ret(r, right)
example('branch_specific_last_use', g, [
  block(0, [], [1, 2], [op(0, [0, 1, 2], [1, 2])], [edge(0, 1, [], [1]), edge(1, 2, [], [2])]),
  block(1, [1], [], [op(0, [1], [3]), op(1, [3], [])]),
  block(2, [2], [], [op(0, [2], [4]), op(1, [4], [])])
])

# Non-parameter successor uses must survive alongside that edge's arguments.
g = Graph.new(0, 'Value')
c = g.parameter('Bool'); x = g.parameter('Value'); y = g.parameter('Value'); shared = g.parameter('Value')
left = g.block; right = g.block
lp = g.phi(left, 'Value'); rp = g.phi(right, 'Value')
g.term(0, 'conditional_branch', [c], [{target: left, arguments: [x]}, {target: right, arguments: [y]}])
l = g.op(left, 'call', 'Value', [lp, shared], target: {unit: 0, id: 90})
r = g.op(right, 'call', 'Value', [rp, shared], target: {unit: 0, id: 90})
g.ret(l, left); g.ret(r, right)
example('edge_arguments_and_successor_uses', g, [
  block(0, [], [1, 2, 3], [op(0, [0, 1, 2, 3], [1, 2, 3])], [edge(0, 1, [1], [1, 3]), edge(1, 2, [2], [2, 3])]),
  block(1, [3], [], [op(0, [3, 4], [6]), op(1, [6], [])]),
  block(2, [3], [], [op(0, [3, 5], [7]), op(1, [7], [])])
])

g = Graph.new
c = g.parameter('Bool'); initial = g.parameter('Int')
header = g.block; body = g.block; exit_block = g.block
phi = g.phi(header); step = g.int(1, body); next_value = g.binary('add', phi, step, body)
g.edge(0, header, [initial]); g.branch(header, c, body, exit_block)
g.edge(body, header, [next_value]); g.ret(phi, exit_block)
example('loop_phi_and_exit', g, [
  block(0, [], [0, 1], [op(0, [0, 1], [0, 1])], [edge(0, 1, [1], [0, 1])]),
  block(1, [0], [0, 2], [op(0, [0, 2], [0, 2])], [edge(0, 2, [], [0, 2]), edge(1, 3, [], [2])]),
  block(2, [0, 2], [0, 4], [op(0, [0, 2], [0, 2, 3]), op(1, [0, 2, 3], [0, 4]), op(2, [0, 4], [0, 4])], [edge(0, 1, [4], [0, 4])]),
  block(3, [2], [], [op(0, [2], [])])
])

# An unused parameter still receives an edge argument; duplicate raw uses stay.
g = Graph.new(0, 'Value'); x = g.parameter('Value'); join = g.block
p = g.phi(join, 'Value'); unused = g.phi(join, 'Value')
g.edge(0, join, [x, x]); g.ret(p, join)
example('duplicate_edge_arguments_unused_phi', g, [
  block(0, [], [0], [op(0, [0], [0])], [edge(0, 1, [0, 0], [0])]),
  block(1, [], [], [op(0, [1], [])])
])

# Two edges to the same block retain edge identity and do not cross-contaminate.
g = Graph.new(0, 'Value')
c = g.parameter('Bool'); x = g.parameter('Value'); y = g.parameter('Value'); join = g.block
p = g.phi(join, 'Value')
g.term(0, 'conditional_branch', [c], [{target: join, arguments: [x]}, {target: join, arguments: [y]}]); g.ret(p, join)
example('parallel_edges_same_successor', g, [
  block(0, [], [1, 2], [op(0, [0, 1, 2], [1, 2])], [edge(0, 1, [1], [1]), edge(1, 1, [2], [2])]),
  block(1, [], [], [op(0, [3], [])])
])

# Arbitrary attributes are not value uses. Calls may repeat an operand, and
# an unused result dies immediately while a later return keeps its input live.
g = Graph.new(0, 'Value'); x = g.parameter('Value'); y = g.parameter('Value')
unused = g.op(0, 'constant', 'Int', [], value: 1)
r = g.op(0, 'call', 'Value', [x, x], target: {unit: 0, id: 1}, misleading_value: 2)
g.ret(y)
example('call_return_operands_and_unused_results', g, [
  block(0, [], [], [op(0, [0, 1], [0, 1]), op(1, [0, 1], [1]), op(2, [1], [])])
])

# A disconnected, locally valid component is analyzed without assuming all
# blocks are reachable from entry. It must not wake unrelated entry blocks.
g = Graph.new
x = g.int(7); g.ret(x)
dead = g.block; y = g.int(9, dead); g.ret(y, dead)
example('disconnected_valid_component', g, [
  block(0, [], [], [op(0, [], [0]), op(1, [0], [])]),
  block(1, [], [], [op(0, [], [1]), op(1, [1], [])])
])

# Reverse block numbering requires a second visit to the predecessor, with no
# global sweep. Twelve value IDs make numeric sorting observable (2 before 10).
g = Graph.new(0, 'Value')
12.times { g.parameter('Value') }
sink = g.block; middle = g.block
g.edge(0, middle); g.edge(middle, sink)
r = g.op(sink, 'call', 'Value', [10, 2], target: {unit: 0, id: 90}); g.ret(r, sink)
example('reordered_chain_numeric_sort', g, [
  block(0, [], [2, 10], [op(0, [2, 10], [2, 10])], [edge(0, 2, [], [2, 10])]),
  block(1, [2, 10], [], [op(0, [2, 10], [12]), op(1, [12], [])]),
  block(2, [2, 10], [2, 10], [op(0, [2, 10], [2, 10])], [edge(0, 1, [], [2, 10])])
])

if ARGV.empty?
  require 'tmpdir'
  out = Dir.mktmpdir('hey-liveness-')
  at_exit { FileUtils.rm_rf(out) }
  fixtures_only = false
  driver = NativeHeyDriver.compile(
    File.expand_path('fixtures/compiler/real_ir_correction/liveness_driver.jyt', __dir__),
    File.join(out, 'liveness_driver'),
    work: File.join(out, 'driver-build')
  )
else
  abort 'usage: ruby test/real_ir_liveness_test.rb NATIVE_DRIVER OUTPUT_DIRECTORY' unless ARGV.length == 2
  fixtures_only = ARGV[0] == '--fixtures-only'
  driver = File.expand_path(ARGV[0]) unless fixtures_only
  out = File.expand_path(ARGV[1])
  abort "output directory already exists: #{out}" if File.exist?(out)
  abort "driver is not executable: #{driver}" unless fixtures_only || File.executable?(driver)
  FileUtils.mkdir_p(out)
end
CASES.each do |name, fixture|
  File.write("#{out}/#{name}.function.json", JSON.pretty_generate(fixture[:function]) + "\n")
  File.write("#{out}/#{name}.expected.json", JSON.pretty_generate(fixture[:expected]) + "\n")
end
if fixtures_only
  puts "Wrote #{CASES.length} fixed-expectation fixtures; native tests not run."
  exit 0
end

results = CASES.map do |name, fixture|
  row = {name: name, passed: false}
  begin
    pid = Process.spawn(driver, "#{out}/#{name}.function.json", "#{out}/#{name}.result.json", out: "#{out}/#{name}.stdout", err: "#{out}/#{name}.stderr")
    begin
      _, status = Timeout.timeout(15) { Process.wait2(pid) }
    rescue Timeout::Error
      Process.kill('KILL', pid)
      Process.wait(pid)
      raise 'native liveness did not converge'
    end
    raise File.read("#{out}/#{name}.stderr") unless status.success?
    result = JSON.parse(File.read("#{out}/#{name}.result.json"))
    raise "analysis failed: #{result}" unless result.fetch('ok')
    analysis = result.fetch('value')
    expected = JSON.parse(JSON.generate(fixture.fetch(:expected)))
    raise "expected #{expected.inspect}; got #{analysis['blocks'].inspect}" unless analysis.fetch('blocks') == expected
    row[:visits] = analysis.fetch('visits')
    row[:passed] = true
  rescue => error
    row[:failure] = error.message
  end
  puts JSON.generate(row)
  row
end
File.write("#{out}/results.json", JSON.pretty_generate(scope: 'Native Hey SSA liveness only; no ownership insertion', driver_sha256: Digest::SHA256.file(driver).hexdigest, cases: results) + "\n")
exit(results.all? { |row| row[:passed] } ? 0 : 1)
