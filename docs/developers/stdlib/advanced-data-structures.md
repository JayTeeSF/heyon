# Advanced persistent data structures

Jayotee's advanced data-structure layer is written in ordinary Jayotee. Public values
are immutable records and arrays; public operations are module functions. There
are no classes, hidden mutable buffers, or object identity requirements.

This guide extends the foundation documented in
[Standard-library data structures](data-structures.md). Read that guide first
for `List`, `Queue`, `Deque`, `Stack`, `Set`, `Dictionary`, `Heap`, `Tree`,
`Graph`, and `UnionFind`.

## Import forms

Use the `stdlib:` resolver for installed standard-library modules:

```jayotee
import 'stdlib:AVLTree'
import 'stdlib:SegmentTree'
import 'stdlib:Matrix'
import 'stdlib:AdjacencyList'
```

A bare module import such as `import 'AVLTree'` is not a portable stdlib import.

## Selection table

| Need | Module | Representation | Important operations |
|---|---|---|---|
| General binary-tree shape | `BinaryTree` | immutable nodes | `node`, `leaf`, `preorder`, `inorder`, `postorder`, `breadth_first`, `map` |
| Unbalanced ordered map | `BinarySearchTree` | persistent BST | `put`, `get`, `delete`, `entries`, `valid?` |
| Strict height balance | `AVLTree` | persistent AVL nodes | `put`, `delete`, `height`, `validation`, `valid?` |
| Canonical red-black ordering | `Tree` | persistent red-black root | `put`, `get`, `delete`, `entries`, `validation` |
| Comparator-carrying red-black map | `RedBlackTree` | facade over `Tree` | `empty`, `put`, `get`, `delete`, `keys`, `valid?` |
| Locality-sensitive ordered map | `SplayTree` | persistent splay nodes | `put`, `access`, `delete`, `root_key`, `valid?` |
| Minimum element or priority | `Heap` / `PriorityQueue` | persistent binary heap | `push`, `pop`, `enqueue`, `dequeue`, `valid?` |
| Generic interval aggregate | `SegmentTree` | persistent binary segment nodes | `build`, `query`, `update`, `at`, `values` |
| Prefix and range sums | `FenwickTree` | persistent indexed array | `from_array`, `add`, `prefix_sum`, `range_sum`, `put` |
| Dense numeric table | `Matrix` | immutable rows | `transpose`, `add`, `hadamard`, `multiply`, `dot`, `map` |
| Dense weighted graph | `AdjacencyMatrix` | vertices plus `Matrix` | `add_edge`, `weight`, `neighbors`, `edges` |
| Sparse weighted graph | `AdjacencyList` | `Dictionary` of neighbor arrays | `add_vertex`, `add_edge`, `neighbors`, `weight`, `edges` |
| Disjoint components | `DSU` / `UnionFind` | persistent parent/rank arrays | `find`, `find_compressed`, `union`, `connected?` |
| Probabilistic membership | `BloomFilter` | persistent bit array | `add`, `add_all`, `includes?`, `saturation` |

## Tree family

### Binary trees

`BinaryTree` carries values without imposing an ordering:

```jayotee
import 'stdlib:BinaryTree'

let tree = BinaryTree.node(
  2,
  BinaryTree.leaf(1),
  BinaryTree.node(4, BinaryTree.leaf(3), BinaryTree.leaf(5))
)

says BinaryTree.inorder(tree).to_json
# [1,2,3,4,5]
```

Use it for syntax trees, decision trees, expression trees, and any structure
whose left/right meaning is supplied by the application.

### Binary search trees

`BinarySearchTree` stores its comparator in the wrapper:

```jayotee
import 'stdlib:BinarySearchTree'

fn compare_numbers(left, right)
  if left < right
    return -1
  end
  if left > right
    return 1
  end
  return 0
end

let tree0 = BinarySearchTree.empty(compare_numbers)
let tree1 = BinarySearchTree.put(tree0, 20, 'twenty')
let tree2 = BinarySearchTree.put(tree1, 10, 'ten')
let tree3 = BinarySearchTree.put(tree2, 30, 'thirty')

says BinarySearchTree.keys(tree3).to_json
```

This module intentionally does not rebalance. It is useful for teaching and for
inputs whose shape is already controlled. For adversarial or sorted insertion,
choose a balanced tree.

### AVL trees

`AVLTree` stores subtree heights and performs single or double rotations on each
persistent update path:

```jayotee
import 'stdlib:AVLTree'

let tree0 = AVLTree.empty(compare_numbers)
let tree1 = AVLTree.put(tree0, 10, 'ten')
let tree2 = AVLTree.put(tree1, 20, 'twenty')
let tree3 = AVLTree.put(tree2, 30, 'thirty')

says AVLTree.height(tree3)
says AVLTree.valid?(tree3)
```

The validator checks ordering, stored heights, balance factors, and the wrapper's
logical size.

### Red-black trees

`Tree` remains the canonical red-black implementation. `RedBlackTree` is a thin
comparator-carrying facade, not a second balancing algorithm:

```jayotee
import 'stdlib:RedBlackTree'

let tree0 = RedBlackTree.empty(compare_numbers)
let tree1 = RedBlackTree.put(tree0, 4, 'four')
let tree2 = RedBlackTree.put(tree1, 2, 'two')
let tree3 = RedBlackTree.put(tree2, 6, 'six')

says RedBlackTree.keys(tree3).to_json
says RedBlackTree.valid?(tree3)
```

This layering prevents red-black invariants from diverging between two source
files. `Tree.delete` currently rebuilds from ordered entries; insertion and
lookup retain the red-black path.

### Splay trees

A splay read changes the preferred root, so `SplayTree.access` returns both the
new tree and the result:

```jayotee
import 'stdlib:SplayTree'

let tree0 = SplayTree.empty(compare_numbers)
let tree1 = SplayTree.put(tree0, 10, 'ten')
let tree2 = SplayTree.put(tree1, 20, 'twenty')
let tree3 = SplayTree.put(tree2, 30, 'thirty')

let accessed = SplayTree.access(tree3, 10, 'missing')

says SplayTree.root_key(tree3, -1)
says SplayTree.root_key(accessed.tree, -1)
says accessed.value
```

The original remains unchanged. Reusing `accessed.tree` gives later operations
the usual locality benefit of a splay tree.

## Segment trees

`SegmentTree` accepts any associative combine function and its identity value.
Ranges are half-open: `[start, finish)`.

```jayotee
import 'stdlib:SegmentTree'

fn add_numbers(left, right)
  return left + right
end

let tree0 = SegmentTree.build([2, 1, 5, 3, 4], add_numbers, 0)
let tree1 = SegmentTree.update(tree0, 2, 7)

says SegmentTree.query(tree0, 1, 4) # 9
says SegmentTree.query(tree1, 1, 4) # 11
```

The combine function may implement sums, minimums, maximums, products, or a
custom associative summary. The identity must be neutral for that function.

## Fenwick trees

`FenwickTree` specializes prefix and range sums. Public element indexes are
zero-based; `prefix_sum(tree, finish)` uses an exclusive finish index.

```jayotee
import 'stdlib:FenwickTree'

let tree0 = FenwickTree.from_array([2, 1, 5, 3, 4])
let tree1 = FenwickTree.add(tree0, 2, 2)

says FenwickTree.prefix_sum(tree0, 3)   # 8
says FenwickTree.range_sum(tree1, 1, 4) # 11
```

`put` computes the current element and converts replacement into a Fenwick
increment.

## Matrices

`Matrix` stores immutable rows and exposes ordinary dense operations:

```jayotee
import 'stdlib:Matrix'

let left = Matrix.from_rows([[1, 2, 3], [4, 5, 6]])
let right = Matrix.from_rows([[7, 8], [9, 10], [11, 12]])
let product = Matrix.multiply(left, right)

says Matrix.shape(product).to_json
says product.rows.to_json
```

The complete surface is:

```text
from_rows  filled  zeros  identity  valid?  shape
at  row  column  put  transpose  map
add  subtract  hadamard  scale  dot  multiply  flatten
```

`Matrix.put` replaces one cell and returns a new matrix. Operations currently
assume dimension-compatible operands; use `Matrix.shape` and `Matrix.valid?` at
input boundaries.

## Weighted graph representations

### Adjacency list

Use `AdjacencyList` for sparse weighted graphs:

```jayotee
import 'stdlib:AdjacencyList'

let graph0 = AdjacencyList.empty(false)
let graph1 = AdjacencyList.add_edge(graph0, 'A', 'B', 4)
let graph2 = AdjacencyList.add_edge(graph1, 'B', 'C', 7)

says AdjacencyList.neighbors(graph2, 'B').to_json
```

Neighbor records use `{to, weight}`. An undirected graph stores both directed
neighbor entries but `edges` returns each undirected edge once.

### Adjacency matrix

Use `AdjacencyMatrix` when the graph is dense or all-pairs matrix algorithms are
central:

```jayotee
import 'stdlib:AdjacencyMatrix'

let graph0 = AdjacencyMatrix.empty(['A', 'B', 'C'], true)
let graph1 = AdjacencyMatrix.add_edge(graph0, 'A', 'B', 3)
let graph2 = AdjacencyMatrix.add_edge(graph1, 'B', 'C', 2)

says AdjacencyMatrix.weight(graph2, 'A', 'B', nil)
```

A `nil` cell means no edge, so a weight of zero remains valid.

The older `Graph` module remains the lightweight unweighted adjacency-set API.
It is not replaced by the weighted modules.

## DSU and union-find

`DSU` is a naming facade over the canonical `UnionFind` implementation:

```jayotee
import 'stdlib:DSU'

let groups0 = DSU.new(5)
let groups1 = DSU.union(groups0, 0, 1)
let groups2 = DSU.union(groups1, 1, 2)

says DSU.connected?(groups2, 0, 2)
says DSU.component_count(groups2)
```

`find_compressed` returns both the root and a new forest containing the compressed
path. `union` uses rank.

## Bloom filters

`BloomFilter` implements probabilistic membership with deterministic byte hashes:

```jayotee
import 'stdlib:BloomFilter'

let filter0 = BloomFilter.empty(1024, 5)
let filter1 = BloomFilter.add_all(filter0, ['Ada', 'Grace', 'Edsger'])

says BloomFilter.includes?(filter1, 'Ada')
says BloomFilter.saturation(filter1)
```

A result of `false` means the value was not inserted. A result of `true` means it
may have been inserted. Choose the bit count and hash count for the expected
population and acceptable false-positive rate.

## Complexity and representation notes

| Structure | Lookup/query | Persistent update | Notes |
|---|---:|---:|---|
| `BinarySearchTree` | average `O(log n)`, worst `O(n)` | same | no balancing |
| `AVLTree` | `O(log n)` | `O(log n)` nodes | strict height balance |
| `Tree` / `RedBlackTree` | `O(log n)` | insertion `O(log n)` | current deletion rebuilds |
| `SplayTree` | amortized `O(log n)` | amortized `O(log n)` | access returns a new root |
| `Heap` | peek `O(1)` | logical `O(log n)` | persistent array costs remain visible |
| `SegmentTree` | `O(log n + k)` | `O(log n)` nodes | `k` depends on covered segments |
| `FenwickTree` | `O(log n)` | logical `O(log n)` indexed writes | immutable array representation may copy |
| `Matrix` | cell `O(1)` | cell replacement follows array value semantics | multiply `O(r*c*k)` |
| `AdjacencyList` | neighbor scan | persistent dictionary/array update | best for sparse graphs |
| `AdjacencyMatrix` | edge `O(1)` | matrix cell replacement | storage `O(V^2)` |
| `DSU` | inverse-Ackermann logical bound | persistent parent/rank updates | actual array copying is not hidden |
| `BloomFilter` | `O(k)` hashes | `O(k)` logical bit updates | probabilistic membership |

These are ordinary-Jayotee correctness implementations. Logical algorithmic
complexity and current persistent representation cost are both relevant. Do not
promote a runtime specialization without benchmark evidence and an API-compatible
migration plan.

## Complete examples

- `examples/balanced_tree_family.hey`
- `examples/range_trees_and_matrix.hey`
- `examples/graph_representations_and_traversals.hey`
- `examples/minimum_spanning_trees.hey`
- `examples/bloom_filter_membership.hey`

Algorithm examples using these structures are indexed in
[Algorithms](algorithms.md). Neural-network and Transformer examples are indexed
in [Machine learning](machine-learning.md).

## Verification

Run the original foundation gate and the extension gate:

```sh
tools/verify_stdlib_data_structures.sh
tools/verify_stdlib_algorithms_ml.sh
```

The extension gate checks every new module, runs every example as an embedded
spec, compares interpreter output with Stage-0 native output, and rejects mutable
local `set` statements in the new modules and examples.
