# frozen_string_literal: true
# Inputs for the native, resolver-authorized carried-proof gate.
#
# cases.tsv rows: label, reader item name, expected table. The table lists, for every HIR function item of
# that name, its target.instance (comma-joined, `[]` when empty) and the semantic_type of its local `v`
# (`none` when the item has no such local), as `instance=type` pairs sorted and joined by `;`. `-` means
# the case has no such item (the gate still requires that no item types v Int). Per-instance keying
# (ruling of Nov 6: retire-stage0 and the Coordinator): a callee reached with an element-typed list gets
# its own item whose instance names the element array (IntArray, StringArray, ...); the generic `[]`
# body keeps v as Value.
require 'fileutils'
root = ARGV.fetch(0)
FileUtils.mkdir_p(root)
reader = <<~HEY
  fn read_value(xs)
    let v = xs[0]
    return v
  end
  fn forward(xs, n)
    if n == 0
      return read_value(xs)
    end
    return forward(xs, n - 1)
  end
HEY
prefix = "program\n  let numbers = []\n  set numbers = push(numbers, 7)\n"
cases = {
  'positive' => [reader + prefix + "  says forward(numbers, 2)\nend\n", 'read_value', 'IntArray=Int'],
  'bad_entry' => [reader + "program\n  let words = []\n  set words = push(words, 'bad')\n  says forward(words, 2)\nend\n", 'read_value', 'StringArray=String'],
  'one_bad_call' => [reader + prefix + "  let words = []\n  set words = push(words, 'bad')\n  says forward(numbers, 2)\n  says forward(words, 2)\nend\n", 'read_value', 'IntArray=Int;StringArray=String'],
  'function_value' => [reader + prefix + "  let callback = read_value\n  says forward(numbers, 2)\n  says callback(numbers)\nend\n", 'read_value', 'IntArray=Int;[]=Value'],
  'quoted_marker' => [reader + prefix + "  says 'call @t0.0 read_value(words)'\n  says forward(numbers, 2)\nend\n", 'read_value', 'IntArray=Int'],
  'nested_calls' => [reader + prefix + "  says read_value(numbers) + forward(numbers, 2)\nend\n", 'read_value', 'IntArray=Int'],
  'no_call' => [reader.split('fn forward').first + "program\n  says 0\nend\n", 'read_value', '-'],
  'receiver' => ["fn read_slot(xs)\n  let v = xs[0]\n  return v\nend\n" + prefix + "  says numbers.read_slot()\nend\n", 'read_slot', 'IntArray=Int'],
  'qualified' => ["module IndexedReader\n  fn read_slot(xs)\n    let v = xs[0]\n    return v\n  end\nend\n" + prefix + "  says IndexedReader.read_slot(numbers)\nend\n", 'IndexedReader__read_slot', 'IntArray=Int'],
  'shadowed_binder' => ["fn read_value(xs)\n  says xs\n  for xs in [['word']]\n    let v = xs[0]\n    says v\n  end\n  return 0\nend\n" + prefix + "  says read_value(numbers)\nend\n", 'read_value', 'IntArray=Value'],
  # The original unused parameter stays generic; the loop binding is distinct.
  'unused_shadowed_binder' => ["fn read_value(xs)\n  for xs in [['word']]\n    let v = xs[0]\n    says v\n  end\n  return 0\nend\n" + prefix + "  says read_value(numbers)\nend\n", 'read_value', '[]=Value']
}
[16, 32, 64].each do |n|
  source = (0...n).map do |i|
    body = i == n - 1 ? "  let v = xs[0]\n  return v\n" : "  return chain#{i + 1}(xs)\n"
    "fn chain#{i}(xs)\n#{body}end\n"
  end.join
  source += "program\n  let words = []\n  set words = push(words, 'bad')\n  says chain0(words)\nend\n"
  cases["chain#{n}"] = [source, "chain#{n - 1}", 'StringArray=String']
end
File.open(File.join(root, 'cases.tsv'), 'w') do |manifest|
  cases.each do |label, (source, reader_name, table)|
    File.write(File.join(root, "#{label}.jyt"), source)
    manifest.puts [label, reader_name, table].join("\t")
  end
end
