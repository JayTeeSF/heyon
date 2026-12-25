# Chapter 1 — What Is Heyon?

Heyon is a general-purpose programming language with two headline
commitments:

1. **One meaning, everywhere.** A Heyon program has exactly one meaning,
   produced by exactly one compiler pipeline. There are no dialects, no
   "interpreter says one thing, compiler says another."
2. **Concurrency you can reason about.** Instead of threads sharing
   memory, Heyon programs are built from *immutable values* and isolated
   *actors* (both defined in a moment, and covered fully in Chapter 5).

Before any jargon, here is a complete Heyon program:

```heyon
program
  says 'hello, world'
end
```

Save that as `hello.hey`, compile and run it, and it prints
`hello, world`. The `program ... end` block is the entry point — the
place execution starts. `says` prints a value followed by a newline.

## Three design values

**Stability before speed.** Heyon's designers ordered their goals
deliberately: first make the language *correct* (one pipeline, heavily
tested), then make it *fast*. Because the whole compiler is verified by
an executable test suite (Chapter 11), aggressive optimization work can
happen later without fear of silently changing what programs mean.

**Immutability by default.** A *value* in Heyon — a number, a string, a
list — cannot be changed in place. Operations that look like
modification produce a *new* value instead. If that sounds wasteful,
hold the thought until Chapters 4 and 5: immutability is what makes
Heyon's concurrency model safe, and the implementation is engineered so
that the cost is small.

**The compiler is written in Heyon.** This property is called
**self-hosting**: the Heyon compiler is itself a Heyon program. Nearly all
of the compiler lives in ordinary Heyon source files you can read with
the skills this book teaches. Self-hosting is both a philosophical
statement (the language is powerful enough for serious systems work)
and a practical test (every compiler bug is also a language bug the
team feels immediately). Chapter 12 explains the chicken-and-egg
puzzle this creates and how Heyon solves it.

## What "one pipeline" means

Many languages ship several ways to run a program — an interpreter for
quick scripts, a compiler for production, maybe a just-in-time engine.
Each one is a chance for behavior to differ. Heyon has a single route:

> Heyon source → parse → analyze → lower → emit LLVM → link → executable

Every stage of that route is the subject of a chapter in this book.
Even Heyon's interactive prompt (the *REPL*, Chapter 11) runs your input
through the same pipeline — it just does so very quickly.

The only native (non-Heyon) code in the system is deliberately boring: a
small **runtime** library written in C that provides services like
actor scheduling and memory management (Chapter 10), and a thin
launcher that invokes the system linker. Neither contains any language
*semantics* — no parsing, no typing rules, no evaluation logic. The
rule the project enforces is: **all language meaning lives in Heyon
source.**

## Discussion questions

1. Python ships both an interpreter (CPython) and several JIT
   compilers. What kinds of bugs become possible that Heyon's
   one-pipeline rule makes impossible? What does Python gain in
   exchange?
2. "Self-hosting is a practical test of a language." Argue for or
   against, using a language you know that is *not* self-hosted.
3. Why might a language team choose *stability before speed*? When
   would the opposite ordering make sense?
