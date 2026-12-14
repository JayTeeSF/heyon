# Vendor stdlib and command

`stdlib:Vendor` owns JAyoTee distribution vendoring. The command-line entry point is:

```sh
./bin/jayotee vendor --repo ../my_app
```

The launcher is intentionally thin. It sets the JAyoTee source root and runs the compiled `stdlib:Vendor` tool (`tools/jyt_vendor.jyt`), keeping argument parsing, target selection, copying, verification, and container cross-build planning in JAyoTee instead of a growing shell script.

## What vendoring does

For a target app repository:

```sh
./bin/jayotee vendor --repo ../my_app
```

JAyoTee copies the current platform dist into:

```text
../my_app/vendor/jayotee/<target>/
```

For an exact vendor root:

```sh
./bin/jayotee vendor --vendor-dir ../my_app/vendor/jayotee
```

JAyoTee copies into:

```text
../my_app/vendor/jayotee/<target>/
```

A successful run prints:

```text
vendored JAyoTee 0.99.xa for darwin-arm64
source: /path/to/jayotee/dist/jayotee-0.1.6-darwin-arm64
dest:   /path/to/app/vendor/jayotee/darwin-arm64
stdlib:Web present
```

## Options

```text
--repo PATH             Target app repo root.
--vendor-dir PATH       Exact vendor root.
--target TARGET         linux-x64, linux-arm64, darwin-arm64, darwin-x64.
--no-build              Copy an existing dist instead of running make dist-host.
--minimal               Copy only bin, stdlib, Version.jyt, and README.md.
--container VALUE       auto, docker, podman, or off.
--container-image IMG   Default debian:bookworm-slim.
--help                  Print usage.
--version               Print JAyoTee version.
```

Use `--repo` or `--vendor-dir`, not both.

## Current host vendoring

On an M3 Mac:

```sh
cd "$HOME/dev/jayotee"
./bin/jayotee vendor --repo "$HOME/dev/my_app"

cd "$HOME/dev/my_app"
vendor/jayotee/darwin-arm64/bin/jayotee --version
make check
git status --short
git add vendor/jayotee
git commit -m "Revendor JAyoTee $(vendor/jayotee/darwin-arm64/bin/jayotee --version) darwin-arm64"
./bin/update_llm
```

This populates:

```text
vendor/jayotee/darwin-arm64/
```

## Linux x64 vendoring from macOS

When `--target` differs from the host target and the target is Linux, `stdlib:Vendor` can run the vendoring command inside Docker or Podman with a matching `--platform`.

```sh
cd "$HOME/dev/jayotee"
./bin/jayotee vendor \
  --repo "$HOME/dev/my_app" \
  --target linux-x64 \
  --container auto
```

`auto` prefers Docker and falls back to Podman. Linux x64 uses `linux/amd64`; Linux arm64 uses `linux/arm64`.

The container installs the source-build dependencies in `debian:bookworm-slim`, builds the Linux distribution with `make dist-host`, verifies that distribution inside the target container, and only then publishes it to the host app repository.

The release build uses the same current LLVM pointer mode as an ordinary JAyoTee build. Vendoring does not force an older LLVM compatibility mode into `jayotee-selfc`; the release compiler, semantic HIR emitter, ABI MIR lowering, and target verification all use one tested LLVM contract.

This is good for producing a runnable vendored Linux binary. It is not a trustworthy performance benchmark environment.

Verify from the app repo:

```sh
cd "$HOME/dev/my_app"
ls vendor/jayotee/linux-x64/bin
file vendor/jayotee/linux-x64/bin/jayotee
find vendor/jayotee/linux-x64/stdlib -maxdepth 1 -type f | sort | tail

git status --short
git add vendor/jayotee
git commit -m "Revendor JAyoTee linux-x64"
./bin/update_llm
```

The `file` output should say `ELF 64-bit ... x86-64` for `linux-x64`.

## Stdlib API

```jayotee
import 'stdlib:Vendor'

Vendor.usage()
Vendor.host_target()
Vendor.host_target_from('Darwin', 'arm64')
Vendor.platform_for_target('linux-x64')
Vendor.plan(['--repo', '../app'])
Vendor.run(['--repo', '../app'])
```

`Vendor.plan(args)` is pure apart from host detection. It returns a Result object containing the target, source dist, destination, copy mode, and container settings.

`Vendor.run(args)` performs the build/copy/verification workflow and returns a Result object with printable messages.

## Verification

After copying, vendoring writes a tiny program that imports `stdlib:Json` and runs it with `JYT_STDLIB_PATH` pointing at the vendored stdlib. This catches broken launcher, stdlib, or import-path layouts before the command reports success.

## Should vendoring copy docs?

Yes by default. A full vendored dist includes `docs/`, examples, specs, runtime files, tools, stdlib, and binaries. That is the best default for app repos that will be edited by humans and LLMs because the vendored tree is self-explaining.

Use `--minimal` only when you intentionally want the smallest runnable footprint:

```sh
./bin/jayotee vendor --repo ../app --minimal
```

Minimal mode copies only `bin/`, `stdlib/`, `Version.jyt`, and `README.md`.

## macOS Gatekeeper and local trust

`Known Developer` is an Apple distribution property. To get that label for people outside your machine, sign with an Apple Developer ID certificate and notarize the distributed artifact with Apple. Local vendoring cannot fake Developer ID or notarization.

For app repos on your own Mac, `jayotee vendor` can still make the vendored Darwin binaries easier to run:

```sh
./bin/jayotee vendor \
  --repo "$HOME/dev/my_app" \
  --target darwin-arm64 \
  --macos-trust local
```

`--macos-trust local` removes the `com.apple.quarantine` attribute from the vendored tree and ad-hoc signs the vendored JAyoTee command-line binaries with:

```sh
codesign --force --sign - PATH
```

For real Developer ID signing, pass the certificate identity explicitly:

```sh
./bin/jayotee vendor \
  --repo "$HOME/dev/my_app" \
  --target darwin-arm64 \
  --macos-sign-identity "Developer ID Application: Your Name (TEAMID)"
```

That signs the vendored binaries with the provided identity. Full public distribution should still add notarization and stapling in a release packaging workflow.

Use `--no-macos-trust` when you want the vendored bits copied exactly without local quarantine or signing changes.

## macOS local trust without Developer ID

Apple's public "Known Developer" path requires a Developer ID certificate and notarization. For local app repos, use local trust instead:

```sh
./bin/jayotee vendor \
  --repo "$HOME/dev/my_app" \
  --target darwin-arm64 \
  --macos-trust local
```

`--macos-trust local` removes `com.apple.quarantine` from the vendored Darwin tree and ad-hoc signs command-line binaries with `codesign --sign -`. This identifies the binaries as locally signed for that machine, but it does not make them appear as an Apple "Known Developer" to other Macs.

If you later create or install a local/private signing certificate in Keychain, pass its exact identity with `--macos-sign-identity`. If you later join the Apple Developer Program and obtains a Developer ID certificate, pass that same option with the Developer ID identity and notarize the distributed artifact before sharing it publicly.
