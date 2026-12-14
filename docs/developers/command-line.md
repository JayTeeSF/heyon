# JAyoTee command line

JAyoTee gives you one small, unified command surface for running scripts, building binaries, refactoring code, inspecting optimizations, and powering your editor:

```text
jayotee              start interactive JAyoTee (compiled REPL)
jayotee -i [FILE]    run optional FILE.jyt, then remain in interactive JAyoTee (--interactive)
jayotee FILE.jyt     compile/cache and run programs (.jyt or .jytx)
```

From a source checkout, use `./bin/jayotee`; installed distributions put `jayotee` on `PATH`.

## Discover commands

```sh
./bin/jayotee help
./bin/jayotee help all
./libexec/test --help
./libexec/perf --help
```

Files under `bin/subcmds/` and `tools/` are internal plumbing, not separate public commands.

## Run and build programs

```sh
./bin/jayotee hello.jyt one two three
./bin/jayotee -e "says 40 + 2"
./bin/jayotee build hello.jyt -o build/hello
./build/hello one two three
```

`jayotee FILE.jyt` (and `jayotee FILE.jytx`) content-addresses the source path, transitive import graph, compiler digest, and target. On an unchanged warm run (`2–3 ms`), the launcher `exec`s the cached native binary directly without booting the compiler.

Choose your build mode when compiling executables:

```sh
./bin/jayotee build --dev --tier0 app.jyt -o build/app      # fast pure-JAyoTee Tier-0 dev build
./bin/jayotee build --release app.jyt -o build/app          # full LLVM + ThinLTO release build
./bin/jayotee build --emit-bc app.jyt -o build/app.bc       # emit LLVM bitcode
./bin/jayotee build --phase-profile prof.json app.jyt -o build/app  # record per-phase timings
```

Application compilation follows one path:

```text
source (.jyt / .jytx) -> tokens -> Core AST -> resolved names -> Typed HIR -> MIR-SSA -> JytMirVerify -> LLVM SSA + ThinLTO OS PAL (or --dev --tier0) -> native executable
```

## Check, test, explain, and audit hot loops

```sh
./bin/jayotee check hello.jyt
./bin/jayotee check --warn-boxed hello.jyt
./bin/jayotee explain --ownership --regions --warn-boxed hello.jyt
./bin/jayotee test hello.jyt
```

- `jayotee check` parses, resolves, and type/MIR-verifies without running your program (exiting `2` on compile errors). Adding `--warn-boxed` reports `[boxed_fallback]` and `[managed_int_fallback]` diagnostics on hot loops; see [Idiomatic speed and `--warn-boxed`](idiomatic-speed-and-warn-boxed.md).
- `jayotee explain` inspects the real verified MIR for a file and prints per-binding escape reasons, scalar/tuple replacement eligibility (`--ownership`), region spans and drop elision (`--regions`), and boxed-fallback pointers (`--warn-boxed`), or machine-readable JSON (`--json`).
- `jayotee test` compiles and runs embedded `spec` blocks (exiting `1` on failed assertions).
- To lint a codebase for unsafe `==` / `!=` comparisons on `Secret` values, run `./bin/jayotee tools/jyt_secret_lint.jyt PATH...`.

## Auto-fix code and rename symbols (`jayotee fix`)

```sh
./bin/jayotee fix --check src/
./bin/jayotee fix src/
./bin/jayotee fix rename --check OldMod.helper NewMod.helper src/
./bin/jayotee fix rename OldMod.helper NewMod.helper src/
```

- `jayotee fix` mechanically inserts `_ = ` for `[dropped_result]` warnings, rewrites retired legacy bare builtins to canonical namespaced calls (for example `now_ns()` -> `Time.now_ns()`), and updates `.length()` / `.size()` where flagged. Pass `--check` in CI for a read-only check that exits `1` if edits remain.
- `jayotee fix rename` renames a declaration, its `exposes` / `exposing:` selectors, and every qualified, bare, or receiver call matching its resolved symbol ID across files — leaving unrelated homonyms, comments, and strings untouched.

## Editor integration (`jayotee lsp`)

```sh
./bin/jayotee lsp
```

Starts JAyoTee's self-hosted Language Server Protocol server over standard JSON-RPC 2.0 stdio. Backed directly by the real compiler frontend and `.jytmod` incremental cache, it supports live diagnostics, hover, and completions on `.jyt` files.

## Inspect compiler phases

```sh
./bin/jayotee phase admit app.jyt -o build/app.admitted.json
./bin/jayotee phase hir build/app.admitted.json -o build/app.hir
./bin/jayotee phase mir build/app.hir -o build/app.mir
./bin/jayotee phase llvm build/app.mir -o build/app.ll
./bin/jayotee phase build build/app.mir -o build/app
```

See [Compiler phases](compiler-phases.md).

## REPL

```sh
./bin/jayotee
./bin/jayotee -i example.jyt
```

`jayotee repl` is not a second spelling: it reminds you to run `jayotee` or `jayotee -i` and exits with status `2`. See [REPL guide](11-repl-guide.md).

## Documentation and learning

```sh
./bin/jayotee doc SYMBOL
./bin/jayotee tour list
./bin/jayotee tour verify
./bin/jayotee challenge list
./bin/jayotee challenge verify
./bin/jayotee learn verify
```

Publish the curated public documentation atomically:

```sh
./bin/jayotee docs publish
```

Choose an explicit output directory or preview the resolved operation:

```sh
./bin/jayotee docs publish --out build/jayotee-docs
./bin/jayotee docs publish --dry-run
```

## Packages and native extensions

```sh
./bin/jayotee package --help
./bin/jayotee native --help
./bin/jayotee vendor --help
```

- `package` resolves, locks, restores, verifies, audits, and publishes package graphs (`jyt.lock.json`);
- `native` generates and verifies static Native ABI v2 shims (`jyt_native_abi.h`);
- `vendor` copies a constructed target distribution into an application.

## Cross-compile targets and distributions

```sh
./bin/jayotee build --target linux-x64 app.jyt -o build/app-linux-x64
./bin/jayotee target matrix
./bin/jayotee target doctor --target darwin-arm64
./bin/jayotee target release --target darwin-arm64 --out build/jayotee-darwin-arm64.tar.gz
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
./bin/jayotee build-self
./bin/jayotee cache path
./bin/jayotee cache gc
./bin/jayotee clean
./bin/jayotee rebuild
```

`jayotee build-self` runs the pure-JAyoTee self-host build orchestrator and driver.
