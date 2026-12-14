# Distributions and platform support

## Versioning policy

JAyoTee follows a two-phase versioning policy maintained by the project Maintainer:

- **Pre-`1.0` (`0.1.x`) cadence:** Releases during private beta and early development use conservative patch increments (`0.1.2`, `0.1.3`, `0.1.4`, ...). Minor version bumps (`0.2.0`, etc.) are deliberately slow and reserved until the Maintainer formally begins the roadmap toward `1.0.0`.
- **Road to `1.0.0` and beyond:** Once the formal roadmap to `1.0.0` begins, JAyoTee adopts strict Semantic Versioning (`MAJOR.MINOR.PATCH`) backed by a documented stability, deprecation, and migration plan.

See [`docs/RELEASE_NOTES.md`](../RELEASE_NOTES.md) for the release history.

## Product requirement: one target archive, no recipient toolchain

JAyoTee should be installed the way users experience Go or Rust: download one archive for the exact operating system and architecture, extract it into one versioned directory, and put its public commands on `PATH`.

That does **not** require the archive to contain literally one executable. The compiler still needs its standard library, target runtime object, linker, target system interface, and package metadata. Combining all of those into one enormous executable would make updates, signing, diagnostics, and licensing harder without improving the user experience.

The release goal is therefore:

```text
jayotee-VERSION-linux-x64.tar.gz
jayotee-VERSION-darwin-arm64.tar.gz
jayotee-VERSION-windows-x64.zip
```

Each target archive must:

- run `jayotee`, `jayotee -i`, and package commands without an installed C/C++ compiler;
- contain the target LLVM compiler/linker pieces actually used by JAyoTee;
- contain a precompiled JAyoTee runtime and every redistributable native dependency;
- compile and run a real application after the archive is moved away from its build path;
- install under `/opt/jayotee/VERSION` or `~/.local/jayotee/VERSION` on Unix, and `%LOCALAPPDATA%\Programs\JAyoTee\VERSION` on Windows;
- expose small links or launchers in `/usr/local/bin`, `~/.local/bin`, or the Windows user `PATH`.

Visual Studio Build Tools, Xcode, Homebrew LLVM, GCC, and Clang are release-builder dependencies only. They must not be ordinary recipient prerequisites once a target archive is promoted.


## Choose the correct release command

Preflight a product release before starting the expensive closure gate:

```sh
./bin/jayotee target doctor --target darwin-arm64
./bin/jayotee target doctor --target linux-x64
```

`./bin/jayotee target release` creates an actual self-contained compiler archive
for `darwin-arm64` or `linux-x64`. The temporary Windows command is deliberately
different:

```sh
./bin/jayotee windows runtime-test-bundle --out jayotee-windows-native-test.zip
```

That ZIP collects native Win32 runtime evidence and temporarily uses Build
Tools. It is not a compiler distribution. There is no supported
`target release --target windows-x64` until prebuilt JAyoTee/LLVM/linker/runtime
closure exists. See the [complete command-line guide](command-line.md).

## Linux and Darwin target archive pack, verify, and release proof

Target archive v3 wraps a Linux x64 or Darwin arm64 contained SDK in one recipient download:

```sh
./bin/jayotee target pack \
  --sdk dist/jayotee-VERSION-linux-x64 \
  --target linux-x64 \
  --out "$HOME/Downloads/jayotee-VERSION-linux-x64.tar.gz"

./bin/jayotee target verify \
  --archive "$HOME/Downloads/jayotee-VERSION-linux-x64.tar.gz" \
  --target linux-x64
```



The same lifecycle applies to Apple Silicon:

```sh
./bin/jayotee target pack \
  --sdk dist/jayotee-VERSION-darwin-arm64 \
  --target darwin-arm64 \
  --out "$HOME/Downloads/jayotee-VERSION-darwin-arm64.tar.gz"

./bin/jayotee target verify \
  --archive "$HOME/Downloads/jayotee-VERSION-darwin-arm64.tar.gz" \
  --target darwin-arm64
```

Payload verification uses `sha256sum` where available and macOS
`shasum -a 256` otherwise. Packaging preserves relative SDK symlinks and
executable modes and supports GNU or BSD tar. Cross-host verification may prove
layout and checksums, but reports native execution as skipped rather than
promoting the target.

A matching native host may build the exact release artifact with:

```sh
./bin/jayotee target release \
  --target linux-x64 \
  --out "$HOME/Downloads/jayotee-VERSION-linux-x64.tar.gz"
```

Use `darwin-arm64` on Apple Silicon. The release command runs the strict SDK
closure gate, consumes that exact exported SDK, packs it, and verifies it. It
refuses host/target mismatches. Signing/notarization and publication remain
required after this local release receipt.

Long native closures are checkpointed and may be run explicitly:

```sh
./bin/jayotee target release prepare \
  --target linux-x64 \
  --work-dir build/target-release/linux-x64 \
  --fresh

./bin/jayotee target release finish \
  --target linux-x64 \
  --work-dir build/target-release/linux-x64 \
  --out "$HOME/Downloads/jayotee-VERSION-linux-x64.tar.gz"
```

`prepare` records a deterministic source-archive digest, preserves the exact
contained SDK and `closure.log`, and prints each release stage before it runs.
`finish` refuses a changed source identity. The ordinary one-command form uses
the same checkpoint and automatically reuses a completed matching preparation.
Use `--fresh` only when intentionally discarding stale or incomplete work.

The finish phase also writes `STAGED-ARCHIVE.json` after copying the exact SDK, attaching metadata, and completing payload checksums. If tar/digest/verification is interrupted, rerun the same finish command; it reuses that identity-bound stage instead of copying or hashing the SDK again.

After native verification succeeds, finish writes `<archive>.release.json`. The canonical JSON receipt binds the target, complete source ZIP identity, archive SHA-256, native execution, one-download status, and recipient-compiler independence. It deliberately records `publication_ready=false` and `publication_signing=pending` until licenses, SBOM, platform signing/notarization, and reproducible publication are complete.

Use `--extract-to DIR` when the already-verified payload should be retained for
installation or a target-host receipt. Verification still expands and checks
the archive once; it does not delete that checked tree afterward.

The packer refuses SDKs that do not report `self_contained_sdk=true`, stages
the complete tree with SDK-safe symlink handling, and emits:

- one deterministic `tar.gz` with a single versioned top-level directory;
- `manifest.json`, `VERSION.txt`, and `TARGET.txt`;
- `SHA256SUMS` covering regular payload files;
- a publication `.sha256` sidecar for the complete archive;
- `install.sh` and `uninstall.sh`.

After extracting the archive, a normal user install is:

```sh
./install.sh --user
```

This installs under `~/.local/jayotee/VERSION` and links the public commands in
`~/.local/bin`. A system installation uses:

```sh
sudo ./install.sh --system
```

This installs under `/opt/jayotee/VERSION` and links commands in `/usr/local/bin`.
Custom test or managed prefixes use `--prefix DIR --bin-dir DIR`. The installer
verifies `SHA256SUMS` before publication. The uninstaller removes only symbolic
links that still point to its own installed version, then removes that version
root.

v0.99.282a binds this mechanism to the maintained real Linux closure gate. The
gate exports the exact SDK only after relocated compiler, sysroot, native
library, and compiler-free run-bundle execution pass. The archive is then
verified, installed into an unrelated prefix, and used with `PATH=/nonexistent`,
`LD_LIBRARY_PATH=/nonexistent`, and checkout discovery removed to compile and
run the OpenSSL fixture. `ldd` must resolve `libssl` and `libcrypto` from the
installed archive. This is the first executable one-download compiler archive
receipt; public signing/publication automation remains separate work.

## Three-root SDK closure

A target-contained SDK is staged from three explicit roots:

```text
JYT_SDK_TOOLCHAIN_ROOT  -> libexec/jyt/toolchain
JYT_SDK_SYSROOT_ROOT    -> libexec/jyt/sysroot
JYT_SDK_NATIVE_ROOT     -> lib/jyt/native
```

Build it with:

```sh
make dist-sdk-host-contained \
  JYT_SDK_TOOLCHAIN_ROOT=/path/to/clang-lld-resources \
  JYT_SDK_SYSROOT_ROOT=/path/to/target-sysroot \
  JYT_SDK_NATIVE_ROOT=/path/to/relocatable-native-libraries
```

Installed compilation uses the SDK-local compiler, linker, sysroot, runtime object, and native libraries. Linux applications receive `$ORIGIN/../lib/jyt/native`; Darwin applications receive `@loader_path/../lib/jyt/native`.

Darwin contained builds now require `bin/ld64.lld` in the staged toolchain and pass its exact path to relocated Clang through `--ld-path=...`. This prevents relocated Clang from falling back to a missing `ld` on `PATH`.

The staged toolchain also merges the runtime library trees adjacent to both Clang and `ld64.lld`. Homebrew can install `llvm` and `lld` as separate formulae; the linker retains `@loader_path/../lib` references such as `liblldELF.dylib`, so copying only the LLVM prefix is not a self-contained linker closure.

## Release provenance and publication truth

Target archive v3 includes `RELEASE-PROVENANCE.json`, `THIRD-PARTY-INVENTORY.json`, and `SHA256SUMS`. The checksum file is the canonical file inventory. Provenance records the compiler pipeline, target, deterministic archive metadata, and whether native receipt, signing, license inventory, and SBOM evidence are complete.

A packed or natively verified archive is not automatically publishable. Current archives deliberately contain:

```text
publication_ready=false
license_inventory_complete=false
sbom_complete=false
```

Publication tooling may change those fields only after exact third-party versions/licenses, a complete SBOM, the native target receipt, source provenance, and platform signatures/notarization are attached.

## Two artifact kinds

### Slim hermetic codegen SDK (~49 MB) vs full Clang SDK

Ordinary JAyoTee compilation doesn't need a C frontend at all — JAyoTee compiles straight to LLVM IR (`.ll` / `.bc`). In `v0.1.6`, the slim hermetic codegen packager (`tools/jyt_codegen_sdk.jyt`) bundles `opt`, `llc`, `lld`, the prebuilt runtime archive (`libjyt_rt.a` + `libjyt_rt_thinlto.a`), and clean-room system stubs, keeping the self-contained SDK compact instead of shipping a ~350 MB bundled Clang tree.

### Native TLS with zero recipient `-dev` headers

Recipients never need OpenSSL development headers installed just to build or run HTTPS apps:

- **macOS (and Apple platforms):** JAyoTee auto-links Apple's native `Network.framework` and `Security.framework` directly into compiled binaries.
- **Linux:** Compiled binaries load system OpenSSL 3 (`libssl.so.3` and `libcrypto.so.3`) dynamically at runtime via `dlopen` when TLS or EVP crypto is used.
- **Windows:** Compiled binaries use Windows' built-in Schannel TLS and I/O Completion Ports (IOCP) directly with no OpenSSL dependency.

### Compiler SDK layout

The SDK contains the native compiler commands, standard library, documentation, examples, and cached target OS `PAL` bitcode/objects:

```text
bin/jayotee
bin/jayotee-selfc
bin/jayotee-package
libexec/jyt/jyt-repl
libexec/jyt/jyt-selfc-pipeline
libexec/jyt/codegen/bin/opt, llc, ld.lld or ld64.lld
libexec/jyt/sysroot
lib/jyt/runtime/libjyt_rt.a (+ libjyt_rt_thinlto.a)
lib/jyt/native
stdlib
```

Ordinary application builds link the cached target OS `PAL`. Recipients do not install C or OpenSSL development headers merely to use JAyoTee.

The compiler searches for LLVM codegen/linking tools in this order:

1. `JYT_LLVM_CC` or `CLANG` when explicitly configured for development;
2. `libexec/jyt/codegen/bin/{opt,llc,lld}` (or `libexec/jyt/toolchain/bin/clang`) inside the installed SDK;
3. `clang` on `PATH` only as a source-checkout fallback.

A contained Darwin compiler also resolves `libexec/jyt/toolchain/bin/ld64.lld` and passes it explicitly. A contained Linux compiler selects the bundled LLD driver.

### Precompiled application bundle

A run bundle contains one already-compiled native application and no compiler:

```sh
make dist-run-host \
  RUN_APP=build/my-app \
  RUN_APP_NAME=my-app
```

The result contains `bin/my-app` plus the native libraries that application needs. It is the smallest artifact for recipients who only run an application.

## Relocation and compiler closure

`make dist-host` is the canonical SDK construction graph used by local releases and container vendoring. Vendoring does not maintain a second compiler bootstrap. The graph pins `jayotee-selfc`, `jayotee`, and `jayotee-package` to the bootstrap compiler inside their own release directory.

Installed tools must work outside the source checkout:

- `bin/jayotee-selfc` discovers `libexec/jyt/jyt-selfc-pipeline` and the copied `stdlib/`;
- `bin/jayotee` resolves the SDK root from its installed path and passes that root into cached applications;
- delegated pure-JAyoTee stdlib calls use temporary files, never checkout-local `build/` state;
- target linking uses only the staged compiler, linker, sysroot, runtime object, and native roots.

## Current platform truth

| Target | Product compiler archive | Precompiled app bundle | Recipient compiler required | Native target receipt |
|---|---:|---:|---:|---:|
| Linux x64 | real contained SDK packed/installed/compiled | proven | no | executable archive receipt passed |
| macOS arm64 | archive v2 and strict release gate implemented | run-bundle candidate | no by design | blocked before closure by missing `ld64.lld` on the tested Mac |
| Windows x64 | not yet built as the product JAyoTee compiler | native runtime promotion harness only | current test harness temporarily installs Build Tools | minimal probe passed; rich aggregate blocked; component matrix pending |

Windows is not implemented as a promoted product compiler distribution yet. The v0.99.277a-v0.99.291a ZIP is a target-host **runtime promotion test**, not the intended language installer. Its Microsoft C++ installation step exists only to compile the receipt on the target while the actual self-contained `jayotee.exe` distribution is unfinished.




## Endpoint security and release signing

Unsigned, newly generated Windows executables may be blocked before they start.
The promotion harness records that as endpoint-security/application-control
evidence and never asks the user to disable protection. Public Windows archives
must be Authenticode-signed and timestamped; public macOS archives must be
properly code-signed and notarized. Artifact signing is a publication gate, not
a compiler semantic.

## Structural verification versus native promotion

Compiler matrices must remain runnable on ordinary development hosts. Contract
979 therefore invokes the Darwin closure gate with
`JYT_TARGET_RECEIPT_MODE=optional`: when `ld64.lld`, the macOS SDK, or OpenSSL
is unavailable, the contract records an explicit skip and continues checking
the source/layout invariants.

Promotion remains stricter. Running
`test/regression_darwin_sdk_target_closure.sh` directly uses required mode,
fails on any missing prerequisite, and must compile and execute the relocated
application on Apple Silicon. Optional mode can never set a platform promoted.

## Windows command-line use

Windows users routinely use command-line development tools through Windows Terminal, PowerShell, Command Prompt, IDE terminals, and editor tasks. JAyoTee does not need a GUI merely to run programs.

The intended product commands are:

```powershell
jayotee .\hello.jyt
jayotee build .\hello.jyt -o .\hello.exe
.\hello.exe
```

A `.jyt` file can also be associated with `jayotee.exe` later, but file association is convenience rather than the language execution model. Editor integration and a desktop IDE are separate products; they are not prerequisites for a working Windows compiler.

## Shell-script policy

Released public commands are compiled JAyoTee binaries. Distribution staging does not ship Bash, Ruby, Python, or Node launchers.

A source checkout may retain tiny bootstrap scripts before an installed `jayotee` exists. Target promotion harnesses may also contain platform scripts, but those scripts must not be confused with the final product archive.

## Normalized SDK-tree copying

Compiler resource directories and platform SDKs may contain internal compatibility symlinks. Distribution staging and vendoring use `Files.copy_sdk_tree`, which:

- never follows a symlink while walking;
- preserves relative links whose lexical targets remain inside the copied root;
- rejects absolute links, root escapes, sockets, devices, and other special files;
- preserves internal alias cycles without traversing them;
- applies the same policy during staging and final vendor publication.

## One truthful desktop target matrix

```sh
./bin/jayotee target matrix
./bin/jayotee target matrix --verify
./bin/jayotee target matrix --json
```

The matrix deliberately reports three different layers:

1. **structural verification** — the compiler, linker, archive, or test-bundle
   shape can be constructed on the current host;
2. **native receipt** — the exact artifact executed on its matching target host;
3. **publication readiness** — signing, notarization, licenses, SBOM, and
   reproducibility are complete.

These layers never imply one another. Windows can therefore be structurally
green while remaining without a product compiler archive and while enterprise
endpoint-policy acceptance remains external.

## Native compiler smoke before receipt publication

Native `target release finish` now verifies the extracted archive by compiling a
fresh source file from outside the archive with an empty environment, executing
the result, and requiring its Reflection answers with no side file: the metadata is
linked into the executable. The resulting release sidecar contains
`compiler_smoke: "passed"` and `reflection_embedded: true`.

```sh
./bin/jayotee target verify \
  --archive jayotee-VERSION-TARGET.tar.gz \
  --target TARGET \
  --compiler-smoke
```

Payload checksums are generated inside one JAyoTee process with streaming SHA-256.
This avoids launching one checksum utility per file while retaining the portable
`SHA256SUMS` format used by Linux and macOS verification tools.

## Maintainer copy/paste workflow

For exact source-archive application, one-commit-per-slice policy, guarded
verification, Linux/Darwin vendoring, documentation publication, Windows bundle
generation, and mobile commands, use
[`docs/humans/install-and-deploy-everywhere.md`](../humans/install-and-deploy-everywhere.md).


### SDK-local compiler helper cache

A packaged SDK ignores a foreign `JYT_COMPILER_BUILD_DIR` inherited from a
source checkout. `JYT_COMPILER_BUILD_DIR` remains valid when `JYT_ROOT` names
the same SDK; `JYT_SDK_COMPILER_BUILD_DIR` is the explicit SDK-only override.
Otherwise compiler helpers default to a cache under `$HOME/.cache/JAyoTee` keyed
by the SDK version and resolved SDK location.
On Darwin, internal compiler helper processes receive the relocated
`lib/jyt/native` directory through `DYLD_LIBRARY_PATH`.
