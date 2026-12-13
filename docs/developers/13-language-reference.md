# JAyoTee language reference

This page is the compact source-language reference. It describes the settled contract consumed by the restructured frontend.

## Source structure

A source file may contain:

```text
imports
module declarations
function declarations
actor declarations
worker declarations
job declarations
spec blocks
one program block
```

Comments begin with `#` outside strings.

## Names

A name begins with a letter or underscore and continues with letters, digits, or underscores. Function names may end in `?` or `!`. A name cannot be punctuation alone and cannot begin with a digit.

Examples:

```text
user
read_source_text
ready?
save!
_private_helper
```

## Literals

```jayotee
nil
true
false
42
3.5
'raw string'
"interpolated #{value}"
[1, 2, 3]
{name: 'Ada', active: true}
```

Binary/hexadecimal literal support and exact numeric spellings are defined by the tokenizer registry and conformance specs.

## Bindings, destructuring, and state

```jayotee
let name = expression
let [first, second] = pair
let {id, title} = record
```

A `let` binding never changes, and both `let` and `for` accept array and record destructuring patterns. `set` is a statement for actor/monitor/supervisor state slots (and local loop accumulators):

```jayotee
set count = expression
set count += expression
set count -= expression
set count *= expression
set count /= expression
set count %= expression
```

There is no assignment expression.

## Source files and `.jytx`

Ordinary programs use `.jyt`. Files ending in `.jytx` are first-class template/component files lowered directly by the frontend with 1:1 original source spans and content-addressed caching. You can import or run a `.jytx` file anywhere you use a `.jyt` file.

JAyoTee keeps its global prelude deliberately slim: file, time, crypto, environment, and process helpers live in explicit standard library modules (`Files.read_text`, `Time.now_ns`, `Env.fetch`, `Crypto.sha256_text`, `Secret.equal?`). Legacy bare globals are retired; `jayotee fix PATH` rewrites older scripts automatically.

## Functions

```jayotee
fn name(required, optional = value, ...rest, named:, named_optional: value, ...named_rest)
  body
end
```

Defaults evaluate left to right. Functions are callable values and may be stored in arrays/objects or transported in actor/Job payloads. JSON encoding rejects callables.

A bound callable captures leading arguments in an owned environment:

```jayotee
let add_ten = bind(add, 10)
```

## Modules

```jayotee
module Name
  declarations
  exposes public_name forms: [:qualified, :unqualified, :dotted]
end
```

A module's `exposes` declarations are its complete public surface. Omitted declarations are not public. `private fn` makes an internal declaration explicit.

An exposed named function may declare an operator form:

```jayotee
exposes pow infix: '**'
```

## Imports

```jayotee
import 'stdlib:Module'
import './relative.jyt'
import '../relative.jyt'
import 'pkg:example/main'

import './module.jyt' as Alias
import './module.jyt' exposing: [name]
import './module.jyt' exposing: [old_name as new_name]
import './module.jyt' exposing: *
import './module.jyt' exposing: [name] forms: [:dotted]
import './module.jyt' exposing: * conceals: [name]
```

- Bare import creates qualified access.
- `as` renames the module binding.
- `exposing:` adopts public bindings into lexical scope.
- `old as new` aliases one selected binding.
- `forms:` narrows the forms adopted from the module exposure.
- `conceals:` removes selected adopted/default bindings.
- Import effects are file-local.
- Re-export is explicit.

Selector lists are compile-time literals. Reusable surfaces use facade modules; runtime values cannot manufacture lexical imports.

## Field, index, call, and receiver forms

```jayotee
value.field
value[key]
call(arg, named: value)
receiver.call(arg)
```

A receiver call resolves statically to a selected function with the receiver as the first argument. A field access is not a method lookup. In a chain, each segment resolves independently.

```jayotee
let obj = {name: 'Ada'}
let cards = [obj, {name: 'Grace'}]
says obj.name
says cards.length
```

See [Object field access](object-field-access.md) for field precedence and accessor fallback, and [Reserved words](reserved-words.md) for legal source names.

## Arrays and objects

Create updated values rather than mutating:

```jayotee
[...items, next]
{...record, status: 'ready'}
```

Use collection functions such as `put`, `remove`, `push`, and `merge` when their intent is clearer.

## Control flow

```jayotee
if condition
  body
elsif other_condition
  body
else
  body
end

case subject
when value, other_value
  body
when third_value
  body
else
  body
end

for item in items
  body
end

while condition
  body
end

return expression
```

`elsif condition` continues an `if`: the conditions are tried in order, the first that holds runs its body,
and `else` (optional) runs when none holds. One `end` closes the whole chain. `elsif c` means exactly
`else` followed by a nested `if c` that shares that `end`.

`case subject` computes the subject once and runs the first `when` arm that lists a value equal (`==`) to
it. A `when` may list several values separated by commas. Arms never fall through to the next one. `else`
(optional) runs when no arm matches; with no match and no `else`, nothing runs. A `case` means exactly
`let <hidden> = subject` followed by `if <hidden> == value or <hidden> == other_value`, `elsif <hidden> ==
third_value`, and so on, where `<hidden>` is a compiler-chosen name that never collides with a name the
program uses.

These are refused at their line: an `elsif` outside an `if`, a `when` outside a `case`, a statement between
`case` and its first `when`, a `case` with no `when`, and an Int or String literal listed in two arms of
one `case`. `elif` and `else if` are not JAyoTee spellings.

Actors add `receive`, `send`, lifecycle, link, monitor, and supervision forms. Workers/Jobs are documented separately.

## Truthiness

Only `false` and `nil` are falsey. Everything else is truthy.

## Operator set

| Family | Operators |
|---|---|
| Arithmetic | `+` `-` `*` `/` `%` `**` |
| Comparison | `==` `!=` `<` `<=` `>` `>=` |
| Boolean | `&&` `||` `and` `or` `not` `!` |
| Bitwise | `&` `|` `^` `<<` `>>` |
| Range | `..<` `..` |
| Spread/rest | `...` |
| State update statements | `=` `+=` `-=` `*=` `/=` `%=` after `set` |
| Member/index/call | `.` `[]` `()` |

The tokenizer emits `-` without deciding whether it is prefix or infix. Parser context chooses the form. Precedence and associativity come from the operator registry. Imports may select the meaning of an overridable operator in one file; imports cannot alter parse shape.

Important settled groupings:

```jayotee
!a == b       # (!a) == b
not a == b    # not (a == b)
a && b || c   # (a && b) || c
a and b or c  # (a and b) or c
```

`**` is non-associative. Parenthesize chained exponentiation.

### Casts convey type, annotations do not

JAyoTee is fully typed and the compiler fully recognizes and enforces every type.
What changes is only *how a type is indicated in user-facing source*: instead of a
written `-> type` annotation (no `-> bool`/`-> i64` in user code), a value is
**cast**, and the compiler reads the exact same type off the cast. This is a
notation change, never a weakening of the type system — the type is every bit as
real as if it had been written out.

| Cast | Result type inferred | Notes |
|---|---|---|
| `!!x`  | `Bool`  | double-not — negates to boolean, then back: a boolean cast. `!x` is one negation; `!!x` is the idiomatic cast to `true`/`false`. |
| `x.to_i` | `Int` (scalar `i64`) | the compiler picks the representation (`i64` vs boxed); user code never spells the width. |
| `x.to_s` | `Str` | |
| `x.to_f` | `Float` | |

The callable scalar constructors are aliases for JAyoTee's strict conversions:
`Int(value)` uses `to_i`, `Float(value)` uses `to_f`, and `String(value)` uses
`to_s`. `Bool(value)` applies JAyoTee truthiness: only `false` and `nil` become
false; `0`, `''`, and empty collections are true. On text, `to_i`, `Int`, `to_f`,
and `Float` parse strictly: the whole string must be a valid number or conversion
fails at run time. Use `Int.parse(text)` / `Float.parse(text)` (or `Text.parse_int`)
for untrusted text that may not be a valid number, and `BigInt.parse(text, radix)`
when you need arbitrary-precision parsing with explicit radices.

Out-of-bounds indexing on arrays, strings, and `Bytes` fails fast at run time
instead of returning `nil`. Compare wrapped secrets with constant-time
`Secret.equal?(a, b)` rather than `==` or `!=` (which triggers the
`[secret_equality]` warning).

`Int(value, base)` and `to_i(value, base)` accept a string and an optional
radix. The default is 10; explicit radices are 2 through 36. Base 0 detects
`0b`, `0d`, `0o`, and `0x` prefixes, treats an unprefixed leading zero as
octal, and otherwise parses decimal. Matching prefixes are accepted with an
explicit radix. Invalid radices, a radix applied to a non-string value, and
malformed integer text are runtime errors. Oversized integer text widens to an
exact arbitrary-precision `Int` rather than saturating or wrapping, and fails
fast with a 64-bit boundary error when a native `i64` slot is required.

`fn f(x) return !!x end` infers `-> Bool` with no annotation, exactly as
`fn g(x) return x.to_i end` infers `-> Int`. This keeps representation decisions
in the compiler and out of user-facing code.

Because the type is fully real, the compiler's own IR **does** carry it: the HIR/MIR
goldens (`specs/ir/*.hir`) print `-> bool`, `-> i64`, `-> str`, `-> boxed`, etc. That
is the rule working, not a violation of it — the type was *read off the code*, never
written by hand. When inference sharpens (a `has?`/`!!` result that once printed
`-> i64` now prints `-> bool`; a `nil`/object return now prints `-> boxed`), the IR
goldens legitimately shift. Regenerate them to match; do not mistake the sharper type
for unrelated drift, and never strip `-> type` out of the IR — user *source* omits the
annotation, the *compiler* still knows the type.

## Numeric behavior

- Whole-number division truncates toward zero.
- Whole-number division by zero is an error.
- Decimal arithmetic follows floating-point behavior.
- Whole-number overflow widens rather than silently wrapping.
- `%` requires two `Int` operands; `**` accepts `Int` and `Float` operands.
- `to_f()` converts a whole number to a decimal.
- Bitwise and shift operators require whole-number semantics.

## Ranges

```jayotee
1 ..< 5  # excludes 5
1 .. 5   # includes 5
```

## Strings and multiline input

Double quotes support interpolation and standard escapes. Single quotes are raw except for quote/backslash escapes. Fenced/heredoc forms are described in [Multiline strings](multiline-strings.md).

The parser continues a statement while `(`, `[`, or `{` remains open. There is no trailing-operator continuation rule.

## Specs

```jayotee
spec 'description'
  expect stdout "expected\n"
  expect stderr 'message'
  expect exit 1
end
```

Run embedded specs with:

```sh
./bin/jayotee test file.jyt
```

## Compiler contract

```text
source -> tokens -> Core AST -> resolved names -> Typed HIR -> MIR-SSA -> HeyMirVerify -> LLVM SSA + ThinLTO OS PAL
```

No stage after name resolution may reinterpret raw source to rediscover syntax or binding decisions.
