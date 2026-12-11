# Lazy integer ranges

Jayotee half-open ranges use `start..<stop`. They are immutable values and exclude
`stop`, matching the common indexing shape where `0..<items.length` visits every
valid index.

```jayotee
let indexes = 0..<10

for index in indexes
  says index
end
```

The range stores only its bounds. Iteration, `length`, and integer indexing derive
values directly and do not allocate an intermediate array:

```jayotee
let pages = 3..<7
says pages.length # 4
says pages[0]     # 3
says pages[3]     # 6
```

The explicit standard-library API is available from `stdlib:Ranges`:

```jayotee
import 'stdlib:Ranges'

let pages = Ranges.until(3, 7)
says Ranges.includes?(pages, 6)
says Ranges.to_array(pages).to_json
```

`Ranges.to_array` is the explicit materialization boundary. Descending bounds
currently produce an empty range; stepped and descending ranges are future
extensions rather than implicit behavior.

## Direct-loop optimization

When a `for` loop consumes a half-open range expression directly, the LLVM
consumer lowers the bounds to scalar control flow:

```jayotee
let total = 0
for value in 0..<1_000_000
  set total = total + value
end
```

The start and stop expressions are evaluated once. The loop keeps the current
integer in an unboxed native slot and does not create a range object, temporary
array, or boxed element. Storing a range in a variable still preserves the lazy
boxed value described above; both forms have the same immutable language
semantics.
