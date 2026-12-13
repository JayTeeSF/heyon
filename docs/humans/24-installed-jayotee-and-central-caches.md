# Installed JAyoTee and centralized caches

A language user should be able to write `#!/usr/bin/env jayotee` without maintaining
wrapper scripts, checkout-specific symlinks, or project-local cache directories.
The installation boundary therefore owns command discovery, SDK-root discovery,
prerequisite detection, cache placement, and shell activation.

The source installer is bootstrap plumbing and remains POSIX shell because it
must run before JAyoTee exists. It detects macOS and Linux package managers, installs
only explicitly authorized prerequisites, and builds the fixed-point toolchain.
The installed `jayotee` command targets the native cache dispatcher directly;
`--no-links` instead places the checkout `build/` and `bin/` directories in the
generated environment. The compiler and REPL launchers retain relocatable SDK
root discovery.

Parser artifacts, source indexes, runtime objects, and LLVM applications are
user caches rather than project state. Their defaults therefore live under the
OS cache root. `HEY_CACHE_HOME` changes the shared root; narrower variables
remain available for hermetic CI.

Warm execution uses a two-level identity:

1. a path-keyed source index stores compact metadata for the entry file,
   transitive imports, and compiler inputs;
2. the immutable LLVM application remains keyed by the complete content graph.

Unchanged metadata is validated by the small native `jayotee` dispatcher, which
then `exec`s the existing LLVM application directly without booting the full JAyoTee
runtime. Any metadata change transfers to the JAyoTee-authored `hey-full` launcher
for authoritative parsing, content hashing, compilation, and index publication.
This preserves correctness while keeping warm startup close to direct execution.

`jayotee cache gc` removes unreferenced old applications and stale parser/index/object
artifacts. Content-addressed entries are never overwritten; source indexes select
current entries and garbage collection reclaims abandoned ones.

## User-facing execution choices

Run source directly when automatic edit/import invalidation is desirable:

```sh
jayotee tool.jyt       # cold compile and publication when needed
jayotee tool.jyt       # warm metadata check and direct cached exec
```

Publish a standalone executable when deployment owns a build step:

```sh
jayotee build service.jyt -o build/service
./build/service
```

Measure both paths with `./libexec/perf script-startup --iterations 50`. The warm benchmark installs a failing full-launcher sentinel, so its passing receipt proves that cache hits do not start the compiler.
