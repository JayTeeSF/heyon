# Iteration and higher-order collections

Jayotee keeps common synchronous iteration concise while making parallel work an
explicit choice.

```jayotee
import 'stdlib:Collections'
import 'stdlib:Iteration'

fn show_index(index)
  says index
  return index
end

fn show_value(value)
  says value
  return value
end

fn show_pair(value, index)
  says index + ': ' + value
  return value
end

fn double(value)
  return value * 2
end

fn add(total, value)
  return total + value
end

program
  3.times(show_index)

  let values = [10, 20, 30]
  values.each(show_value)
  values.each_with_index(show_pair)

  let doubled = values.map(double)
  let total = values.reduce(0, add)

  says doubled.to_json
  says total
end
```

`times` yields zero-based indexes. `each` yields each item.
`each_with_index` yields `(item, zero_based_index)`. Both `each` forms return the
original collection, while `map` returns a new collection and `reduce` returns
the accumulated value. None mutates its receiver.

Bare `.map`, `.filter`, and `.each` are synchronous. Parallel streams require an
explicit worker count and a terminal collection operation:

```jayotee
import 'stdlib:Streams' exposing: [map, collect] forms: [:dotted]

let pending = values.map(double, workers: 4)
let doubled_in_parallel = pending.collect()
```

The visible `workers:` option prevents a normal collection expression from
silently becoming asynchronous. Use synchronous operations for small or cheap
transformations; use bounded streams when callback work is independent and
large enough to justify scheduling overhead.

The receiver forms lower to ordinary imported functions:

```jayotee
3.times(show_index)                    # Iteration.times(3, show_index)
values.each(show_value)                # Collections.each(values, show_value)
values.each_with_index(show_pair)      # Collections.each_with_index(...)
values.map(double)                     # Collections.map(values, double)
values.reduce(0, add)                  # Collections.reduce(values, 0, add)
```
