# Third-party Jayotee packages

Jayotee packages are ordinary source repositories with immutable versioned releases.
Package APIs, compatibility matrices, and release notes belong in each package
repository. Jayotee defines the generic consumer trust boundary: graph resolution,
locks, integrity, installation, audit, import verification, and registered
commands.


## Discover published releases

The canonical package catalog is `https://jayotee.org/packages/`. Resolve versions through the registry and commit the resulting immutable lock evidence; documentation never acts as a version registry.

## Declare project dependencies

A consuming project commits `jyt-package.json` and `jyt.lock.json`, but not the
installed `.jyt/` tree:

```json
{
  "name": "quiz_app",
  "version": "0.1.0",
  "registry": "https://jayotee.org/packages/registry-v1.json",
  "dependencies": {
    "example_web": "^1.2.0",
    "example_mobile": "~2.4"
  }
}
```

A dependency may also pin a local/remote immutable release source explicitly:

```json
{
  "dependencies": {
    "local_example": {
      "version": "1.0.0",
      "release": "vendor/local_example-1.0.0.release.json",
      "release_sha256": "...",
      "archive": "vendor/local_example-1.0.0.zip"
    }
  }
}
```

## Resolve, restore, verify, and audit

```sh
# Resolve the complete graph and atomically update the lock/install tree.
jayotee package ensure --project . --update-lock

# Recreate the installation exactly from the existing lock. Registry metadata is
# not consulted and lock bytes cannot change.
jayotee package ensure --project . --locked

# Offline complete-tree verification.
jayotee package verify --project .

# Reverify installed bytes and reacquire registry/release/archive evidence.
jayotee package audit --project .
```

The resolver is deterministic highest-compatible with backtracking. It rejects
cycles and impossible version intersections and does not publish a partial graph.
Requirements support exact/comparator ranges, comma/whitespace intersections,
`||` alternatives, caret, tilde, and wildcards.

The lock binds project identity, root declarations, every graph edge, exact
versions, release/archive/manifest/content hashes, per-file hashes, archive
sources, module aliases, and registered package commands. An update rejects a
new payload that reuses an already locked name/version with different content.

## Import locked modules

```jayotee
import 'pkg:example_web/main'
```

A `pkg:` import is accepted only when the installed package, manifest alias,
lock entry, and source bytes agree. Package manifest module keys are stable
public aliases; their archive paths are private implementation details.

## Use package-provided commands

A package may declare ordinary Jayotee command source files in its manifest. The
project lock derives a collision-checked registry:

```sh
jayotee package commands --project .
jayotee package command-path serve --project .
jayotee serve --port 8080
```

Built-in commands cannot be shadowed, two packages cannot claim the same command,
and command source paths must be safe declared package files. Jayotee verifies the
complete installed tree before every lookup/dispatch.

## Registry index

Jayotee consumes a registry-neutral JSON index. Each package/version entry binds an
immutable release JSON and archive plus their expected hashes. Local paths and
bounded HTTP/HTTPS sources use the same contract. Hosting layout, credentials,
publication policy, and Git workflow remain external.

The package lock and release metadata are the complete machine-readable index and integrity contracts.

## Package contents

A package release declares identity, version, public module aliases,
dependencies, commands, exact files, and file hashes in `jyt-package.json`.
Native packages may additionally include `jayotee.native.json`, package-owned C
headers/sources, and build recipes. Native manifests describe stable ABI types,
ownership, nullability, blocking behavior, thread safety, libraries, and the
descriptor symbol; they must not expose `HeyValue` or raw host pointers.

## Author and publish immutable assets

Generic authoring begins with:

```sh
jayotee package init my_package --path "$HOME/dev/my_package"
cd "$HOME/dev/my_package"
bin/check
```

Release construction and publication are delegated to independently versioned
`hey_packager` tooling. Publish immutable assets such as:

```text
NAME-VERSION.zip
NAME-VERSION.release.json
```

The release metadata binds archive, manifest, canonical content, and file hashes.
Moving branch archives and mutable `latest` URLs are not verified releases.
Required documentation sets, website paths, source/LLM handoffs, Git commits,
tags, credentials, and registry publication policy do not belong in Jayotee core.

## Native artifact boundary

Verified package installation proves source/release bytes, not that a target
native library was built. Native output belongs in an application/deployment
build directory. Package recipes must record targets/toolchains, vendored hashes
or system requirements, flags/libraries/frameworks/licenses, generated native
manifest lock data, artifact hashes, and compile/load/run receipts.

## Native mobile and television packages

UI and operating-system services remain package-shaped:

- target-neutral lifecycle/navigation/action/accessibility contracts;
- iOS/tvOS UIKit/TVUIKit, Keychain, entitlement, focus, and signing adapters;
- Android/Google TV Activity/View/Compose, Keystore, focus/remote, Gradle/JNI,
  and manifest adapters;
- application-owned screen vocabulary, room/session protocol, QR presentation,
  scoring, credentials, privacy/store metadata, and release policy.

Jayotee owns target triples, object emission, stable ABI/callback plumbing, opaque
handles, general network/image facilities, and small build/install/receipt
porcelain. A package bug should be reduced to a package-neutral compiler/runtime
fixture before changing core.

## Generated package cache and Git

```gitignore
.jyt/
**/.jyt/
```

Commit manifests and locks. A project that deliberately vendors immutable
payloads should use a separately documented location such as `vendor/packages/`
rather than weakening the default cache rule.

## Television and party package split

The first extracted television/application packages are deliberately external:

- `jyt_tv` — target-neutral public-display and QR/remote descriptors;
- `jyt_ios_tv` — tvOS UIKit/focus/remote/simulator adapter;
- `jyt_android_tv` — Android/Google TV LEANBACK/D-pad/Gradle adapter;
- `jyt_party` — room transport, lobby, mobile controllers, and game reducers.

These packages may register lock-bound commands such as `ios-tv-app`,
`android-tv-app`, and `party`. They are not built-in Jayotee commands. The language
repository tests only package-neutral compiler/runtime/stdlib contracts and the
absence of product porcelain from core.
