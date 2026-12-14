# JAyoTee

JAyoTee is an alpha compiled language for readable programs, native executables, immutable values, inline `spec` blocks, isolated stateful actors, and stateless parallel workers and `Jobs` managed by the runtime rather than user-managed threads or shared locks.

## Unified native compiler (`0.1.6`)

Every JAyoTee script, binary, test, standard library module, and interactive REPL entry compiles through one eight-stage native pipeline:

```text
JAyoTee source (user modules + pure-JAyoTee stdlib/*.jyt)
  -> JytTokens & lossless JytSyntaxTree
  -> 67-kind Core AST & numeric (unit_id, node_id) resolution
  -> Typed Tree HIR (#TypeTuple call-instance typing)
  -> Sealed-block MIR-SSA (range proofs, 63b InlineInt, borrows, Perceus reuse, arenas)
  -> JytMirVerify (8 structural, SSA, borrow, credit, and region invariants)
  -> JytMirLlvm + cached ThinLTO OS PAL (pal.bc) -> native machine code
```

There is no C syntax-tree interpreter and no separate `jayoteec` driver. A committed, zero-bridge C bootstrap seed (`stdlib/JytMirC.jyt` -> `seed/`) builds Stage 1 from C once during source bootstrap and verifies the `stage2 == stage3` self-hosting fixed point; user programs always compile to native code through LLVM.

Public scripts may start with `#!/usr/bin/env jayotee`. On a warm run (`2–3 ms`), the zero-shell C11 `jayotee` launcher verifies content-addressed stamps across the script, its transitive import graph, and the compiler, then `exec`s the cached native binary directly without starting the compiler.

The command-line runner, compiler, and interactive shell is `jayotee` (`jayotee` or `jayotee -i [FILE.jyt]`), and source files use `.jyt`.

## Install JAyoTee

From a source checkout, run the distro-aware installer:

```sh
./install.sh
```

It detects macOS/Homebrew or the active Linux package manager, installs missing C, LLVM, and OpenSSL prerequisites when authorized, builds JAyoTee, links `jayotee`, and configures user caches. Verify the install:

```sh
jayotee --version
jayotee cache path
```

See [Installing JAyoTee](docs/developers/installation.md) for unattended, system, and cache-management options.

## Learn JAyoTee

Start with the path that matches your task:

- [Quick start](docs/developers/00-quick-start.md) — build JAyoTee and run your first program.
- [Executable Tour](docs/developers/02-tour-of-jayotee.md) and [browser learning portal](docs/developers/04-browser-playground.md) — learn from runnable native examples and the static browser Tour.
- [Tutorial](docs/developers/tutorial.md) — build progressively larger programs.
- [Language guide](docs/developers/01-language-guide.md) — everyday syntax, immutable values, and functions.
- [Language reference](docs/developers/13-language-reference.md) — concise reference for syntax, operators, and built-ins.
- [Idiomatic speed and `--warn-boxed`](docs/developers/idiomatic-speed-and-warn-boxed.md) — 63-bit `InlineInt`, native bitwise ops, homogeneous arrays, single-probe `Map.update`, zero-copy `Bytes`, and loop boxing audits.
- [REPL guide](docs/developers/11-repl-guide.md) and [REPL recipes](docs/developers/10-repl-recipes.md) — explore JAyoTee interactively with `jayotee` and `jayotee -i`.
- [Concurrency and Jobs](docs/developers/concurrency-and-jobs.md) — actors, stateless workers, `Jobs`, streams, ordering, and backpressure.
- [Workers and Jobs tutorial](docs/developers/tutorials/workers-and-jobs.md) — runnable examples with receipts, retries, and policies.
- [Actors and mailboxes](docs/developers/12-actors-and-mailboxes.md) — identity, private state, supervision, and serial turns.
- [Modules, packages, and visibility](docs/developers/modules-and-packages.md) — local, `stdlib:`, and unversioned `pkg:` imports (`jyt.lock.json`).
- [Standard library](docs/developers/stdlib/README.md) — pure-JAyoTee web, HTTP, jobs, files, zero-copy `Bytes`, JSON, compression/tar archives, packages, crypto, and processes.

Current release highlights live in the [release notes](docs/RELEASE_NOTES.md). The [documentation index](docs/README.md) separates [developers using JAyoTee](docs/developers/README.md) and [humans maintaining JAyoTee](docs/humans/README.md).

Discover the command surface:

```sh
./bin/jayotee help
./bin/jayotee help all
./libexec/test --help
./libexec/perf --help
```

See the [complete command-line guide](docs/developers/command-line.md) and [building and checking programs](docs/developers/jayoteec.md).

Verify and publish the learning portal and documentation site:

```sh
./bin/jayotee tour verify
./bin/jayotee challenge verify
./bin/jayotee learn verify
./bin/jayotee docs publish
```

## Concurrency model

JAyoTee keeps public concurrency small:

```text
immutable values + isolated actors + stateless workers + runtime-managed Jobs
```

Actors own persistent state and process one message turn at a time. Workers handle one immutable item at a time without retaining state. `Jobs` add bounded queues, receipts, results, retries, cancellation, dead letters, idempotency, and optional durable replay. Streams expose `map`, `filter`, `each`, and `through` over bounded queues.

```jayotee
worker ParseLine(line)
  return parse_line(line)
end

program
  let parsers = workers(ParseLine, count: 8, capacity: 512)
  says parsers.enqueue('Ada;21.5')
  says parsers.status().workers
  parsers.stop()
end
```

## A first program

```jayotee
spec 'hello'
  expect stdout "Hello, JAyoTee!\n"
end

program
  let name = 'JAyoTee'
  says "Hello, #{name}!"
end
```

Run, test, and build a standalone native binary:

```sh
./bin/jayotee hello.jyt
./bin/jayotee test hello.jyt
./bin/jayotee build hello.jyt -o build/hello
./build/hello
```

## Build from a source checkout

```sh
make -j8
./bin/jayotee --version
./bin/jayotee check --warn-boxed examples/hello.jyt
```

Run verification suites:

```sh
./libexec/test
./libexec/test --docs
```

## Implementing JAyoTee

- [Under the hood: every compiler & runtime concept](docs/UNDER-THE-HOOD-COMPILER-CONCEPTS.md) — plain-English visual guide to every concept powering JAyoTee (AST, HIR, Koka desugaring, MIR-SSA, Perceus/FBIP, regions, German Strings, shaped-record ICs, ThinLTO, actors, `io_uring`/`kqueue`, AMX/Metal/CUDA & Mojo/MLIR, PQ crypto).
- [Backend-opaque language conformance](docs/humans/language-conformance.md)
- [Compiler pipeline: MIR-SSA, verifier, and ThinLTO OS PAL](docs/humans/compiler-pipeline.md)
- [Runtime boundary: pure-JAyoTee stdlib over the thin C OS PAL](docs/humans/runtime-boundary.md)
