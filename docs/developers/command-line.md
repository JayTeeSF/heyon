# Jayotee command line

Jayotee gives you one small, unified command surface for running scripts, building binaries, refactoring code, inspecting optimizations, and powering your editor:

```text
hey              start interactive Hey (compiled REPL)
hey -i [FILE]    run optional FILE.hey, then remain in interactive Hey (--interactive)
hey FILE.hey     compile/cache and run programs (.hey or .heyx)
```

From a source checkout, use `./bin/hey`; installed distributions put `hey` on `PATH`.

## Discover commands

```sh
./bin/hey help
./bin/hey help all
./libexec/test --help
./libexec/perf --help
```

Files under `bin/subcmds/` and `tools/` are internal plumbing, not separate public commands.

## Run and build programs

```sh
./bin/hey hello.hey one two three
./bin/hey -e "says 40 + 2"
./bin/hey build hello.hey -o build/hello
./build/hello one two three
```

`hey FILE.hey` (and `hey FILE.heyx`) content-addresses the source path, transitive import graph, compiler digest, and target. On an unchanged warm run (`2–3 ms`), the launcher `exec`s the cached native binary directly without booting the compiler.

Choose your build mode when compiling executables:

```sh
./bin/hey build --dev --tier0 app.hey -o build/app      # fast pure-Hey Tier-0 dev build
./bin/hey build --release app.hey -o build/app          # full LLVM + ThinLTO release build
./bin/hey build --emit-bc app.hey -o build/app.bc       # emit LLVM bitcode
./bin/hey build --phase-profile prof.json app.hey -o build/app  # record per-phase timings
```

Application compilation follows one path:

```text
source (.hey / .heyx) -> tokens -> Core AST -> resolved names -> Typed HIR -> MIR-SSA -> HeyMirVerify -> LLVM SSA + ThinLTO OS PAL (or --dev --tier0) -> native executable
```

## Check, test, explain, and audit hot loops

```sh
./bin/hey check hello.hey
./bin/hey check --warn-boxed hello.hey
./bin/hey explain --ownership --regions --warn-boxed hello.hey
./bin/hey test hello.hey
```

- `hey check` parses, resolves, and type/MIR-verifies without running your program (exiting `2` on compile errors). Adding `--warn-boxed` reports `[boxed_fallback]` and `[managed_int_fallback]` diagnostics on hot loops; see [Idiomatic speed and `--warn-boxed`](idiomatic-speed-and-warn-boxed.md).
- `hey explain` inspects the real verified MIR for a file and prints per-binding escape reasons, scalar/tuple replacement eligibility (`--ownership`), region spans and drop elision (`--regions`), and boxed-fallback pointers (`--warn-boxed`), or machine-readable JSON (`--json`).
- `hey test` compiles and runs embedded `spec` blocks (exiting `1` on failed assertions).
- To lint a codebase for unsafe `==` / `!=` comparisons on `Secret` values, run `./bin/hey tools/hey_secret_lint.hey PATH...`.

## Auto-fix code and rename symbols (`hey fix`)

```sh
./bin/hey fix --check src/
./bin/hey fix src/
./bin/hey fix rename --check OldMod.helper NewMod.helper src/
./bin/hey fix rename OldMod.helper NewMod.helper src/
```

- `hey fix` mechanically inserts `_ = ` for `[dropped_result]` warnings, rewrites retired legacy bare builtins to canonical namespaced calls (for example `now_ns()` -> `Time.now_ns()`), and updates `.length()` / `.size()` where flagged. Pass `--check` in CI for a read-only check that exits `1` if edits remain.
- `hey fix rename` renames a declaration, its `exposes` / `exposing:` selectors, and every qualified, bare, or receiver call matching its resolved symbol ID across files — leaving unrelated homonyms, comments, and strings untouched.

## Editor integration (`hey lsp`)

```sh
./bin/hey lsp
```

Starts Jayotee's self-hosted Language Server Protocol server over standard JSON-RPC 2.0 stdio. Backed directly by the real compiler frontend and `.heymod` incremental cache, it supports live diagnostics, hover, and completions on `.hey` files.

## Inspect compiler phases

```sh
./bin/hey phase admit app.hey -o build/app.admitted.json
./bin/hey phase hir build/app.admitted.json -o build/app.hir
./bin/hey phase mir build/app.hir -o build/app.mir
./bin/hey phase llvm build/app.mir -o build/app.ll
./bin/hey phase build build/app.mir -o build/app
```

See [Compiler phases](compiler-phases.md).

## REPL

```sh
./bin/hey
./bin/hey -i example.hey
```

`hey repl` is not a second spelling: it reminds you to run `hey` or `hey -i` and exits with status `2`. See [REPL guide](11-repl-guide.md).

## Documentation and learning

```sh
./bin/hey doc SYMBOL
./bin/hey tour list
./bin/hey tour verify
./bin/hey challenge list
./bin/hey challenge verify
./bin/hey learn verify
```

Publish the curated public documentation atomically:

```sh
./bin/hey docs publish
```

Choose an explicit output directory or preview the resolved operation:

```sh
./bin/hey docs publish --out build/hey-docs
./bin/hey docs publish --dry-run
```

## Packages and native extensions

```sh
./bin/hey package --help
./bin/hey native --help
./bin/hey vendor --help
```

- `package` resolves, locks, restores, verifies, audits, and publishes package graphs (`hey.lock.json`);
- `native` generates and verifies static Native ABI v2 shims (`hey_native_abi.h`);
- `vendor` copies a constructed target distribution into an application.

## Cross-compile targets and distributions

```sh
./bin/hey build --target linux-x64 app.hey -o build/app-linux-x64
./bin/hey target matrix
./bin/hey target doctor --target darwin-arm64
./bin/hey target release --target darwin-arm64 --out build/hey-darwin-arm64.tar.gz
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
./bin/hey build-self
./bin/hey cache path
./bin/hey cache gc
./bin/hey clean
./bin/hey rebuild
```

`hey build-self` runs the pure-Jayotee self-host build orchestrator and driver.
