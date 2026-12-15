# Heyon command line

Heyon gives you one small, unified command surface for running scripts, building binaries, refactoring code, inspecting optimizations, and powering your editor:

```text
heyon              start interactive Heyon (compiled REPL)
heyon -i [FILE]    run optional FILE.hey, then remain in interactive Heyon (--interactive)
heyon FILE.hey     compile/cache and run programs (.hey or .heyx)
```

From a source checkout, use `./bin/heyon`; installed distributions put `heyon` on `PATH`.

## Discover commands

```sh
./bin/heyon help
./bin/heyon help all
./libexec/test --help
./libexec/perf --help
```

Files under `bin/subcmds/` and `tools/` are internal plumbing, not separate public commands.

## Run and build programs

```sh
./bin/heyon hello.hey one two three
./bin/heyon -e "says 40 + 2"
./bin/heyon build hello.hey -o build/hello
./build/hello one two three
```

`heyon FILE.hey` (and `heyon FILE.heyx`) content-addresses the source path, transitive import graph, compiler digest, and target. On an unchanged warm run (`2–3 ms`), the launcher `exec`s the cached native binary directly without booting the compiler.

Choose your build mode when compiling executables:

```sh
./bin/heyon build --dev --tier0 app.hey -o build/app      # fast pure-Heyon Tier-0 dev build
./bin/heyon build --release app.hey -o build/app          # full LLVM + ThinLTO release build
./bin/heyon build --emit-bc app.hey -o build/app.bc       # emit LLVM bitcode
./bin/heyon build --phase-profile prof.json app.hey -o build/app  # record per-phase timings
```

Application compilation follows one path:

```text
source (.hey / .heyx) -> tokens -> Core AST -> resolved names -> Typed HIR -> MIR-SSA -> HeyMirVerify -> LLVM SSA + ThinLTO OS PAL (or --dev --tier0) -> native executable
```

## Check, test, explain, and audit hot loops

```sh
./bin/heyon check hello.hey
./bin/heyon check --warn-boxed hello.hey
./bin/heyon explain --ownership --regions --warn-boxed hello.hey
./bin/heyon test hello.hey
```

- `heyon check` parses, resolves, and type/MIR-verifies without running your program (exiting `2` on compile errors). Adding `--warn-boxed` reports `[boxed_fallback]` and `[managed_int_fallback]` diagnostics on hot loops; see [Idiomatic speed and `--warn-boxed`](idiomatic-speed-and-warn-boxed.md).
- `heyon explain` inspects the real verified MIR for a file and prints per-binding escape reasons, scalar/tuple replacement eligibility (`--ownership`), region spans and drop elision (`--regions`), and boxed-fallback pointers (`--warn-boxed`), or machine-readable JSON (`--json`).
- `heyon test` compiles and runs embedded `spec` blocks (exiting `1` on failed assertions).
- To lint a codebase for unsafe `==` / `!=` comparisons on `Secret` values, run `./bin/heyon tools/hey_secret_lint.hey PATH...`.

## Auto-fix code and rename symbols (`heyon fix`)

```sh
./bin/heyon fix --check src/
./bin/heyon fix src/
./bin/heyon fix rename --check OldMod.helper NewMod.helper src/
./bin/heyon fix rename OldMod.helper NewMod.helper src/
```

- `heyon fix` mechanically inserts `_ = ` for `[dropped_result]` warnings, rewrites retired legacy bare builtins to canonical namespaced calls (for example `now_ns()` -> `Time.now_ns()`), and updates `.length()` / `.size()` where flagged. Pass `--check` in CI for a read-only check that exits `1` if edits remain.
- `heyon fix rename` renames a declaration, its `exposes` / `exposing:` selectors, and every qualified, bare, or receiver call matching its resolved symbol ID across files — leaving unrelated homonyms, comments, and strings untouched.

## Editor integration (`heyon lsp`)

```sh
./bin/heyon lsp
```

Starts Heyon's self-hosted Language Server Protocol server over standard JSON-RPC 2.0 stdio. Backed directly by the real compiler frontend and `.heymod` incremental cache, it supports live diagnostics, hover, and completions on `.hey` files.

## Inspect compiler phases

```sh
./bin/heyon phase admit app.hey -o build/app.admitted.json
./bin/heyon phase hir build/app.admitted.json -o build/app.hir
./bin/heyon phase mir build/app.hir -o build/app.mir
./bin/heyon phase llvm build/app.mir -o build/app.ll
./bin/heyon phase build build/app.mir -o build/app
```

See [Compiler phases](compiler-phases.md).

## REPL

```sh
./bin/heyon
./bin/heyon -i example.hey
```

`heyon repl` is not a second spelling: it reminds you to run `heyon` or `heyon -i` and exits with status `2`. See [REPL guide](11-repl-guide.md).

## Documentation and learning

```sh
./bin/heyon doc SYMBOL
./bin/heyon tour list
./bin/heyon tour verify
./bin/heyon challenge list
./bin/heyon challenge verify
./bin/heyon learn verify
```

Publish the curated public documentation atomically:

```sh
./bin/heyon docs publish
```

Choose an explicit output directory or preview the resolved operation:

```sh
./bin/heyon docs publish --out build/heyon-docs
./bin/heyon docs publish --dry-run
```

## Packages and native extensions

```sh
./bin/heyon package --help
./bin/heyon native --help
./bin/heyon vendor --help
```

- `package` resolves, locks, restores, verifies, audits, and publishes package graphs (`hey.lock.json`);
- `native` generates and verifies static Native ABI v2 shims (`hey_native_abi.h`);
- `vendor` copies a constructed target distribution into an application.

## Cross-compile targets and distributions

```sh
./bin/heyon build --target linux-x64 app.hey -o build/app-linux-x64
./bin/heyon target matrix
./bin/heyon target doctor --target darwin-arm64
./bin/heyon target release --target darwin-arm64 --out build/heyon-darwin-arm64.tar.gz
```

Current target availability belongs in [Implementation status](implementation-status.md).

## Verification and performance

```sh
./libexec/test
./libexec/test --full
./libexec/test --repl
./libexec/test --docs
./libexec/perf --help
./libexec/perf workloads
```

## Source checkout maintenance

```sh
./bin/heyon build-self
./bin/heyon cache path
./bin/heyon cache gc
./bin/heyon clean
./bin/heyon rebuild
```

`heyon build-self` runs the pure-Heyon self-host build orchestrator and driver.
