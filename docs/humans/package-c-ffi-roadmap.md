# Package-level C FFI and native extension roadmap

Jayotee needs a complete native-extension boundary, but it must not own the optional libraries that consume it. The language supplies plumbing: typed ABI generation, opaque handles, loading, lifecycle enforcement, target metadata, package locks, and bounded blocking-call admission. Independently versioned packages supply domain behavior and porcelain.

## Ownership boundary

Jayotee owns:

- `runtime/jyt_native_abi.h`, `stdlib/Native.jyt`, `bin/subcmds/jayotee-native`, and deterministic wrapper/lock generation;
- fixed-width scalars, booleans, floats, UTF-8, byte spans, nullable values, opaque handles, and explicit ownership tags;
- ABI/target/capability validation before extension initialization;
- active-call-aware close, unload, and runtime shutdown;
- `Native.call` versus `Native.call_blocking` enforcement;
- package manifests, immutable releases, lock verification, and target metadata;
- generic compiler contracts proving nested boxed handles, booleans, and module calls.

Packages own:

- optional native sources, headers, system-library or vendored-source policy, and licenses;
- domain APIs, protocols, resource relationships, error semantics, and security policy;
- platform build recipes, external-service receipts, documentation, and release cadence;
- migrations, models, frameworks, and other application porcelain.

## Generated package-native shim

An external package may contain `jyt-package.json`, `jayotee.native.json`, Jayotee modules, and package-owned C headers/sources. `jayotee native` generates a versioned C shim and lock record.

The boundary supports fixed-width values, UTF-8, bytes, nullable values, opaque handles, machine-readable ABI tags, explicit ownership, blocking metadata, and deterministic generation without package-facing raw pointers or `HeyValue`.

Callbacks, cross-thread callbacks, static registration, and native Windows loading remain separate design/promotion work.

## Completed language slices

- **v0.99.266a:** deterministic ABI wrapper/lock generation, constrained manifests, ownership/type diagnostics, host execution, and COFF evidence.
- **v0.99.267a:** versioned Unix loading, typed invocation, blocking/thread-safety enforcement, active-call-aware close, and generic product-lane evidence.
- **v0.99.268a-v0.99.269a:** prototype consumers exposed generic needs: typed handle tags, canonical nested boxed calls, boxed boolean results, and target/Stage-0-aware compiler caches.
- **v0.99.270a:** optional-library implementations, examples, dependency discovery, live-service gates, and domain product contracts leave the language repository. Developer documentation now teaches only the generic foundation and responsibility boundary.

## Remaining generic Jayotee work

1. Add declarative native-build orchestration so packages do not duplicate opaque shell compilation logic.
2. Bind package and manifest hashes, target triple, compiler/linker identity, headers, sources, flags, libraries/frameworks, licenses, resolved or vendored dependency hashes, and output hashes.
3. Support contained native dependency publication without silently probing arbitrary host libraries.
4. Add static registration/native Windows loading only with native lifecycle receipts.
5. Define callback ownership, thread-affinity, re-entry, cancellation, and shutdown semantics before admitting callbacks.
6. Keep browser/Wasm profiles unable to load unrestricted native extensions.

Domain correctness, server/service compatibility, and live integration success belong to package release evidence, not Jayotee release evidence.
