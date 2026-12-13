# iOS and iPadOS target foundation

JAyoTee has one maintained native iOS direction plus a structural object-emission surface:

- [`jayotee mobile ios native-app`](ios-native-app.md) lowers ordinary JAyoTee through HIR/MIR/direct LLVM into an iOS Mach-O object and links a UIKit application;
- `jayotee mobile ios sdk` emits structural device/simulator probe objects;

## Check the native prerequisites

```sh
./bin/jayotee mobile ios doctor
```

On macOS with Xcode installed, the doctor reports:

- the Clang selected by `xcrun`;
- the iPhoneOS SDK path;
- the iPhoneSimulator SDK path;
- whether native linking prerequisites are present.

On Linux or another non-Apple host, Clang can still prove structural Mach-O object
emission, but Apple SDK linking and signing remain unavailable.

## Emit the structural SDK candidate

```sh
./bin/jayotee mobile ios sdk --out build/hey-ios-sdk
```

The command emits:

```text
objects/hey-ios-device-arm64.o
objects/hey-ios-simulator-arm64.o
objects/hey-ios-simulator-x86_64.o
include/hey_ios_probe.h
manifest.json
STATUS.md
```

All three `.o` files are actual 64-bit Mach-O objects. `manifest.json` records their
target triples and SHA-256 digests.

## Evidence levels

The structural bundle currently proves:

- arm64 iPhone/iPad object emission;
- arm64 simulator object emission;
- x86_64 simulator object emission;
- deterministic object hashing and target manifest publication.

The structural SDK alone does not prove:

- application behavior from ordinary JAyoTee;
- simulator launch;
- real-device launch;
- code signing or provisioning profiles;
- signed IPA production;
- App Store submission.

The direct-native application command now closes UIKit linking and direct JAyoTee function invocation. Device signing, provisioning, archive/IPA generation, and App Store validation remain separate evidence levels.

## Canonical `$HOME/dev` commands

Use the copy/paste commands in
[`docs/humans/install-and-deploy-everywhere.md`](../humans/install-and-deploy-everywhere.md).
They generate the SDK under `$HOME/dev/hey-ios-sdk` and also document the exact
commands for inspecting the previously downloaded v0.99.319a archive.

## Direct-native application

