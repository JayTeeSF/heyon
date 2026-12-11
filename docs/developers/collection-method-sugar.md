# Collection receiver syntax

Receiver syntax is an import form, not prototype mutation. Select the collection functions and permit dotted form explicitly:

```jayotee
import 'stdlib:Collections' \
  exposing: [uniq, includes?, empty?, take, sort] \
  forms: [:dotted]

let names = ['Ada', 'Ada', 'Lin']
says names.uniq.to_json
says names.includes?('Lin')
says names.empty?
```

The resolver lowers:

```jayotee
names.uniq
names.includes?('Lin')
```

into ordinary calls:

```jayotee
uniq(names)
includes?(names, 'Lin')
```

The receiver is argument one. Direct qualified calls remain direct:

```jayotee
import 'stdlib:Collections'

says Collections.uniq(names).to_json
```

## Chaining

A receiver chain may begin with a variable, literal, index, call result, or previous receiver call:

```jayotee
import 'stdlib:Collections' \
  exposing: [sort, take, first] \
  forms: [:dotted]

let first = load_records()
  .sort(compare_records)
  .take(2)
  .first(nil)
```

Each segment resolves separately and becomes a nested ordinary call.

## Eager versus parallel operations

Ordinary collection transforms are synchronous and eager. Parallel work is explicit through workers, Jobs, or Streams:

```jayotee
import 'stdlib:Streams' exposing: [map, collect] forms: [:dotted]

let transformed = values
  .map(transform, workers: 4)
  .collect()
```

Imports control the receiver vocabulary in each file. Jayotee does not patch a global method table.
