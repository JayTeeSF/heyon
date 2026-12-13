# JSON Codecs

JSON is standard-library porcelain over JAyoTee-lang core values.

JAyoTee-lang owns immutable core values:

```text
map/record
array
string
bytes
number
bool
nil
```

Object and array literals are core map/array values:

```jayotee
let user = {name: 'Ada', visits: 1}
let tags = ['json', 'codec']
```

JSON encoding and decoding belongs to the standard library:

```jayotee
import 'stdlib:Json'

let user = Json.decode("{\"name\":\"Ada\"}")
let text = Json.encode(user)
```


## Canonical JSON for hashes and lockfiles

Canonical encoding belongs to this same module; there is no second JSON module to learn. Use it when encoded bytes are hashed, signed, compared, or committed to a lockfile:

```jayotee
import 'stdlib:Json'

let metadata = {version: '0.1.0', name: 'example_web'}
let bytes = Json.encode_canonical(metadata)
let file_text = Json.encode_canonical_line(metadata)
```

`Json.encode_canonical` recursively sorts object keys, preserves array order, and uses the ordinary JSON codec for strings, numbers, booleans, and nil. `Json.encode_canonical_line` adds exactly one trailing newline for metadata files.

Ordinary application responses should continue using `Json.encode`; canonical ordering is a byte-stability contract, not a presentation preference.

## Current compatibility bridge

The starter facade currently delegates to compatibility runtime helpers:

```jayotee
module Json
  fn decode(text)
    return json(text)
  end

  fn encode(value)
    return value.to_json
  end
end
```

Public JAyoTee code should use `stdlib:Json` at codec boundaries, bracket/property syntax for structured values, and `value.to_json` when JSON text is needed.

## Immutability rule

JSON codecs must not introduce mutable shared objects. Decoding creates core immutable values. Transformations such as `put`, `delete`, `merge`, and `push` return new values.

## JSON Lines

Newline-delimited records use the separate `stdlib:Jsonl` facade:

```jayotee
import 'stdlib:Jsonl'

let records = Jsonl.read('events.jsonl')
Jsonl.write_atomic('events.sorted.jsonl', records)
```

`jsonl` owns framing and file operations; ordinary `json` continues to own one JSON value.

## Typed compiler boundary

The compiler preserves parse and stringify intent through semantic HIR and ABI MIR. This matters for scalar dynamic values as well as records:

```jayotee
let value = Json.decode('0.1')
says value.to_json  # 0.1
```

Backends consume the MIR type rather than re-inferring whether `json(value)` means parsing or encoding.

## Future work

- Real package-style import: `import json`.
- Parser options as ordinary library values.
- Alternative third-party JSON packages without new syntax.

## Floating-point text

Finite floats use the shortest decimal representation that parses back to the
same IEEE-754 value. JAyoTee also preserves the distinction between a float and an
integer at its own JSON boundary:

```jayotee
let values = [0.1, 1.0, -0.0, 100000.0, 0.0000001]
says values.to_json
# [0.1,1.0,-0.0,1e5,1e-7]
```

Whole-valued floats therefore retain `.0`, and negative zero remains `-0.0`.
Exponent text omits redundant `+` signs and leading zeros. NaN and Infinity are
not JSON numbers; attempting to encode either is a runtime error rather than an
invalid `nan` or `inf` token.

Runtime resources are not data either. Encoding a file, mapping, pipe, process,
socket, listener, TLS or cancel handle, an actor, an actor definition, or a
function is a runtime error naming the kind (for example `Json.encode refuses
io_handle; it is a runtime resource, not data`); it is never a silent `null`.
Encode the data you mean instead, such as a path or an actor's name. Displaying
a container with `says` or `to_s` shows each resource as itself (`#<file:...>`,
`#<actor:...>`).
