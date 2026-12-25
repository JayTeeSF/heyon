# Building and checking programs with `heyon`

`heyon` compiles, checks, tests, caches, and builds native Heyon executables through one eight-stage pipeline (`HeySyntaxTree -> Core AST -> Tree HIR -> MIR-SSA -> HeyMirVerify -> HeyMirLlvm + cached ThinLTO OS PAL`).

> **Returning from an earlier alpha?** The separate `heyc` compiler wrapper, `hey-interp` C syntax-tree interpreter, and `hirb` alias have been retired. Use `heyon` (or `heyon -i [FILE.hey]`), `heyon build`, `heyon check`, `heyon test`, and `heyon phase`.

## Build a standalone native executable

```sh
./bin/heyon build app.hey -o build/app
./build/app
```

Cross-compile for a specific target profile (`darwin-arm64`, `darwin-x64`, `linux-x64`, `linux-arm64`, `linux-musl-x64`, `windows-x64`):

```sh
./bin/heyon build --target linux-x64 app.hey -o build/app-linux-x64
```

## Audit hot loops with `--warn-boxed`

Pass `--warn-boxed` to `heyon check` or `heyon build` to report loops in user files that fall back to dynamic `HeyValue` cells (`[boxed_fallback]`) or unchecked `InlineInt` overflow guards (`[managed_int_fallback]`):

```sh
./bin/heyon check --warn-boxed app.hey
./bin/heyon build --warn-boxed app.hey -o build/app
```

Harden warning codes in CI from the command line or at the top of a file:

```sh
./bin/heyon check --warn-boxed --deny boxed_fallback --deny managed_int_fallback app.hey
```

See [Idiomatic speed and `--warn-boxed`](idiomatic-speed-and-warn-boxed.md) for concrete fixes.

## Run and test source directly

```sh
./bin/heyon app.hey
./bin/heyon test app.hey
./bin/heyon check app.hey
```

`heyon app.hey` hashes the source file, its transitive import closure, and the compiler identity. On a cache miss it compiles a native binary into the user run cache; on a warm hit (`2–3 ms`) the native C11 launcher `exec`s the cached binary directly without starting the compiler. There is no interpreter fallback: compile errors exit with status `2` and runtime failures exit with status `70` (or `1` on failed `spec` assertions).

## Inspect compiler phases

```sh
./bin/heyon phase admit app.hey -o build/app.admitted.json
./bin/heyon phase hir build/app.admitted.json -o build/app.hir
./bin/heyon phase mir build/app.hir -o build/app.mir
./bin/heyon phase llvm build/app.mir -o build/app.ll
./bin/heyon phase build build/app.mir -o build/app
```

See [Compiler phases](compiler-phases.md).

## Read API documentation and run the REPL

```sh
./bin/heyon doc Web.serve
./bin/heyon
./bin/heyon -i app.hey
```

Interactive `heyon` compiles each prompt entry through `MIR-SSA -> LLVM` (`tools/hey_repl.hey`) rather than walking syntax trees in C. See [REPL guide](11-repl-guide.md).

## Cached ThinLTO OS PAL identity

Native builds link your module's LLVM IR against cached ThinLTO bitcode (`pal.bc`, `-flto=thin`) for the thin C Operating System Platform Abstraction Layer (`PAL`). Cache identity is content-addressed—never timestamp-only—from:

- the C OS `PAL` sources and `runtime/hey_native_abi.h` / `runtime/hey_str.h`;
- the active compiler binary digest and ABI guard (`hey_abi_id.h`);
- target triple, pointer width, and compile/link flags;
- on-demand TLS/OpenSSL link configuration when `stdlib:Tls` or `stdlib:Crypto` is reached.

Replacing any input produces a distinct cache key and atomically publishes a fresh artifact.
