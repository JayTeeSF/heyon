# Native package extensions

JAyoTee native extensions are generated from a constrained package manifest. They do not link against, embed, or expose the internal `HeyValue` layout.

## Generate a shim

```sh
./bin/jayotee native generate \
  jyt.native.json \
  --out build/native-math-generated
```

The command produces:

- `jyt_native_abi.h` (plus `hey_native_abi.h` compatibility header), the versioned package-facing C ABI;
- `<package>_ffi.h` and `<package>_ffi.c`, deterministic wrappers;
- `jyt.native.lock.json`, a canonical record of ABI version, target, manifest hash, sources, headers, libraries, and descriptor symbol.

## Supported value surface

ABI v2 supports booleans, fixed-width integers, `double`, borrowed UTF-8 views, borrowed or owned byte views, nullable values, and opaque handles. Ownership and nullability are explicit. Raw pointer spellings and scalar ownership are rejected.

Descriptors include machine-readable argument tags, argument count, and return tag for every generated function. The runtime marshals values from the descriptor rather than guessing from their JAyoTee representation. In particular, an opaque handle remains a capability even though its public JAyoTee representation is an integer token.

Generated wrappers export a package-specific `HeyNativeExtensionV1` descriptor and one uniform typed invoke function. Each function records its stable signature plus `blocking` and `thread_safe` metadata.

## Load and call an extension

```jayotee
import 'stdlib:Native'

program
  let opened = Native.open(
    './libnative_math.so',
    'jyt_native_native_math_extension_v1'
  )
  let extension = opened.value.handle

  says Native.call(extension, 'add_i64', [20, 22]).value
  says Native.close(extension).ok
end
```

`Native.open` validates ABI version and descriptor shape before returning an opaque capability. `Native.status` exposes package/version/target/hash/function-count metadata without exposing a pointer.

Functions lacking `thread_safe: true` are serialized per extension. Functions with `blocking: true` are rejected by `Native.call` at run time **and** checked at compile time by the MIR verifier (`L-ACT-37`): calling a blocking native function directly from an actor turn or Web handler fails verification so you don't stall the scheduler. Invoke blocking extensions with `Native.call_blocking` from a bounded worker or Job instead. Automatic Job routing is intentionally absent because callers must choose capacity, timeout, retry, and partition policy.

### Static Native ABI v2 bridge

In `v0.99.617a`, `jayotee native` also generates static ABI v2 wrapper bridges backed by opaque helper functions (`hey_native_v2_utf8_view`, `hey_native_v2_bytes_view`, `hey_native_v2_return_owned_bytes`, `hey_native_v2_boxed_handle`, `hey_native_v2_fail`) in `hey_native_abi.h`. Static bridges skip dynamic descriptor dispatch while keeping the exact same isolation guarantee: native extensions never see or depend on JAyoTee's internal `HeyValue` layout.

## Lifecycle and child handles

A package may return owned handles and use borrowed handles as arguments. The package defines parent/child relationships, but the public boundary must make ownership deterministic:

- remove a capability before waiting for active calls so new work cannot race close;
- release borrowed child resources before their parent;
- wait for active calls before package shutdown and dynamic unload;
- close remaining extensions during runtime shutdown;
- never expose a native pointer as an ordinary integer.

An immutable JAyoTee object containing a handle does not make the underlying resource immutable or thread-safe. Keep stateful native resources under one explicit owner, often a partitioned Job lane.

## JAyoTee-compiled libraries (the compiled REPL)

One kind of library is not a package: a library the JAyoTee compiler itself emits, today only a compiled REPL entry (`jayotee repl`, `tools/jyt_repl.jyt`). It is loaded by the same `Native.open`, with three additions to ABI v2 that a package can never use:

- the value tag `HEY_NATIVE_VALUE_HEY` (9): a JAyoTee value passed as the runtime's own value cell, opaque in the header. As an argument it is borrowed for the call; as a result the callee hands over a cell it owns, taken unchanged. No conversion and no copy happen at the crossing;
- the function flag `HEY_NATIVE_FUNCTION_HEY_ABI`: tag 9 is legal only on a function with this flag, and `Native.open` refuses a descriptor that uses it elsewhere;
- residency: a library with a `HEY_ABI` function is never closed, not by `Native.close` (it answers `native_resident`) and not at runtime shutdown, because code it handed out (an actor it spawned, a function value) may still run. `Native.status` reports `resident`.

The descriptor is emitted in JAyoTee by the compiler (`HeyMirLlvm` `session_entry`: the descriptor, its one function `run` and an invoke trampoline), never by `jayotee native`, whose manifest types do not include a JAyoTee value. A runtime failure inside a `HEY_ABI` function unwinds like a failure in any JAyoTee call, to the caller's own recovery (the REPL runs each entry as one Job attempt), after the loader has left the call.

This minimal form keeps dynamic loading behind one uniform `Native.call` entry per compiled REPL turn while JAyoTee values cross without conversion.

## Package responsibility

JAyoTee owns ABI negotiation, manifest validation, deterministic generation, typed marshalling, loading, blocking/thread-safety enforcement, and lifecycle closure. Packages own native dependencies, domain APIs, error semantics, build recipes, platform matrices, external-service receipts, and release cadence.

The language repository keeps only small package-neutral fixtures. Production driver/framework implementations and their API documentation remain in independently versioned package repositories.

## Current boundary

In `v0.99.617a`, JAyoTee ships deterministic shim generation, static and dynamic Native ABI v2 invocation, and compile-time blocking-call verification (`L-ACT-37`) through the unified native compiler pipeline (`HIR -> MIR -> HeyMirLlvm`). Callback/thread-affinity semantics and browser profiles remain separate design and promotion boundaries.

Immutable package installation and target-native construction are not yet one declarative operation. A future generic native-build receipt should bind package/manifest hashes, target, toolchain, dependency inputs, and output hashes without introducing library-specific logic into JAyoTee.
