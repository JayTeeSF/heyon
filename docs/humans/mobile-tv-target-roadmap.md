# Mobile and television target roadmap

JAyoTee's target north star is one ordinary language and compiler pipeline across
servers, desktops, phones, tablets, and television devices:

```text
JAyoTee source -> semantic HIR -> ABI MIR -> direct LLVM -> target-native application
```

The compiler, value semantics, actors, workers, Jobs, packages, and capability
rules remain shared. Platform UI and operating-system services are narrow native
hosts around code generated from ordinary JAyoTee. The ownership decision is defined
in [`native-mobile-plumbing-porcelain.md`](native-mobile-plumbing-porcelain.md):
core syntax stays scarce, target/ABI machinery is plumbing, build/install flows
are JAyoTee CLI porcelain, and reusable UI/platform behavior begins in packages.

## Target order

1. **iOS and iPadOS** — native arm64 device applications plus arm64/x86_64
   simulator builds, Apple SDK containment, sandbox-aware opaque resources,
   code signing, and App Store packaging.
2. **Android** — arm64-v8a and x86_64 through the Android NDK, native application
   integration, lifecycle-safe runtime ownership, and Play-compatible signing.
3. **tvOS** — Apple TV device/simulator targets reusing the proven Darwin/iOS
   compiler, signing, sandbox, and package closure.
4. **Google TV / Android TV** — reuse the Android native target with television
   lifecycle, remote-input, media, and packaging contracts.
5. **Browser-hosted applications** — use the separately maintained browser
   compiler only where the destination platform itself is a web runtime. This is
   a web target, not a substitute for native mobile or television distributions.

## Executable native iOS status

The maintained iOS path is executable:

```sh
./bin/jayotee mobile ios native-app \
  --source examples/mobile/native_ios_app.jyt \
  --out "$HOME/dev/hey-ios-native-app" \
  --launch
```

Ordinary JAyoTee is lowered through semantic HIR, ABI MIR, and direct LLVM into an
iOS Mach-O object. UIKit calls the exported JAyoTee manifest and action functions
directly. The generated host includes native navigation/list/form/secure-field
views, device-only Keychain, complete-protection storage, HTTPS health checking,
and a privacy manifest. These host facilities are evidence for future
`jyt_mobile`/`jyt_ios` packages, not reasons to add language syntax.
Physical-device signing is available through `jayotee mobile ios device-app`;
archive/IPA generation and App Store validation remain application release
responsibilities.

## Evidence levels

For every platform, report these independently:

- target object emitted;
- application linked;
- application executed on a simulator/emulator;
- application executed on real hardware;
- signed installable package produced;
- store/publication policy satisfied.

A browser-hosted application may prove the browser target. It cannot claim
native iOS, Android, tvOS, or Google TV promotion.

## Dependency order

Native mobile work proceeds in parallel with desktop publication because VSS
exposes concrete compiler and capability requirements. Store publication still
depends on reusable signing, provenance, and release-index contracts. Android
now links ordinary-JAyoTee direct-LLVM ELF objects through JNI; do
not describe the current structural project as parity with native iOS. After
iOS and Android prove common lifecycle and view contracts, extract package
candidates before considering any standard-library promotion.
