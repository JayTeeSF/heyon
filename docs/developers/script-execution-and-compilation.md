# Running cached scripts and precompiled applications

JAyoTee provides two native execution paths. Both compile through the same eight-stage `Typed HIR -> MIR-SSA -> JytMirVerify -> LLVM SSA + cached ThinLTO OS PAL (libjyt_rt_thinlto.a)` pipeline. Choose the path according to who owns compilation and deployment.

## Run source and reuse the native cache

For development tools, personal scripts, and installed command-line utilities,
run the `.jyt` source directly:

```sh
./bin/jayotee path/to/report.jyt
# or, for an executable script:
./path/to/report.jyt
```

The first invocation validates imports, compiles the complete source graph, and
publishes a content-addressed native executable. The second through Nth
invocations use the small native `jayotee` dispatcher to validate compact source
metadata and `exec` that cached executable directly. They do not boot the full
compiler unless the entry file, an imported file, compiler inputs, or target
identity changed.

Inspect a cache decision while diagnosing startup:

```sh
JYT_RUN_TRACE=1 ./bin/jayotee path/to/report.jyt
```

The cache is correctness machinery, not a stale-output shortcut: changing any
transitive import invalidates the source index and selects a newly compiled
content-addressed application.

## Precompile an explicit deployment artifact

For services, signed applications, containers, release bundles, benchmarks, or
anything started by a process supervisor, build once and deploy the resulting
native executable:

```sh
./bin/jayotee build app.jyt -o build/app
./build/app
```

The output is a standalone native executable that needs no source dispatcher or JAyoTee installation on startup. Package the executable with any native extension libraries your project links (`jyt_native_abi.h`).

Use explicit precompilation when:

- a build pipeline must fail before deployment;
- startup must have no metadata walk at all;
- the executable is signed, notarized, placed in an application bundle, or
  copied into a container image;
- operations needs one immutable hashable artifact;
- benchmark results must exclude dispatcher overhead.

Use source-plus-cache when edit/run ergonomics and automatic transitive-import
invalidation are more valuable than publishing a separate binary.

## Measure the difference

The canonical benchmark records cold source execution, warm cached dispatch,
and direct executable startup from one isolated cache:

```sh
make
./libexec/perf script-startup --iterations 50
```

It writes `build/script-startup-benchmark/summary.tsv`. During the warm phase it
replaces the full compiler launcher with a failing sentinel; a passing receipt
therefore proves that no compiler was started on cache hits.

For a representative application:

```sh
./libexec/perf script-startup \
  --source examples/hello.jyt \
  --iterations 50 \
  --out build/hello-startup
```

Compare `warm_mean_ms` with `direct_mean_ms`. The difference is the native
metadata-validation and dispatch cost.

## Compiler-free warm dispatch

The source-index record includes canonical `request_identity` and
`request_mode`. On a valid warm hit, the thin dispatcher validates source and
compiler stamps plus the `backend=llvm` receipt, then directly executes the
cached program. It does not start `jyt-full` or a compiler.

```sh
./libexec/perf script-startup --iterations 25
```

This benchmark uses JAyoTee's monotonic `Time.now_ns` clock. It deliberately points
`JYT_RUN_FULL` at a forbidden path during warm iterations; any fallback therefore
fails the benchmark rather than being misreported as a cache hit.
