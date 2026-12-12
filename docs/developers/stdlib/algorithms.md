# Algorithms

The algorithm modules are ordinary Jayotee functions over immutable arrays,
strings, matrices, and persistent graph values. They are useful as executable
reference implementations, teaching material, and correctness baselines for
future optimization.

## Modules at a glance

| Module | Algorithms |
|---|---|
| `Sorting` | bubble sort, quicksort, merge sort, counting sort, signed radix sort, sortedness check |
| `Searching` | linear search, binary search, lower bound, upper bound |
| `DivideAndConquer` | merge sort, quicksort, binary search, maximum subarray |
| `NumberTheory` | Sieve of Eratosthenes, Fibonacci, GCD, LCM |
| `StringAlgorithms` | KMP prefix table, KMP first/all matches, Rabin-Karp |
| `Greedy` | interval/activity selection, fractional knapsack, Huffman coding |
| `DynamicProgramming` | 0-1 knapsack, LCS, LIS, Fibonacci |
| `Geometry` | orientation/cross product, monotonic-chain convex hull |
| `GraphAlgorithms` | BFS, DFS, Dijkstra, Bellman-Ford, Floyd-Warshall, topological sort, A*, greedy best-first, Kruskal, Prim |
| `MinimumSpanningTree` | named Kruskal and Prim facade |
| `Backtracking` | first N-Queens solution, 9x9 Sudoku solver |

## Requested-name index

The maintained APIs cover the common names used in courses and interview
references: Bubble Sort, Counting Sort, Quick Sort, Merge Sort, Radix Sort,
Linear Search, Binary Search, Sieve of Eratosthenes, Knuth-Morris-Pratt,
Rabin-Karp, Activity Selection, Fractional Knapsack, 0-1 Knapsack, Longest
Common Subsequence, Longest Increasing Subsequence, Convex Hull,
Breadth-First Search, Depth-First Search, Floyd-Warshall / Roy-Floyd,
Dijkstra's Algorithm, Bellman-Ford Algorithm, Topological Sorting, A*,
Greedy Best-First Search, Kruskal's Algorithm, Prim's Algorithm, Fibonacci,
Huffman Coding, N-Queens, and Sudoku.

Where the same algorithm appears in more than one teaching category, the
table above names the authoritative module rather than installing duplicate
implementations.

## Comparators and equality callables

Generic sorting and searching use named functions:

```jayotee
fn compare_numbers(left, right)
  if left < right
    return -1
  end
  if left > right
    return 1
  end
  return 0
end

fn equal_numbers(left, right)
  return left == right
end
```

This keeps higher-order behavior explicit without introducing anonymous closure
state.

## Sorting algorithms

```jayotee
import 'stdlib:Sorting'

let values = [5, -2, 9, 1, 5, 0, -10]

says Sorting.bubble(values, compare_numbers).to_json
says Sorting.quick(values, compare_numbers).to_json
says Sorting.merge(values, compare_numbers).to_json
says Sorting.counting(values).to_json
says Sorting.radix(values).to_json
```

### Selection guidance

| Algorithm | Time | Extra space | Stable | Constraints |
|---|---:|---:|---|---|
| Bubble | `O(n^2)` | persistent update values | yes | teaching and tiny inputs |
| Quick | average `O(n log n)`, worst `O(n^2)` | partition arrays | yes in this functional implementation | comparator |
| Merge | `O(n log n)` | `O(n)` | yes | comparator |
| Counting | `O(n + range)` | `O(range)` | yes | integers; practical only for bounded ranges |
| Radix | `O(d*n)` | buckets | yes | signed base-10 integers |

The quicksort implementation partitions into lower/equal/upper arrays and does
not mutate the input. The radix implementation separates negative values,
sorts absolute magnitudes, and restores signed order.

## Searching algorithms

```jayotee
import 'stdlib:Searching'

let sorted = Sorting.merge([7, 2, 9, 2], compare_numbers)

says Searching.linear(sorted, 9, equal_numbers)
says Searching.binary(sorted, 7, compare_numbers)
says Searching.lower_bound(sorted, 2, compare_numbers)
says Searching.upper_bound(sorted, 2, compare_numbers)
```

Binary search, lower bound, and upper bound require comparator-sorted input.
A missing exact match returns `-1`.

## Divide and conquer

`DivideAndConquer` provides named entry points and a maximum-subarray example:

```jayotee
import 'stdlib:DivideAndConquer'

let best = DivideAndConquer.maximum_subarray(
  [-2, 1, -3, 4, -1, 2, 1, -5, 4]
)

says best.sum
says best.array_data.to_json
```

The result uses half-open `start`/`finish` indexes and includes the chosen array
slice as `array_data`.

## Sieve and Fibonacci

```jayotee
import 'stdlib:NumberTheory'

says NumberTheory.sieve(30).to_json
says NumberTheory.fibonacci(10)
says NumberTheory.gcd(84, 30)
says NumberTheory.lcm(21, 6)
```

`DynamicProgramming.fibonacci` exposes the same iterative recurrence alongside
the other DP examples.

## String searching

```jayotee
import 'stdlib:StringAlgorithms'

says StringAlgorithms.kmp(
  'ABABDABACDABABCABAB',
  'ABABCABAB'
)
says StringAlgorithms.kmp_all('aaaaa', 'aa').to_json
says StringAlgorithms.rabin_karp('the quick brown fox', 'brown')
```

KMP performs linear prefix-table matching. Rabin-Karp uses a rolling polynomial
byte hash and confirms candidate windows with exact text comparison, so hash
collisions cannot produce a false match.

## Greedy algorithms

### Maximum non-overlapping intervals / activity selection

```jayotee
import 'stdlib:Greedy'

let selected = Greedy.activity_selection([
  {start: 1, finish: 4},
  {start: 3, finish: 5},
  {start: 5, finish: 7},
  {start: 8, finish: 9}
])
```

Intervals are sorted by finish time and selected when their start is no earlier
than the previous selected finish.

### Fractional knapsack

```jayotee
let result = Greedy.fractional_knapsack([
  {name: 'A', weight: 10, value: 60},
  {name: 'B', weight: 20, value: 100},
  {name: 'C', weight: 30, value: 120}
], 50)

says result.value
says result.selections.to_json
```

Items are ordered by value/weight ratio. This is not the 0-1 problem; the final
selection may include a fractional item.

### Huffman coding

```jayotee
let codes = Greedy.huffman_codes([
  {symbol: 'a', frequency: 5},
  {symbol: 'b', frequency: 9},
  {symbol: 'c', frequency: 12}
])
```

`huffman_tree` uses the persistent `Heap`; `huffman_codes` walks the resulting
binary tree and returns `{symbol, code, frequency}` records.

## Dynamic programming

### 0-1 knapsack

```jayotee
import 'stdlib:DynamicProgramming'

let packed = DynamicProgramming.knapsack_01([
  {name: 'map', weight: 1, value: 1},
  {name: 'compass', weight: 3, value: 4},
  {name: 'water', weight: 4, value: 5},
  {name: 'sandwich', weight: 5, value: 7}
], 7)

says packed.value
says packed.items.to_json
```

The result includes the full table for inspection and the reconstructed selected
items.

### Longest common subsequence

```jayotee
let result = DynamicProgramming.longest_common_subsequence(
  'AGGTAB',
  'GXTXAYB'
)

says result.sequence_length
says result.sequence
```

### Longest increasing subsequence

```jayotee
let result = DynamicProgramming.longest_increasing_subsequence(
  [10, 22, 9, 33, 21, 50, 41, 60]
)

says result.sequence_length
says result.sequence.to_json
```

The current LIS reference implementation is `O(n^2)` and reconstructs one valid
maximum subsequence. A patience-sorting implementation can be added later under
a separate name or behind the same verified API after benchmark evidence.

## Convex hull

```jayotee
import 'stdlib:Geometry'

let hull = Geometry.convex_hull([
  {x: 0, y: 0},
  {x: 1, y: 1},
  {x: 2, y: 2},
  {x: 0, y: 2},
  {x: 2, y: 0}
])
```

The monotonic-chain implementation sorts and deduplicates points, then builds
lower and upper hulls. Collinear interior points are omitted.

## Graph traversal

All weighted graph algorithms below use `AdjacencyList` unless stated otherwise.

```jayotee
import 'stdlib:AdjacencyList'
import 'stdlib:GraphAlgorithms'

let graph0 = AdjacencyList.empty(true)
let graph1 = AdjacencyList.add_edge(graph0, 'A', 'B', 1)
let graph2 = AdjacencyList.add_edge(graph1, 'A', 'C', 1)

says GraphAlgorithms.bfs(graph2, 'A').to_json
says GraphAlgorithms.dfs(graph2, 'A').to_json
```

`breadth_first` and `depth_first` are the descriptive forms; `bfs` and `dfs` are
short aliases.

## Shortest paths

### Dijkstra

```jayotee
let result = GraphAlgorithms.dijkstra(graph, 'A')
says GraphAlgorithms.distance(result, 'D', nil)
says GraphAlgorithms.path_to(result, 'D').to_json
```

Use Dijkstra only when every reachable edge weight is non-negative.

### Bellman-Ford

```jayotee
let result = GraphAlgorithms.bellman_ford(graph, 'A')
says result.negative_cycle
```

Bellman-Ford supports negative weights and reports whether another relaxation is
possible after `V-1` passes.

### Floyd-Warshall / Roy-Floyd

Floyd-Warshall consumes `AdjacencyMatrix` and returns a `Matrix` of distances:

```jayotee
let all_pairs = GraphAlgorithms.floyd_warshall(matrix_graph)
let distance = Matrix.at(all_pairs.distances, 0, 2, nil)
```

A `nil` matrix cell means unreachable.

## Heuristic search

A* accepts a named heuristic:

```jayotee
fn heuristic(vertex, goal)
  # Application-specific estimate.
  return 0
end

let result = GraphAlgorithms.a_star(graph, 'A', 'D', heuristic)
```

An admissible and consistent heuristic preserves optimal shortest-path behavior.
`greedy_best_first` orders only by the heuristic; it may find a route quickly but
is not guaranteed to find the cheapest route.

## Topological sorting

```jayotee
let result = GraphAlgorithms.topological_sort(directed_graph)
says result.order.to_json
says result.acyclic
```

The implementation uses Kahn's algorithm. A partial order with `acyclic: false`
means a directed cycle remains.

## Minimum spanning trees

```jayotee
import 'stdlib:MinimumSpanningTree'

let kruskal = MinimumSpanningTree.kruskal(undirected_graph)
let prim = MinimumSpanningTree.prim(undirected_graph, 'A')

says kruskal.total_weight
says prim.total_weight
```

Kruskal sorts edges and uses `DSU`. Prim grows a frontier with `PriorityQueue`.
Both return `connected`; disconnected input produces a minimum spanning forest
and reports `false`.

## Backtracking

```jayotee
import 'stdlib:Backtracking'

let queens = Backtracking.n_queens(8)
let solved = Backtracking.sudoku(board)
```

`n_queens` returns the first solution as one column per row. `sudoku` expects a
9x9 board with `0` for empty cells and returns `{solved, board}`.

These are clarity-first recursive solvers, not exact-cover or bitset-optimized
engines.

## Complete examples

- `examples/sorting_searching_and_divide_conquer.jyt`
- `examples/string_and_greedy_algorithms.jyt`
- `examples/dynamic_programming_algorithms.jyt`
- `examples/geometry_and_backtracking.jyt`
- `examples/graph_representations_and_traversals.jyt`
- `examples/shortest_path_algorithms.jyt`
- `examples/minimum_spanning_trees.jyt`

Each example contains an embedded executable spec and has a matching integrated
language spec under `specs/language/1337` through `1340`, plus the graph specs
`1334` through `1336`.

## Verification

```sh
tools/verify_stdlib_algorithms_ml.sh
```

Use `FULL=1` to add the self-hosted compiler lane after the normal interpreter
and Stage-0 native comparison.
