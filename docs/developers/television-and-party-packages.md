# Television and party applications belong in packages

Heyon keeps a strict plumbing/porcelain boundary for television applications.

```text
Heyon language/core
  ordinary functions, immutable values, actors, workers, Jobs, packages

Heyon compiler/runtime plumbing
  HIR/MIR, direct LLVM, generic native ABI/callbacks, object emission

Heyon stdlib
  Web, Http, Crypto, Json, Time, Process, Jobs, package locking

Third-party packages
  television UI adapters, QR rendering, lobby/room policy, game reducers

Application repository
  branding, prompts, credentials, persistence, deployment, store metadata
```

The core repository does not register `heyon party`, `heyon television`,
`heyon ios-tv-app`, or `heyon android-tv-app` as built-in commands. Locked packages
may register those commands for a project.

The initial package split is:

- `hey_tv`: target-neutral public-display, QR-payload, and remote-action values;
- `hey_ios_tv`: Apple TV/tvOS UIKit focus, remote, simulator, and receipt adapter;
- `hey_android_tv`: Android/Google TV LEANBACK, D-pad, Gradle, and device adapter;
- `hey_party`: room transport, lobby, mobile controllers, deterministic game
  reducers, and application scaffolding.

A project uses package-owned porcelain through the ordinary lock-bound command
registry:

```sh
heyon package ensure --project . --update-lock
heyon package commands --project .
heyon ios-tv-app --out build/tvos --plan-only
heyon android-tv-app --out build/android-tv --plan-only
heyon party init --out "$HOME/dev/party_app" --name party_app
```

Unknown top-level commands are dispatched only after complete-tree package
verification. Built-in commands cannot be shadowed. The platform packages call
public compiler/mobile porcelain and do not depend on private product code in
`bin/subcmds` or `tools`.

## What remains in Heyon

Heyon may retain only irreducible application-neutral plumbing:

- portable LLVM IR and native object generation;
- target triples, ABI, pointer width, calling conventions, and object formats;
- generic native callback descriptors and opaque handles;
- general build/sign/install/launch evidence boundaries;
- cross-platform stdlib facilities used by many unrelated applications.

UIKit/TVUIKit, LEANBACK, D-pad focus, QR presentation, room membership,
spectators, game rules, cards, dictionaries, scoring, and product UI do not
belong in the language or standard library.

## Promotion rule

A package capability may move inward only after multiple independent
applications prove a stable target-neutral contract. Product convenience alone
is not a reason to add syntax, runtime intrinsics, stdlib modules, or built-in
commands.
