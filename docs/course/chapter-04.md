# Chapter 4 — Values and Types

A **type** classifies values and determines what operations make sense
on them. JAyoTee's type story has two layers: a small set of *scalar*
types that map directly onto machine representations, and a universal
*boxed* layer for everything structured or dynamic. Understanding this
split explains half of the compiler's back end.

## Scalars

A **scalar** is a value the machine can hold in a single register — no
internal structure to point into. JAyoTee's scalars:

| Type | Values | Machine shape |
|---|---|---|
| `Int` | whole numbers | 64-bit integer (the compiler calls this `i64`) |
| `Float` | fractional numbers | 64-bit floating point (`f64`) |
| `Bool` | `true` / `false` | one bit, stored as an integer |
| `Str` | text | pointer to immutable string data |

(Strings are "scalar-shaped" for the compiler — one pointer — even
though the text itself lives in memory.)

### Sidebar: why you will rarely see a `Float`

JAyoTee has `Float`, yet idiomatic JAyoTee code — including the compiler
itself and the flagship data-crunching examples — is overwhelmingly
integer-typed. That is a deliberate consequence of Chapter 1's
philosophy. **Floating-point** numbers approximate fractions in a
fixed number of bits, which makes their arithmetic *rounded* and
their printing genuinely subtle — the same computation can format
differently across platforms and libraries. A language whose test
culture is "compare every output byte-for-byte" (Chapter 11) and
whose bootstrap proof is "byte-identical, bit-for-bit" (Chapter 12)
prizes arithmetic that is *exact*.

So for decimal-looking data, idiomatic JAyoTee uses **fixed-point
arithmetic**: parse `"1.5"` with the builtin `parse_fixed`, which
returns the *scaled integer* 15 ("how many tenths?") of type `Int`;
compute everything in exact integer math; scale back only when
formatting the result. The repository's billion-row-challenge
examples compute `min/mean/max` temperatures this way and print
`3.0/4.0/5.0` without a single float in the arithmetic. `Float`
remains available — the ABI reserves `f64` for it — for domains that
truly need it; the design simply refuses to make approximation the
default path.

## Boxed values

Anything with structure lives in the **boxed** world. A boxed value is
allocated in memory with a small header (the "box") that records what
kind of value it is; the program passes around a pointer to the box.
Boxing is what lets one variable hold *any* shape of data, at the cost
of a pointer indirection.

JAyoTee's boxed data comes in two literal shapes:

- **Arrays** — ordered collections: `[1, 2, 3]`, indexed as `arr[0]`,
  measured with `len(arr)`, extended with `push(arr, x)` (which, per
  immutability, returns a *new* array).
- **Objects** — named-field collections (also called *records*):
  `{name: 'Ada', age: 36}`, read as `obj.name` or `get(obj, 'name')`,
  extended with `put(obj, key, value)`.

Arrays and objects nest freely, which makes boxed values a natural
match for JSON-style data. There are also `bytes` values (raw binary
data, written `b"..."`) and `nil` (the deliberate "nothing here"
value).

## Type inference and conversions

JAyoTee is **statically typed**: the compiler determines a type for every
binding *before the program runs*, and rejects programs that misuse
types. But you never write types, because of **type inference** — the
compiler deduces types from evidence:

```jayotee
let n = '8080'.to_i         # n is Int: to_i always returns Int
let s = 'port: ' + n        # s is Str: + with a string makes a string
let cfg = {port: n}         # cfg is boxed: object literals are boxed
```

The compiler knows the **signature** of every built-in function — its
parameter types and return type — from a signature table inside the
semantic-analysis stage (Chapter 7), so results like `'8080'.to_i`
get precise scalar types automatically.

Usage is evidence too. A function parameter infers `Int` when it is
used with a **number-proof** operator — `%`, `/`, or binary/unary
`-` — because those operations only make sense on numbers:

```jayotee
fn even?(n)
  return n % 2 == 0    # n infers Int: % is number-proof
end
```

`+` and `*` are deliberately *not* number-proof: `+` concatenates
strings and lists (`[1] + [2]` is `[1, 2]`) as well as adding numbers, and `*` repeats strings
(`'ab' * 3` is `'ababab'`) as well as multiplying, so neither forces
a type by itself.

When *you* want to control a type, you don't declare it — you
**convert** the value. `value.to_i` converts to an integer, and
`value.to_s` converts to a string. The same conversions are available
as `to_i(value)` / `to_s(value)` and as the scalar constructors
`Int(value)` / `String(value)`:

```jayotee
fn repeat_banner(width)
  return '=' * width.to_i
end

let port = '8080'.to_i
```

`Int(value)` aliases `to_i(value)`: integers stay exact, floats truncate toward zero (producing an arbitrary-precision `Int` when needed), booleans convert to `1` / `0`, and strings parse strictly—the entire string must be a valid integer or conversion raises a runtime error (use `Int.parse(text)` or `Text.parse_int(text)` when untrusted text may return `nil`).
`Float(value)` aliases `to_f(value)`. `Bool(value)` uses JAyoTee truthiness: only
`false` and `nil` are false, so zero, the empty string, and an empty array are
true.

String-to-integer conversion accepts an optional radix, defaulting to decimal:

```jayotee
let decimal = Int('42')
let hexadecimal = Int('ff', 16)
let binary = '101'.to_i(2)
let auto = Int('0xff', 0)
```

Explicit radices may be 2 through 36. Base 0 detects `0b`, `0d`, `0o`, and
`0x` prefixes, uses octal for an unprefixed leading zero, and otherwise uses
decimal. Invalid bases, malformed digit strings, and an explicit base paired
with a non-string value raise a runtime error. Parsed integers are exact
arbitrary-precision `Int` values, promoting past 64 bits instead of wrapping or
truncating.

Conversions carry the same information an annotation would — "this is
an `Int` from here on" — while *doing* something meaningful at
runtime, and they compose with inference: a converted value is a
proven scalar for the rest of the analysis. The compiler even leans
on this idiom in its diagnostics — pass a string where `%` needs a
number and the error suggests `.to_i` (`%` on strings is reserved for
possible future formatting).

You may notice type names like `i64` in the compiler's internal
representations in Chapters 7–10. Type *annotations* exist only as
compiler-internal machinery; they are not part of user-facing JAyoTee,
and application code should never contain them. If a piece of code
needs a specific type, reach for a conversion.

## Why the scalar/boxed split matters

The split is invisible in day-to-day JAyoTee code but decisive inside the
compiler:

- Scalars compile to *direct machine arithmetic* — an `Int` add is one
  processor instruction.
- Boxed values compile to *runtime calls* — creating an object, or
  reading `arr[i]`, calls a helper in the runtime library
  (Chapter 10) that understands the box format.

So the more precisely the compiler can infer a scalar type, the faster
the code it can emit. That is why the built-in signature table exists:
a value the type system can prove is an `Int` never pays the boxed
toll. You will see this split again as a visible seam in the MIR
(Chapter 8), where every binding is marked `i64`, `str`, `bool`, or
`boxed`.

A value that *stays* boxed still works with the polymorphic
operators: `+` and `*` on a boxed value dispatch on its runtime kind
(a number adds/multiplies, a string concatenates/repeats). That is
convenient, but each such site pays the boxed toll, which is exactly
where conversions earn their keep: one `value.to_i` turns a
runtime-dispatch site into static scalar code. The read-only
`jayotee advise` tool reports sites where a value stays boxed and
flows into runtime dispatch (its coverage is growing; today it
reports boxed `*` sites), with the exact conversion that would
make it static — and the opt-in strict mode
(`HEY_STRICT_DISPATCH=1`) turns those sites into diagnostics that
offer the same options (`x.to_i * 4` for arithmetic, `x.to_s * 4`
for repetition) instead of dispatching at runtime.

## Discussion questions

1. Dynamically typed languages (Python, JavaScript) effectively box
   *everything*. What do they gain? Measure the cost: how many machine
   steps might `a + b` take if both operands must be unboxed first?
2. JAyoTee infers `let n = s.to_i` as `Int` because the builtin's
   signature is known. What could the compiler do if `to_i` might
   fail on bad input? (Look back at "Errors and results" in
   Chapter 3.)
3. Immutable arrays mean `push` returns a new array. Propose an
   implementation trick that avoids copying the whole array every
   time, and one program pattern where naive copying would hurt.
