# JAyoTee learning paths and documentation map

This is the authoritative map for maintained application-developer documentation. The documentation smoke gate checks that every Markdown page under `docs/developers` appears here, preventing useful guides from becoming undiscoverable.

## Choose a path

### New to JAyoTee or to concurrent programming

1. [Why JAyoTee?](why-jayotee.md)
2. [Quick start](00-quick-start.md)
3. [Tour of JAyoTee](02-tour-of-jayotee.md)
4. [JAyoTee challenge catalog](03-challenges.md)
5. [Browser playground and learning portal](04-browser-playground.md)
6. [Application tutorial](tutorial.md)
7. [Language guide](01-language-guide.md)
8. [Language reference](13-language-reference.md)

### Experienced application programmers

1. [Tour of JAyoTee](02-tour-of-jayotee.md)
2. [Functions and callable values](functions-and-callables.md)
3. [Modules and packages](modules-and-packages.md)
4. [Visibility and private imports](visibility-and-private-imports.md)
5. [Concurrency and Jobs](concurrency-and-jobs.md)
6. [`stdlib:Web`](stdlib/web.md)

### Systems and concurrency programmers

1. [Actors and mailboxes](12-actors-and-mailboxes.md)
2. [Stateless workers](workers.md)
3. [Actor scalability](actor-scalability.md)
4. [Stateful I/O handles](tutorials/stateful-io-handles.md)
5. [Processes, pipes, and networking](tutorials/processes-pipes-and-networking.md)
6. [Native extensions](native-extensions.md)
7. [Distributions](distributions.md)

### Application and package authors

1. [Application tutorial](tutorial.md)
2. [Worker and Job tutorial](tutorials/workers-and-jobs.md)
3. [Package publishing](package-publishing.md)
4. [Third-party packages](3rd-party-packages.md)
5. [Package authoring stdlib](stdlib/package-authoring.md)
6. [Database integration foundations](databases.md)
7. [VSS encrypted vault application](vss-application.md)

## Tutorials — learn by completing a sequence

- [Application tutorial](tutorial.md)
- [Tour of JAyoTee](02-tour-of-jayotee.md)
- [JAyoTee challenge catalog](03-challenges.md)
- [Browser playground and learning portal](04-browser-playground.md)
- [VSS encrypted vault application](vss-application.md)
- [iOS and iPadOS target foundation](ios-target-foundation.md)
- [Android target foundation](android-target-foundation.md)
- [Build and launch the Android application](android-app.md)
- [Stateful I/O handles](tutorials/stateful-io-handles.md)
- [Processes, pipes, and networking](tutorials/processes-pipes-and-networking.md)
- [Workers and Jobs](tutorials/workers-and-jobs.md)
- [REPL history and callable values](tutorials/repl-history-and-callable-values.md)

## How-to guides — complete a specific task

- [Quick start](00-quick-start.md)
- [Installation](installation.md)
- [REPL recipes](10-repl-recipes.md)
- [REPL guide](11-repl-guide.md)
- [Complete command-line guide](command-line.md)
- [Building and checking programs](jayoteec.md)
- [Idiomatic speed and `--warn-boxed`](idiomatic-speed-and-warn-boxed.md)
- [Input and output](io.md)
- [Modules and packages](modules-and-packages.md)
- [Package publishing](package-publishing.md)
- [Third-party packages](3rd-party-packages.md)
- [Visibility and private imports](visibility-and-private-imports.md)
- [Multiline strings](multiline-strings.md)
- [Windows runtime](windows-runtime.md)

## Explanations — understand the model and design choices

- [Why JAyoTee?](why-jayotee.md)
- [Actors and mailboxes](12-actors-and-mailboxes.md)
- [Actor scalability](actor-scalability.md)
- [Callable name suffixes](callable-name-suffixes.md)
- [Collection method syntax](collection-method-sugar.md)
- [Iteration and collection transformations](iteration-and-collections.md)
- [Concurrency and Jobs](concurrency-and-jobs.md)
- [Database integration foundations](databases.md)
- [Functions and callable values](functions-and-callables.md)
- [Immutable object style](immutable-object-style.md)
- [Regions and Perceus reuse](regions-and-reuse.md)
- [Under the hood: every compiler & runtime concept](../UNDER-THE-HOOD-COMPILER-CONCEPTS.md)
- [Self-tail-call elimination](self-tail-call-elimination.md)
- [Reflection](reflection.md)
- [Evaluate source in the REPL](eval.md)
- [Native extensions](native-extensions.md)
- [Object field access](object-field-access.md)
- [Reserved words](reserved-words.md)
- [Scheduler profiling](scheduler-profiling.md)
- [Stateless workers](workers.md)

## Reference — look up exact behavior

- [Language guide](01-language-guide.md)
- [Language reference](13-language-reference.md)
- [Operators and arithmetic](operators-and-arithmetic.md)
- [Implementation status](implementation-status.md)
- [Standard-library index](stdlib/README.md)
- [`stdlib:Archive`](stdlib/archive.md)
- [`stdlib:Bytes`](stdlib/bytes.md)
- [`stdlib:Collections`](stdlib/collections.md)
- [Data structures](stdlib/data-structures.md)
- [Advanced data structures](stdlib/advanced-data-structures.md)
- [Algorithms](stdlib/algorithms.md)
- [Machine learning](stdlib/machine-learning.md)
- [`stdlib:Crypto`](stdlib/crypto.md)
- [`stdlib:Docs`](stdlib/docs.md)
- [`stdlib:Duration`](stdlib/duration.md)
- [`stdlib:Ranges`](stdlib/ranges.md)
- [`stdlib:Files`](stdlib/files.md)
- [`stdlib:Http`](stdlib/http.md)
- [`stdlib:Io`](stdlib/io.md)
- [`stdlib:Jobs`](stdlib/jobs.md)
- [`stdlib:Json`](stdlib/json-codecs.md)
- [`stdlib:Jsonl`](stdlib/json-lines.md)
- [`stdlib:Packages`](stdlib/packages.md)
- [`stdlib:Process` and `stdlib:Cli`](stdlib/process-cli.md)
- [`stdlib:Result`](stdlib/result.md)
- [`stdlib:Schema`](stdlib/schema.md)
- [`stdlib:StaticFiles`](stdlib/static-files.md)
- [`stdlib:Streams`](stdlib/streams.md)
- [`stdlib:Sync`](stdlib/sync.md)
- [`stdlib:Time`](stdlib/time.md)
- [Timer and counter intrinsics](stdlib/timer-counter-intrinsics.md)
- [`stdlib:Tls`](stdlib/tls.md)
- [`stdlib:Vendor`](stdlib/vendor.md)
- [`stdlib:Web`](stdlib/web.md)

## Tooling and distribution reference

- [Complete command-line guide](command-line.md)
- [Compiler phase artifacts and replay](compiler-phases.md)
- [Distributions and target support](distributions.md)
- [Install and verify JAyoTee on Windows x64](windows-installation.md)
- [Package authoring](stdlib/package-authoring.md)
- [Package management](stdlib/packages.md)
- [Repeatable brand architecture and rebranding playbook](rebranding-guide.md)

## Navigation roots

- [Developer documentation home](README.md)
- [Standard-library home](stdlib/README.md)

- [Runtime-capability inference](runtime-capability-inference.md) — how annotation-free wrappers preserve certain crypto and sync argument shapes.

- [Imported-source sidecar identity](import-graph-sidecars.md) — why dependency-only edits invalidate compiled HIR/MIR safely.

- [Fast imported-source fingerprints](import-graph-fingerprints.md)

- [Native iOS applications](ios-native-app.md): compile ordinary JAyoTee directly into a UIKit Mach-O application.

## Television and party packages

1. [Package plumbing and third-party publication](3rd-party-packages.md)
2. [Television and party package boundary](television-and-party-packages.md)
3. [Native mobile plumbing and porcelain](../humans/native-mobile-plumbing-porcelain.md)

Game rules, room/lobby policy, QR rendering, and platform-native television UI
are independently versioned package/application concerns.

## Additional maintained guides

- [Script Execution And Compilation](script-execution-and-compilation.md)



