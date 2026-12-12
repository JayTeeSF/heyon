# Building and checking programs with `jayotee`

`jayotee` compiles, checks, tests, caches, and builds native Jayotee executables through one eight-stage pipeline (`HeySyntaxTree -> Core AST -> Tree HIR -> MIR-SSA -> HeyMirVerify -> HeyMirLlvm + cached ThinLTO OS PAL`).

> **Returning from an earlier alpha?** The separate `heyc` compiler wrapper, `hey-interp` C syntax-tree interpreter, and `hirb` alias have been retired. Use `jayotee` (or `jayotee -i [FILE.jyt]`), `jayotee build`, `jayotee check`, `jayotee test`, and `jayotee phase`.

## Build a standalone native executable

```sh
./bin/jayotee build app.jyt -o build/app
./build/app
```

Cross-compile for a specific target profile (`darwin-arm64`, `darwin-x64`, `linux-x64`, `linux-arm64`, `linux-musl-x64`, `windows-x64`):

```sh
./bin/jayotee build --target linux-x64 app.jyt -o build/app-linux-x64
```

## Audit hot loops with `--warn-boxed`

Pass `--warn-boxed` to `jayotee check` or `jayotee build` to report loops in user files that fall back to 32-byte dynamic `HeyValue` cells (`[boxed_fallback]`) or unchecked `InlineInt` overflow guards (`[managed_int_fallback]`):

```sh
./bin/jayotee check --warn-boxed app.jyt
./bin/jayotee build --warn-boxed app.jyt -o build/app
```

Harden warning codes in CI from the command line or at the top of a file:

```sh
./bin/jayotee check --warn-boxed --deny boxed_fallback --deny managed_int_fallback app.jyt
```

See [Idiomatic speed and `--warn-boxed`](idiomatic-speed-and-warn-boxed.md) for concrete fixes.

## Run and test source directly

```sh
./bin/jayotee app.jyt
./bin/jayotee test app.jyt
./bin/jayotee check app.jyt
```

`jayotee app.jyt` hashes the source file, its transitive import closure, and the compiler identity. On a cache miss it compiles a native binary into the user run cache; on a warm hit (`2–3 ms`) the native C11 launcher `exec`s the cached binary directly without starting the compiler. There is no interpreter fallback: compile errors exit with status `2` and runtime failures exit with status `70` (or `1` on failed `spec` assertions).

## Inspect compiler phases

```sh
./bin/jayotee phase admit app.jyt -o build/app.admitted.json
./bin/jayotee phase hir build/app.admitted.json -o build/app.hir
./bin/jayotee phase mir build/app.hir -o build/app.mir
./bin/jayotee phase llvm build/app.mir -o build/app.ll
./bin/jayotee phase build build/app.mir -o build/app
```

See [Compiler phases](compiler-phases.md).

## Read API documentation and run the REPL

```sh
./bin/jayotee doc Web.serve
./bin/jayotee
./bin/jayotee -i app.jyt
```

Interactive `jayotee` compiles each prompt entry through `MIR-SSA -> LLVM` (`tools/jyt_repl.jyt`) rather than walking syntax trees in C. See [REPL guide](11-repl-guide.md).

## Cached ThinLTO OS PAL identity

Native builds link your module's LLVM IR against cached ThinLTO bitcode (`pal.bc`, `-flto=thin`) for the thin C Operating System Platform Abstraction Layer (`PAL`). Cache identity is content-addressed—never timestamp-only—from:

- the C OS `PAL` sources and `runtime/jyt_native_abi.h` / `runtime/jyt_str.h`;
- the active compiler binary digest and ABI guard (`hey_abi_id.h`);
- target triple, pointer width, and compile/link flags;
- on-demand TLS/OpenSSL link configuration when `stdlib:Tls` or `stdlib:Crypto` is reached.

Replacing any input produces a distinct cache key and atomically publishes a fresh artifact.
