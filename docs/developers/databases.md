# Database integration foundations

JAyoTee does not include a database engine, database driver, query builder, migration system, or record/ORM layer. Those are independently maintained packages or application modules. JAyoTee supplies the foundations that let them work without exposing compiler/runtime internals.

## Layer boundary

```text
application/domain code
  -> record, query, and migration porcelain       package-owned
  -> driver or protocol adapter                   package-owned
  -> generated native shim or pure-JAyoTee protocol   package-owned
  -> ABI, loader, packages, Results, Jobs          JAyoTee-owned
```

A package may combine several upper layers, but the JAyoTee repository must not copy its implementation or release tests merely to prove the language.

## What JAyoTee guarantees

JAyoTee owns generic plumbing:

- immutable package archives, release metadata, locks, installed-byte verification, and `pkg:` import resolution;
- constrained native manifests and deterministic shim/lock generation;
- fixed-width values, UTF-8, bytes, nullability, explicit ownership, and opaque capability handles;
- ABI, target, descriptor, and function-signature validation before native initialization;
- serialized calls for non-thread-safe extensions and active-call-aware close/unload;
- explicit `Native.call` versus `Native.call_blocking` admission;
- Results, workers, Jobs, partitioning, bounded queues, retries, and supervision;
- database-neutral compiler fixtures for nested handles, boxed booleans, and module calls.

Package-facing native sources must not include or depend on the runtime-internal `JytValue` representation.

## What packages own

A database package owns all domain behavior:

- native client source, headers, system-library policy, or wire protocol;
- connections, statements, results, transactions, pooling, and cancellation semantics;
- SQL dialect, escaping or prepared binding, row conversion, and error mapping;
- TLS/authentication compatibility and negotiated-security checks;
- build recipes, target matrices, live-server credentials, product receipts, and release cadence;
- models, datasets, migrations, validations, associations, and schema policy.

A driver bug normally requires a package release. A JAyoTee release is justified only when a small domain-neutral fixture demonstrates a generic ABI, loader, compiler, package-manager, scheduler, or opaque-handle defect.

## Ownership and blocking work

A live connection is mutable external state. Keep one connection and every child statement/result derived from it under one clear owner, commonly one partitioned Job lane. Do not allow concurrent use merely because the JAyoTee value containing the handle is immutable.

Potentially blocking native functions must declare `blocking: true`. Call them with `Native.call_blocking` from bounded workers or Jobs. The loader intentionally does not invent queue capacity, timeout, retry, or partition policy.

Release child resources before their parent connection, remove capabilities before waiting for active calls, and unload the extension only after every owned resource is closed.

## Consumer checklist

Before adopting a package:

1. Verify an immutable release and commit the resulting lock data.
2. Review the package’s native dependency and target policy.
3. Build native artifacts outside the immutable source cache.
4. Check that the package declares ownership, nullability, blocking, and thread-safety honestly.
5. Keep credentials out of source, lockfiles, and shell history.
6. Require receipts for the exact target, client/server combination, and security policy you deploy.
7. Read package-specific APIs and compatibility notes in that package’s own documentation.

The JAyoTee documentation describes these foundations only. It does not maintain package API examples, current package versions, connector matrices, or database release instructions.

## Current portability boundary

Unix dynamic loading is maintained through interpreter, native-C comparison, and the LLVM-hosted product lane. Native Windows extension loading/execution remains a separate promotion receipt. Browser/Wasm profiles must not load unrestricted native libraries.

Immutable source installation and native artifact construction are currently distinct steps. A future generic, declarative native-build command should record package and manifest hashes, target triple, compiler/linker identity, resolved or vendored dependency hashes, and output hashes. Until that exists, build recipes remain package-owned and must not be treated as JAyoTee language behavior.
