# Television and party applications belong in packages

Jayotee keeps a strict plumbing/porcelain boundary for television applications.

```text
Jayotee language/core
  ordinary functions, immutable values, actors, workers, Jobs, packages

Jayotee compiler/runtime plumbing
  HIR/MIR, direct LLVM, generic native ABI/callbacks, object emission

Jayotee stdlib
  Web, Http, Crypto, Json, Time, Process, Jobs, package locking

Third-party packages
  television UI adapters, QR rendering, lobby/room policy, game reducers

Application repository
  branding, prompts, credentials, persistence, deployment, store metadata
```

The core repository does not register `jayotee party`, `jayotee television`,
`jayotee ios-tv-app`, or `jayotee android-tv-app` as built-in commands. Locked packages
may register those commands for a project.

The initial package split is:

- `jyt_tv`: target-neutral public-display, QR-payload, and remote-action values;
- `jyt_ios_tv`: Apple TV/tvOS UIKit focus, remote, simulator, and receipt adapter;
- `jyt_android_tv`: Android/Google TV LEANBACK, D-pad, Gradle, and device adapter;
- `jyt_party`: room transport, lobby, mobile controllers, deterministic game
  reducers, and application scaffolding.

A project uses package-owned porcelain through the ordinary lock-bound command
registry:

```sh
jayotee package ensure --project . --update-lock
jayotee package commands --project .
jayotee ios-tv-app --out build/tvos --plan-only
jayotee android-tv-app --out build/android-tv --plan-only
jayotee party init --out "$HOME/dev/party_app" --name party_app
```

Unknown top-level commands are dispatched only after complete-tree package
verification. Built-in commands cannot be shadowed. The platform packages call
public compiler/mobile porcelain and do not depend on private product code in
`bin/subcmds` or `tools`.

## What remains in Jayotee

Jayotee may retain only irreducible application-neutral plumbing:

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
