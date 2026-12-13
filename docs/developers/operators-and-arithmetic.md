# Operators and arithmetic

JAyoTee's operator set is closed. One machine-readable registry owns spelling, forms, precedence, associativity, overridability, semantic operation, failure behavior, HIR meaning, MIR lowering, and LLVM/runtime implementation.

## Complete operator surface

| Family | Operators |
|---|---|
| Arithmetic | `+` `-` `*` `/` `%` `**` |
| Comparison | `==` `!=` `<` `<=` `>` `>=` |
| Boolean | `&&` `||` `and` `or` `not` `!` |
| Bitwise | `&` `|` `^` `<<` `>>` |
| Range | `..<` `..` |
| Spread/rest | `...` |
| State update | `=` `+=` `-=` `*=` `/=` `%=` after `set` only |
| Postfix | member `.`, call `()`, index `[]` |

Pipeline, null-coalescing, ternary, `&&=`, and `||=` are not part of the language.

## Precedence

From loosest to tightest:

| Level | Forms |
|---:|---|
| 1 | `and` `or` |
| 2 | `not` |
| 3 | `||` |
| 4 | `&&` |
| 5 | `==` `!=` |
| 6 | `<` `<=` `>` `>=` |
| 7 | `..<` `..` and structural `...` forms |
| 8 | `|` |
| 9 | `^` |
| 10 | `&` |
| 11 | `<<` `>>` |
| 12 | `+` `-` |
| 13 | `*` `/` `%` |
| 14 | `**` |
| 15 | prefix `!`, prefix `-`, `await`, `spawn` |
| 16 | member, call, and index postfix forms |

`set` is a statement, not an assignment expression. State-update delimiters are parsed only in that statement form and do not create Ruby-style assignment-expression ambiguity.

Important groupings:

```jayotee
!a == b       # (!a) == b
not a == b    # not (a == b)
a && b || c   # (a && b) || c
a and b or c  # (a and b) or c
left.mask & right.mask
items[index] << shift
```

The parser records these structures. HIR, MIR, and LLVM never split source text to rediscover them.

## Arithmetic behavior

```jayotee
2 + 3 * 4
10 / 3
7 % 2
2 ** 8
4.0 ** 0.5
```

Whole-number division truncates toward zero, and `%` is integer modulo (`Int % Int` — decimal modulo is refused at compile time when operand types are known, and fails at run time otherwise):

```jayotee
-7 / 2  # -3
```

Whole-number division by zero is an error. Decimal division follows floating-point rules; converting a non-finite decimal to a whole number is an error.

Whole-number overflow widens rather than silently wrapping:

```jayotee
9223372036854775807 + 1
# 9223372036854775808
```

When `HeyMirFacts` proves an expression fits signed 64-bit bounds, it runs in raw `i64` CPU registers; unbounded integers run in a single 64-bit register via 63-bit Least Significant Bit (`LSB`) `InlineInt` (`[-2^62, 2^62 - 1]`, zero heap allocation) and promote to a heap `BigInt` on hardware overflow.

`Math.pow` and `**` preserve a whole result when the mathematics stays whole. Fractional or negative exponents may produce decimals. A complex result is rejected rather than silently producing a complex value or NaN.

Exponentiation is non-associative:

```jayotee
2 ** 3 ** 2  # syntax error: parenthesize the intended reading
```

Write `(2 ** 3) ** 2` or `2 ** (3 ** 2)` explicitly.

## What `+` joins

`+` follows one rule, the text-join rule:

| Left | Right | Result |
|---|---|---|
| number | number | the sum |
| String | any value except Bytes | text: the other side is rendered and joined |
| any value except Bytes | String | text |
| Bytes | Bytes | the two byte strings joined |
| list | list | a new list: the left list's elements, then the right list's |

```jayotee
[1, 2] + [3]        # [1, 2, 3]
let items = []
set items = items + [{id: 7}]   # a one-element list
'n=' + [1, 2]       # 'n=[1,2]': a String on either side joins text
'missing: ' + nil   # 'missing: nil'
```

List concatenation makes a new list; neither operand changes. Every other pair is an error: `true + 1`, `nil + 1`, `{a: 1} + 1`, `[1] + 5`, `bytes('a', 'utf-8') + 1` and `bytes('a', 'utf-8') + 'b'` (decode the Bytes first). The compiler refuses such a pair, naming its file, line and column, when it knows both operand types; when an operand is only known at run time, the program fails there with the same rule. Before `0.99.613a`, `list + list` and every unrecognized pair silently turned both sides into text.

## Boolean operators

All boolean forms short-circuit. `&&` and `||` are value-oriented tight forms. `and` binds tighter than `or` (matching `&&` over `||`) as readable control-flow forms. `not` is intentionally looser than comparison; `!` is tight.

## Bitwise operators

Bitwise operators use two's-complement integer semantics and lower directly to native `i64` instructions (`and`, `or`, `xor`, `shl`, `ashr`) when operands and shift counts are bounded:

```jayotee
0b1100 & 0b1010  # 0b1000
0b1100 | 0b0011  # 0b1111
0b1100 ^ 0b1010  # 0b0110
1 << 5           # 32
32 >> 3          # 4
```

- A negative shift count (`x << -1` or `x >> -1`) fails fast with exit status `70`.
- Left shifts (`<<`) that exceed 63 signed bits promote cleanly to `BigInt` rather than wrapping or trapping; right shifts (`>>`) are arithmetic floor shifts (`>>` by 63 or more on a 64-bit value yields `0` or `-1`).
- For explicit fixed-width unsigned 64-bit word operations (`u64_add`, `u64_mul`, `u64_shr`, `ctz64`, `clz64`, `popcount64`, `bswap64`), use `stdlib:Bits`.

Field access, calls, and indexing bind before surrounding bitwise operations. Shifts bind tighter than `&`, which binds tighter than `^`, which binds tighter than `|`.

## Ranges and spread

```jayotee
1 ..< 5  # 1, 2, 3, 4
1 .. 5   # 1, 2, 3, 4, 5

[...items, next]
{...record, status: 'ready'}
```

`...` is also the rest/spread spelling in parameters and calls. Parser context selects the structural form.

## State updates are statements

Ordinary bindings never change:

```jayotee
let count = 0
set count += 1  # error: count is a fixed binding
```

An actor-owned state slot may change while the owner processes a message:

```jayotee
actor Counter
  state count = 0

  receive message
    set count += 1
  end
end
```

The target must be private state owned by an actor, monitor, or supervisor. Locals, parameters, object fields, list elements, module bindings, and globals are not update targets.

## Module-provided operator meaning

```jayotee
module MathExtensions
  fn pow(base, exponent)
    # implementation
  end

  exposes pow forms: [:qualified, :unqualified, :infix] infix: '**'
end
```

An import may select which binding supplies an overridable symbol in one file. It never changes that symbol's spelling, precedence, associativity, or operand form.
