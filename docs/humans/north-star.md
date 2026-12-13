# JAyoTee north star

JAyoTee should make fast native applications readable, immutable by default, concurrency-safe, and operationally honest.

## Language

```text
immutable bindings
+ ordinary immutable values
+ lexical modules with explicit public surfaces
+ functions and callable values
+ isolated actors with private state
+ stateless workers and managed Jobs
+ bounded I/O and runtime capabilities
```

Syntax is scarce. Plumbing belongs in the language/runtime only when libraries cannot implement it safely or efficiently. Product policy and application-specific porcelain belong in packages and applications.

## Compiler

```text
source plus import graph
  -> tokens
  -> final syntax tree
  -> resolved names and operator/module bindings
  -> structural semantic HIR
  -> ABI MIR
  -> mechanical LLVM
  -> native executable
```

Every semantic fact has one authoritative home. The tokenizer decides token boundaries. The parser decides grammar shape. The resolver decides bindings. HIR/MIR lower those decisions. The emitter does not reinterpret source.

Interpreter, REPL, Stage-0, self-host, and direct LLVM must consume the same frontend facts rather than maintain independent language implementations.

## Modules and operators

Every module declares an explicit `exposes` surface. Imports are lexical and file-local. Receiver calls are ordinary functions selected at compile time. Operators are named functions/forms whose parse shape is fixed by the language registry; an import may supply meaning but never precedence.

## Performance

A performance claim requires:

- corpus and hardware;
- cold/warm mode;
- elapsed time and variance;
- allocation/clone evidence where relevant;
- a failing threshold;
- product behavior unchanged.

Exit evidence includes the native web-server target, fannkuch, native-JAyoTee 1BRC, compiler scaling, and real CLI/web/mobile/TV application builds.

## Distribution

A target archive is self-contained for its OS/architecture. It may contain compiler, linker, runtime, stdlib, and support files. It must not require recipients to install a C/C++ toolchain or weaken endpoint security.

## Documentation

Public docs teach the settled contract. Short-lived migration state lives in one status page and the published dailies, not scattered through tutorials. Internal agent history is not the public language manual.
