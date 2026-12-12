# Standard-library data structures

Jayotee's core compound-value foundation stays intentionally small:

- arrays provide indexed ordered storage;
- objects provide immutable named fields and string-keyed application data;
- `Bytes` provides immutable binary data;
- callable values and `bind` provide higher-order behavior; and
- actors provide explicitly owned state when identity and concurrency are
  required.

The data-structure modules build the familiar structures needed by applications
and algorithms without adding classes, prototypes, hidden mutation, or new
runtime value kinds.

## Import forms used in this guide

Bundled standard-library modules use an explicit resolver prefix:

```jayotee
import 'stdlib:List'
import 'stdlib:Dictionary'
```

The current resolver also recognizes `std:Name`, but this guide consistently
uses the canonical `stdlib:Name` spelling.

Application modules use source-file paths relative to the importing file:

```jayotee
import './bank_account.jyt'
import '../shared/comparator.jyt'
```

A module declaration does not create a global import alias. This is invalid
unless a literal file named `BankAccount` exists at that relative path:

```jayotee
import 'BankAccount' # INVALID: no filename or resolver prefix
```

The current resolver recognizes:

- `stdlib:Name` or `std:Name` for bundled standard-library modules;
- `pkg:name/module` (or `pkg:name`) for installed package modules pinned in `jyt.lock.json`;
- absolute paths; and
- explicit relative file paths.

For local imports, the resolver does not infer `.jyt` from a module declaration.
Use the actual filename, normally with `./` or `../`.

## Current receiver-syntax status

All executable examples in this guide use qualified module calls:

```jayotee
List.map(list, transform)
Dictionary.get(dictionary, key, fallback)
Heap.push(heap, value)
```

That is the spelling supported by the repository snapshot documented here.

The settled target import semantics make these forms equivalent after generic
`exposing:` imports and receiver resolution land:

```jayotee
# DESIGN TARGET — not accepted by this compiler snapshot.
import 'stdlib:List' exposing: [map]

let mapped = map(list, transform)
let also_mapped = list.map(transform)
```

The receiver form is intended to be static syntactic sugar. Conceptually:

```jayotee
list.map(transform)
```

lowers to:

```jayotee
map(list, transform)
```

It is not runtime method lookup. The value does not carry a class, prototype,
method table, or module reference.

At present:

- the parser rejects `import ... exposing ...`;
- arbitrary imported module functions are not generic receiver methods; and
- selected older receiver spellings remain hardcoded for modules such as
  `Collections`, `Streams`, and `Io`.

Do not add these data-structure modules to another hardcoded receiver table.
Their operated-on value is already argument one, so their APIs are compatible
with the settled generic mechanism. An adopted function automatically gains the
forms declared in its module exposure metadata; an importing file may narrow
those forms with `forms:` or remove the binding with `conceals:`. The remaining
docket concerns callable-field precedence, diagnostics, and selector grammar—not
whether dotted form adoption exists.

## Compact module and API reference

| Module | Representation | Main operations |
|---|---|---|
| `List` | `nil` or immutable `{value, next}` nodes | `empty`, `empty?`, `from_array`, `to_array`, `prepend`, `first`, `rest`, `reverse`, `append`, `concat`, `length`, `each`, `map`, `filter`, `reduce`, `find` |
| `Stack` | Facade over `List` | `empty`, `from_array`, `empty?`, `length`, `push`, `peek`, `pop`, `to_array` |
| `Deque` | Persistent front sequence plus reversed back sequence | `empty`, `from_array`, `empty?`, `length`, `push_front`, `push_back`, `peek_front`, `peek_back`, `pop_front`, `pop_back`, `to_array` |
| `Queue` | Facade over `Deque` | `empty`, `from_array`, `empty?`, `length`, `enqueue`, `peek`, `dequeue`, `to_array` |
| `Set` | Equality-deduplicated array | `empty`, `from_array`, `empty?`, `length`, `includes?`, `add`, `delete`, `union`, `intersection`, `difference`, `map`, `reduce`, `each`, `to_array` |
| `Dictionary` | Array of arbitrary-key entries | `empty`, `from_entries`, `empty?`, `length`, `includes?`, `get`, `put`, `delete`, `keys`, `values`, `entries`, `map_values`, `reduce`, `each`, `merge` |
| `Tree` | Persistent red-black tree | `empty`, `empty?`, `put`, `put_all`, `includes?`, `get`, `delete`, `entries`, `keys`, `values`, `map_values`, `reduce`, `each`, `validation` |
| `OrderedMap` | Comparator plus `Tree` | `empty`, `empty?`, `length`, `includes?`, `get`, `put`, `delete`, `keys`, `values`, `entries`, `map_values`, `reduce`, `each`, `validation` |
| `OrderedDictionary` | Naming facade over `OrderedMap` | The same ordered-dictionary operations without duplicating the tree algorithm |
| `Heap` | Persistent array-backed binary min-heap | `empty`, `from_array`, `empty?`, `length`, `peek`, `push`, `pop`, `valid?`, `to_array` |
| `PriorityQueue` | Stable priority entries stored in `Heap` | `empty`, `empty?`, `length`, `enqueue`, `peek`, `dequeue`, `valid?` |
| `Binary` | Immutable `Bytes` values | `empty`, `from_integers`, `to_integers`, `concat`, `slice`, `read_u8`, `read_u16_be`, `read_u16_le`, `read_u32_be`, `read_u32_le`, `u8`, `u16_be`, `u16_le`, `u32_be`, `u32_le` |
| `Bits` | Non-negative integers | `power_of_two`, `mask`, `normalize`, `bit_at`, `set`, `clear`, `toggle`, `bit_and`, `bit_or`, `bit_xor`, `shift_left`, `shift_right`, `extract`, `insert`, `rotate_left`, `rotate_right` |
| `Graph` | `Dictionary` adjacency plus `Set` vertices | `empty`, `add_vertex`, `add_edge`, `includes_vertex?`, `includes_edge?`, `vertices`, `neighbors`, `breadth_first`, `reachable?`, `edges` |
| `UnionFind` | Persistent parent and rank arrays | `new`, `length`, `find`, `find_compressed`, `union`, `connected?`, `component_count` |

The table is a compact orientation guide. Refer to each module's source and the
executable examples for exact signatures and return shapes.

## How the modules round out Jayotee

| Need | Module | Why it exists beside arrays and objects |
|---|---|---|
| Persistent sequential traversal | `List` | Cheap prepend and recursive head/rest algorithms |
| LIFO work | `Stack` | Intent-revealing push/pop API over `List` |
| FIFO work | `Queue` | Persistent enqueue/dequeue without manually managing two internal sequences |
| Work at both ends | `Deque` | Front and back insertion, inspection, and removal |
| Unique values | `Set` | Membership and set algebra |
| Arbitrary comparable keys | `Dictionary` | Key/value lookup beyond string-keyed objects |
| Sorted key/value lookup | `OrderedMap`, `OrderedDictionary` | Deterministic comparator order |
| Balanced ordered index | `Tree` | Persistent red-black-tree foundation |
| Repeated best-value selection | `Heap`, `PriorityQueue` | Scheduling and best-next algorithms |
| Binary parsing and packing | `Binary` | Multi-byte integer operations over `Bytes` |
| Flags and packed integer fields | `Bits` | Masks, shifts, extraction, insertion, and rotation |
| Relationships and traversal | `Graph` | Vertices, edges, breadth-first traversal, and reachability |
| Dynamic connectivity | `UnionFind` | Union by rank and persistent path compression |

These are ordinary Jayotee modules. A program pays for only the structures it
imports and uses.

## Persistent by default

Operations return new structures rather than modifying their inputs:

```jayotee
import 'stdlib:Queue'

let empty = Queue.empty()
let one = Queue.enqueue(empty, 'compile')
let two = Queue.enqueue(one, 'test')

says Queue.length(empty) # 0
says Queue.length(two)   # 2
```

That makes earlier versions safe to retain, compare, pass to actors, or reuse in
another computation.

A dictionary update has the same shape:

```jayotee
import 'stdlib:Dictionary'

let original = Dictionary.empty()
let updated = Dictionary.put(original, 'language', 'Jayotee')

says Dictionary.length(original) # 0
says Dictionary.length(updated)  # 1
```

The standard model is:

```text
old value + operation -> new value
```

Actor-owned state remains the explicit mechanism for mutable identity and
concurrent processes.

## Lists and higher-order operations

Use `List` when cheap head insertion and recursive traversal are more natural
than indexed array access:

```jayotee
import 'stdlib:List'

fn multiply(factor, value)
  return factor * value
end

fn at_least(minimum, value)
  return value >= minimum
end

fn add(total, value)
  return total + value
end

let original = List.from_array([1, 2, 3, 4, 5])
let tripled = List.map(original, bind(multiply, 3))
let large = List.filter(tripled, bind(at_least, 9))
let total = List.reduce(large, 0, add)

says List.to_array(original).to_json
says List.to_array(tripled).to_json
says List.to_array(large).to_json
says total
```

Named functions plus `bind` provide explicit captured arguments without hidden
closure environments. The captured `factor` and `minimum` become ordinary bound
arguments.

## Stack, queue, and deque

Choose the API that communicates the algorithm.

### Stack

Use `Stack` for last-in, first-out work such as evaluators, undo histories, and
depth-first traversal:

```jayotee
import 'stdlib:Stack'

let stack0 = Stack.empty()
let stack1 = Stack.push(stack0, 3)
let stack2 = Stack.push(stack1, 4)
let right = Stack.pop(stack2, nil)
let left = Stack.pop(right.stack, nil)
let result = Stack.push(left.stack, left.value + right.value)

says Stack.peek(result, nil)
says Stack.to_array(result).to_json
```

`Stack` is a naming facade over `List`.

### Queue

Use `Queue` for first-in, first-out work such as job processing and breadth-first
traversal:

```jayotee
import 'stdlib:Queue'

let queue0 = Queue.empty()
let queue1 = Queue.enqueue(queue0, 'compile')
let queue2 = Queue.enqueue(queue1, 'test')
let queue3 = Queue.enqueue(queue2, 'deploy')
let removed = Queue.dequeue(queue3, 'none')

says removed.value
says Queue.to_array(queue3).to_json
says Queue.to_array(removed.queue).to_json
```

`Queue` is a naming facade over `Deque`.

### Deque

Use `Deque` when an algorithm needs to work at both ends:

```jayotee
import 'stdlib:Deque'

let deque0 = Deque.from_array(['one', 'two'])
let deque1 = Deque.push_front(deque0, 'zero')
let deque2 = Deque.push_back(deque1, 'three')
let left = Deque.pop_front(deque2, 'none')
let right = Deque.pop_back(left.deque, 'none')

says Deque.to_array(deque2).to_json
says left.value
says right.value
says Deque.to_array(right.deque).to_json
```

The facade modules improve intent without duplicating their underlying
algorithms.

## Set algebra

`Set` supplies uniqueness and common algebraic operations that a plain array
does not express directly:

```jayotee
import 'stdlib:Set'

let writers = Set.from_array(['Ada', 'Grace'])
let reviewers = Set.from_array(['Grace', 'Lin'])

let everyone = Set.union(writers, reviewers)
let both = Set.intersection(writers, reviewers)
let writers_only = Set.difference(writers, reviewers)

says Set.to_array(everyone).to_json
says Set.to_array(both).to_json
says Set.to_array(writers_only).to_json
```

Sets are persistent:

```jayotee
let original = Set.from_array(['Ada'])
let expanded = Set.add(original, 'Grace')

says Set.to_array(original).to_json
says Set.to_array(expanded).to_json
```

## Dictionaries with arbitrary keys

Jayotee objects remain the right choice for records with known field names:

```jayotee
let account = {
  owner: 'Ada',
  balance: 100
}
```

Use `Dictionary` when keys are data rather than fields, including numbers or
compound values:

```jayotee
import 'stdlib:Dictionary'

let empty = Dictionary.empty()
let names = Dictionary.put(empty, 42, 'Ada')
let indexed = Dictionary.put(names, [2, 7], 'compound key')

says Dictionary.get(indexed, 42, 'missing')
says Dictionary.get(indexed, [2, 7], 'missing')
```

The initial implementation uses equality-based linear lookup. Its public API can
survive a future hash-backed representation if benchmarks justify one.

Use an object for known fields:

```jayotee
says account.owner
says account.balance
```

Use a dictionary for computed keys:

```jayotee
says Dictionary.get(dictionary, dynamic_key, fallback)
```

## Ordered maps and red-black trees

Use `OrderedMap` or `OrderedDictionary` when keys must remain in caller-defined
comparator order:

```jayotee
import 'stdlib:OrderedMap'

fn compare_numbers(left, right)
  if left < right
    return -1
  end
  if left > right
    return 1
  end
  return 0
end

let map0 = OrderedMap.empty(compare_numbers)
let map1 = OrderedMap.put(map0, 10, 'ten')
let map2 = OrderedMap.put(map1, 2, 'two')
let map3 = OrderedMap.put(map2, 7, 'seven')

says OrderedMap.keys(map3).to_json
says OrderedMap.validation(map3).ok
```

`OrderedMap` uses the persistent red-black `Tree`. `OrderedDictionary` is a
naming facade over the same implementation and does not maintain a second tree
algorithm.

Use `Tree` directly when an algorithm needs lower-level ordered-index operations
or explicit invariant validation:

```jayotee
import 'stdlib:Tree'

let tree0 = Tree.empty()
let tree1 = Tree.put(tree0, 4, 'four', compare_numbers)
let tree2 = Tree.put(tree1, 2, 'two', compare_numbers)
let tree3 = Tree.put(tree2, 7, 'seven', compare_numbers)

says Tree.keys(tree3).to_json
says Tree.validation(tree3, compare_numbers).ok
```

## Heap and priority queue

`Heap` stores values using a caller-supplied comparator:

```jayotee
import 'stdlib:Heap'

fn compare_numbers(left, right)
  if left < right
    return -1
  end
  if left > right
    return 1
  end
  return 0
end

let heap0 = Heap.empty(compare_numbers)
let heap1 = Heap.push(heap0, 8)
let heap2 = Heap.push(heap1, 3)
let heap3 = Heap.push(heap2, 5)
let result = Heap.pop(heap3, nil)

says result.value
says Heap.valid?(result.heap)
```

`PriorityQueue` adds stable integer priorities suitable for schedulers:

```jayotee
import 'stdlib:PriorityQueue'

let queue0 = PriorityQueue.empty()
let queue1 = PriorityQueue.enqueue(queue0, 'compile', 2)
let queue2 = PriorityQueue.enqueue(queue1, 'test', 2)
let queue3 = PriorityQueue.enqueue(queue2, 'page', 1)

let first = PriorityQueue.dequeue(queue3, 'none')
let second = PriorityQueue.dequeue(first.queue, 'none')

says first.value  # page
says second.value # compile: stable order for equal priorities
```

Use `Heap` when the values themselves determine order. Use `PriorityQueue` when
each value has a separate scheduling priority.

## Binary data

`Bytes` is Jayotee's core immutable binary value. `Binary` adds protocol-oriented
packing and reading:

```jayotee
import 'stdlib:Binary'
import 'stdlib:Bytes'

let packet = Binary.concat([
  Bytes.from_text('HEY', 'ascii'),
  Binary.u32_be(16909060),
  Binary.u16_be(4128)
])

says Bytes.decode(Binary.slice(packet, 0, 3), 'ascii')
says Binary.read_u32_be(packet, 3)
says Binary.read_u16_be(packet, 7)
```

The distinction remains:

```text
String = text
Bytes  = binary data
Binary = operations over binary data
```

`Binary` does not introduce a new runtime value kind. It provides reusable
operations for:

- network packets;
- binary file formats;
- length-prefixed records;
- integer serialization;
- checksums and framing; and
- protocol headers.

## Bits and packed integer fields

`Bits` works with non-negative integer masks and packed fields:

```jayotee
import 'stdlib:Bits'

let readable = Bits.set(0, 0)
let executable = Bits.set(readable, 2)
let permissions = Bits.bit_or(executable, 2)

says Bits.bit_at(permissions, 2)
says Bits.extract(permissions, 0, 3)
```

A field can be inserted without modifying the original integer:

```jayotee
let original = 3
let updated = Bits.insert(original, 2, 2, 2)

says original
says updated
```

The current implementation uses arithmetic equivalents until native bitwise
lowering is complete in every compiler lane. Programs should use the stable
`Bits` API rather than depending on that temporary implementation strategy.

## Graphs

`Graph` combines dictionary adjacency, set membership, and queue traversal:

```jayotee
import 'stdlib:Graph'

let graph0 = Graph.empty(true)
let graph1 = Graph.add_edge(graph0, 'A', 'B')
let graph2 = Graph.add_edge(graph1, 'A', 'C')
let graph3 = Graph.add_edge(graph2, 'C', 'D')

says Graph.breadth_first(graph3, 'A').to_json
says Graph.neighbors(graph3, 'A').to_json
says Graph.reachable?(graph3, 'A', 'D')
```

The graph value remains immutable:

```jayotee
let original = Graph.empty(true)
let connected = Graph.add_edge(original, 'A', 'B')

says Graph.vertices(original).to_json
says Graph.vertices(connected).to_json
```

Use a directed graph when edge direction matters. Use an undirected graph when
adding an edge should establish both directions.

## Union-find

`UnionFind` supports disjoint-set algorithms without mutable parent arrays.
Union operations return new forests:

```jayotee
import 'stdlib:UnionFind'

let forest0 = UnionFind.new(6)
let forest1 = UnionFind.union(forest0, 0, 1)
let forest2 = UnionFind.union(forest1, 1, 2)

says UnionFind.connected?(forest2, 0, 2)
says UnionFind.connected?(forest0, 0, 2)
```

Path compression returns both the discovered root and the updated forest:

```jayotee
let result = UnionFind.find_compressed(forest2, 2)

says result.root
says result.forest.parents.to_json
```

This makes the state transition explicit:

```text
find result = root + updated forest
```

The original forest remains available.

## Which structure should I choose?

| Situation | Start with |
|---|---|
| Ordinary application record with known fields | Object literal |
| Indexed sequence | Array |
| Transformation pipeline over an existing array | `Collections` |
| Cheap prepend or recursive head/rest algorithm | `List` |
| Undo history, evaluator, or traversal stack | `Stack` |
| FIFO jobs or breadth-first work | `Queue` |
| Work from both ends | `Deque` |
| Unique membership and set algebra | `Set` |
| Data keys that are not record-field names | `Dictionary` |
| Sorted key iteration | `OrderedMap` or `OrderedDictionary` |
| Balanced ordered algorithm internals | `Tree` |
| Repeated best-value selection | `Heap` |
| Values with separate scheduling priorities | `PriorityQueue` |
| Network or file binary layout | `Binary` over `Bytes` |
| Flags and packed integer fields | `Bits` |
| General vertices and edges | `Graph` |
| Repeated component-connectivity queries | `UnionFind` |

Do not choose a specialized structure merely because another language makes it
built in. Start with the representation that matches the operations the program
performs.

## Callables without anonymous closures

Higher-order operations receive ordinary callable values.

Use a named function when no environment is required:

```jayotee
fn add(total, value)
  return total + value
end

let total = List.reduce(values, 0, add)
```

Use `bind` when a callable needs explicit captured values:

```jayotee
fn multiply(factor, value)
  return factor * value
end

let doubled = List.map(values, bind(multiply, 2))
```

This avoids hidden closure environments while preserving reusable higher-order
APIs. The same approach works with sets, dictionaries, trees, and custom
application structures.

## Representation and performance status

These are correctness-first persistent implementations in ordinary Jayotee.

That is intentional: their APIs can prove usefulness before any representation
is promoted into the runtime.

Current cost centers are explicit:

- `Set` and `Dictionary` use linear equality lookup;
- `Tree.delete` rebuilds from ordered entries rather than performing native
  red-black deletion;
- persistent array-update costs affect `Heap` and `UnionFind`;
- recursive traversals depend on Jayotee completing its bounded-stack guarantees;
- `Bits` uses arithmetic until native bitwise operations reach every compiler
  lane; and
- facade modules improve naming but do not change underlying complexity.

Benchmark evidence—not familiarity from another language—should decide whether
any representation needs runtime support.

A later optimized implementation should preserve the public module API whenever
possible.

## Complete examples

The repository includes executable programs for every module group:

- `examples/list_pipeline.jyt`
- `examples/queue_deque_worklist.jyt`
- `examples/stack_rpn_calculator.jyt`
- `examples/set_permissions.jyt`
- `examples/dictionary_word_count.jyt`
- `examples/ordered_dictionary_scores.jyt`
- `examples/binary_packet.jyt`
- `examples/bits_flags.jyt`
- `examples/priority_queue_scheduler.jyt`
- `examples/tree_ordered_map.jyt`
- `examples/graph_routes.jyt`
- `examples/union_find_network.jyt`

These examples use qualified module calls because generic receiver resolution is
not yet complete:

```jayotee
List.map(list, transform)
Queue.enqueue(queue, job)
Graph.reachable?(graph, source, destination)
```

After imported-module receiver resolution becomes authoritative, operations whose
module exposure declares `:dotted` may also be written as:

```jayotee
# DESIGN TARGET — not accepted by this compiler snapshot.
list.map(transform)
queue.enqueue(job)
graph.reachable?(source, destination)
```

That change is syntactic sugar over the same static module functions. It does
not introduce classes or dynamic dispatch.

## Verification

Verify all modules, examples, integrated specs, and the interpreter/Stage-0
native output comparison:

```sh
tools/verify_stdlib_data_structures.sh
```

Expected result:

```text
PASS: 15 modules, 12 examples, and 12 integrated specs
PASS: interpreted and stage-0 native outputs match for every example
PASS: new Jayotee source contains no mutable local set statements
```

Add the self-hosted compiler lane:

```sh
FULL=1 tools/verify_stdlib_data_structures.sh
```

The full verification should remain a deliberate release or compiler-change
gate because rebuilding and exercising the self-hosted compiler is substantially
more expensive than the normal two-lane check.

## Advanced structures and algorithm consumers

The next persistent layer extends these foundations without replacing their
canonical implementations:

- `BinaryTree` and `BinarySearchTree` for explicit binary shapes and an
  intentionally unbalanced teaching/search tree;
- `AVLTree`, `RedBlackTree`, and `SplayTree` for balanced or locality-sensitive
  ordered maps (`RedBlackTree` is a facade over canonical `Tree`);
- `SegmentTree` and `FenwickTree` for immutable range aggregation;
- `Matrix`, `AdjacencyMatrix`, and `AdjacencyList` for dense numerical data and
  weighted graphs;
- `DSU` as the conventional-name facade over `UnionFind`; and
- `BloomFilter` for probabilistic membership.

Read [Advanced persistent data structures](advanced-data-structures.md) for
API tables, complexity guidance, complete examples, and representation limits.
The structures are exercised by the [algorithm library](algorithms.md) and the
[educational neural-network and Transformer modules](machine-learning.md).

Their focused verification gate is:

```sh
tools/verify_stdlib_algorithms_ml.sh
```

Expected result:

```text
PASS: 25 modules, 12 examples, and 12 integrated specs
PASS: interpreted and stage-0 native outputs match for every example
PASS: new Jayotee source contains no mutable local set statements
PASS: advanced stdlib documentation inventory is complete
```
