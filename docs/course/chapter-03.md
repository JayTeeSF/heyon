# Chapter 3 — A Tour of the Language

This chapter teaches enough Jayotee to read every example in the rest of
the book. Jayotee's surface syntax is deliberately small and line-oriented:
one statement per line, blocks closed with `end`, no semicolons. The
single exception is bracket continuation: a statement keeps going
across lines while a `(`, `[`, or `{` it opened is still unclosed, so
a call with a long argument list or a literal can be laid out
vertically:

```jayotee
Web.serve(routes, {
  host: "0.0.0.0",
  port: 8080
})
```

There is no other continuation syntax — single-line code parses
exactly as it always did, and forgetting a closer is a precise error
(`unterminated '(' opened on line N`).

## Programs, bindings, and functions

```jayotee
fn double(n)
  return n + n
end

program
  let x = 21
  says double(x)
end
```

- `program ... end` is the entry point.
- `let` introduces a **binding** — a name for a value. Bindings are
  how Jayotee talks about "variables," but remember from Chapter 1 that
  values themselves are **immutable** (never modified in place).
- `set x = ...` rebinds an existing name to a *new* value. `let`
  creates; `set` replaces. The old value is not altered — the name
  simply points at a different value now.
- `fn name(params) ... end` defines a function; `return` exits it with
  a value.

## Printing

| Form | Effect |
|---|---|
| `says expr` | print the value, then a newline |
| `print expr` | print the value, no newline |

## Strings

Jayotee has two string literal forms with different superpowers:

- **Single-quoted** strings are *raw*: backslashes and `#{...}` are
  literal text. Only two escapes are recognized — `\'` for a quote and
  `\\` for one backslash. Good for text full of backslashes, or for
  writing *about* interpolation without triggering it.
- **Double-quoted** strings support **escape sequences** — notations
  like `\n` (newline) and `\t` (tab) that stand for characters you
  cannot conveniently type — and **interpolation**: the form
  `#{expression}` evaluates the expression and splices its text into
  the string.

```jayotee
program
  let name = 'world'
  says "hello, #{name}!\n(second line)"
end
```

Strings are joined with `+`, and mixed joins format numbers
automatically: `'count: ' + 3` is `'count: 3'`. `*` with an integer
repeats a string: `'ab' * 3` is `'ababab'`. To convert deliberately,
use the Ruby-style conversions `value.to_i` (to integer) and
`value.to_s` (to string) — Chapter 4 makes them central.

## Control flow

```jayotee
program
  let n = 7
  if n > 5
    says 'big'
  else
    says 'small'
  end

  let i = 0
  while i < 3
    says "tick #{i}"
    set i = i + 1
  end
end
```

`if`/`else`, `while`, and `until` (loop until a condition becomes
true) all close with `end`. Conditions combine with `and` and `or`,
which **short-circuit**: the right side is only evaluated if the left
side has not already decided the answer.

When there are more than two possibilities, `elsif` adds another
condition to the same `if`, and the whole chain still closes with one
`end`:

```jayotee
if score >= 90
  says 'A'
elsif score >= 80
  says 'B'
elsif score >= 70
  says 'C'
else
  says 'F'
end
```

Jayotee tries the conditions from top to bottom and runs only the first
one that holds; the `else` part runs when none does, and it can be
left out. Writing `elsif c` means exactly the same as writing `else`
followed by a nested `if c`; the compiler turns it into that nested
form before anything else looks at it. (It is spelled `elsif`, as in
Ruby; `elif` and `else if` are not Jayotee.)

When every test compares one value against fixed choices, `case` says
so directly:

```jayotee
case status
when 'ok', 'done'
  says 'finished'
when 'failed'
  says 'retry'
else
  says 'unknown'
end
```

The value after `case` is computed once. Each `when` lists one or more
values separated by commas, and its body runs when the value equals
(`==`) any of them. Only the first matching `when` runs: there is no
fall-through into the next one, so no `break` is needed. The `else`
part runs when no `when` matches; without an `else`, nothing runs.
Listing the same number or string in two `when`s of one `case` is an
error reported at its line, as is a `when` outside a `case` or an
`elsif` outside an `if`. Under the hood a `case` is the same `if` and
`elsif` chain you could write by hand, testing a hidden variable that
holds the value.

`for` loops iterate over the elements of a collection (collections are
defined in the next chapter):

```jayotee
for item in items
  says item
end
```

## Modules and imports

Code is organized into **modules** — named source files whose
functions are used with a qualified name:

```jayotee
import 'stdlib:Text'

program
  says Text.contains?('seaside', 'sea')
end
```

`import 'stdlib:Text'` makes the standard-library module `Text`
available; `Text.contains?` calls its `contains?` function. Import
paths are case-sensitive on every platform: the spelling must match
the module file's canonical CamelCase name, so `'stdlib:text'` is a
compile-time casing error even on a filesystem that would tolerate
it. By
convention, functions returning true/false end with `?`. The
**standard library** (`stdlib/`) ships modules for text, files,
processes, networking, JSON, and more — and, because Jayotee is
self-hosted, the compiler's own stages (`HeyParser`, `HeyLlvm`, …) are
simply more stdlib modules.

## Errors and results

Operations that can fail — opening a file, parsing a number from user
input — return a **result**: a value that is either a success carrying
the answer or a failure carrying an explanation, which the caller must
inspect. This makes failure part of a function's visible contract
rather than an invisible exception. You will see result-shaped values
throughout the standard library (e.g. a process run returns a record
whose `ok` field is true or false — records are defined in Chapter 4).

## Discussion questions

1. Jayotee separates `let` (create) from `set` (rebind). What class of
   bug does this distinction catch that a single `=` cannot?
2. Raw single-quoted strings keep backslashes literal. When is that a
   feature? (Hint: Chapter 9 embeds one language inside another, and
   its literals are full of `\` and `"`.)
3. Compare `?`-suffixed predicate names to another convention you know
   (e.g. `is_`-prefixes). What are the trade-offs?
