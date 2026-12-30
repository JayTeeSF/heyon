# Heyon developer documentation

Heyon is an immutable, native application language built around ordinary values, functions, lexical modules, isolated actors, stateless workers, and explicit effects.

Start here:

## Learning paths

1. [Why Heyon?](why-heyon.md)
2. [Quick start](00-quick-start.md)
3. [Tour of Heyon](02-tour-of-heyon.md) & [Browser playground](04-browser-playground.md)
4. [Language guide](01-language-guide.md)
5. [Language reference](13-language-reference.md)
6. [Modules and imports](modules-and-packages.md)
7. [Operators and arithmetic](operators-and-arithmetic.md)
8. [Idiomatic speed and `--warn-boxed`](idiomatic-speed-and-warn-boxed.md)
9. [Verifying your apps](verifying-your-apps.md)
10. [Under the hood: every compiler & runtime concept](../UNDER-THE-HOOD-COMPILER-CONCEPTS.md)

The public manual describes the settled language contract owned by the frontend. [Implementation status](implementation-status.md) records implementation and release availability without changing the language rules.

## Core ideas

- Every ordinary binding is immutable.
- Arrays and objects are immutable values; create updates with spread literals or collection functions.
- Receiver-looking calls are resolved lexically and become ordinary function calls with the receiver as argument one.
- Every module declares an explicit public `exposes` surface.
- Imports choose qualified, unqualified, dotted, prefix, infix, or other forms at compile time.
- Operators have one registry-defined spelling, precedence, associativity, meaning, and lowering contract.
- Actors own mutable state and process one message at a time.
- Workers are stateless; Jobs add receipts, retries, cancellation, durability, and metrics.
- One frontend produces tokens, syntax, resolved names, HIR, MIR, and machine code for every execution lane.

## Public documentation policy

Developer pages teach durable source behavior. They do not document compiler workarounds, branch names, campaign counts, or internal compatibility paths. Operational evidence belongs in [Implementation status](implementation-status.md), the maintainer docs, and the published dailies.
