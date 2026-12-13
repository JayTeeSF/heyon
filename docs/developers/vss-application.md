# VSS encrypted vault application

VSS is maintained as an independent JAyoTee application repository, not as a language subsystem or an `applications/`/`ecosystem/` directory inside JAyoTee.

## Repository directory

The canonical working tree is:

```text
$HOME/dev/vss
```

Received VSS archives belong in `$HOME/Downloads`; repositories and extracted working trees belong in `$HOME/dev`; generated VSS release ZIPs belong on `$HOME/Desktop`.

## Install a packaged version

Each archive is created from one exact Git tag:

```sh
cd "$HOME/dev"
unzip "$HOME/Downloads/vss-v0.6.0.zip"
mv vss-v0.6.0 vss
cd "$HOME/dev/vss"
HEY_ROOT="$HOME/dev/hey-lang" ./bin/verify
```

The full-history Git bundle can instead recreate every release commit and tag:

```sh
cd "$HOME/dev"
git clone "$HOME/Downloads/vss-history-through-v0.6.0.bundle" vss
cd vss
git tag --list
```

## Security boundary

The phone or desktop client derives the vault key and encrypts each field with AES-256-GCM. Immutable vault, item, field, and revision identity is authenticated as associated data. The server stores revision metadata plus nonce, ciphertext, and tag. The server never receives the vault key or plaintext.

Because clocks, revision IDs, ancestry, and tombstone state remain visible, the server can perform deterministic `stdlib:Sync` selection while retaining concurrent ciphertext alternatives. Only a client can decrypt the selected revision or ask a person to resolve a conflict.

## Versioned application milestones

- `v0.1.0`: encrypted local vault core, client-side scrypt/AES-GCM envelopes, append-only ciphertext storage, CLI, docs, and verification.
- `v0.2.0`: blind ciphertext-only HTTP synchronization service, protocol routes, deterministic metadata merge, conflict preservation, and server contracts.
- `v0.3.0`: installable offline-capable PWA shell, landing page, service worker, phone guidance, ciphertext-only health receipt, and an explicit HTTPS reverse-proxy boundary.
- `v0.4.0`: direct JAyoTee-to-iOS Mach-O application object and a native UIKit process calling exported JAyoTee functions.
- `v0.5.0`: native UIKit navigation, vault/item lists, forms, secure text fields, and conflict-review screens driven by the JAyoTee manifest.
- `v0.6.0`: JAyoTee-directed opaque device-only Keychain, complete-protection storage, HTTPS blind-sync health, and Apple privacy-manifest capabilities.

Each version is a real commit and annotated tag in the VSS repository and is packaged from that exact tag rather than copied from the current working tree.

## Use the local encrypted vault

```sh
cd "$HOME/dev/vss"
export HEY_ROOT="$HOME/dev/hey-lang"

./bin/vss demo
./bin/vss vault init "$HOME/.vss" personal
./bin/vss vault put   "$HOME/.vss" personal login-1 username alice@example.com   'correct horse battery staple' phone
./bin/vss vault get   "$HOME/.vss" personal login-1 username   'correct horse battery staple'
```

## Run the blind server and status page

For local loopback development:

```sh
cd "$HOME/dev/vss"
HEY_ROOT="$HOME/dev/hey-lang" ./bin/vss serve   --host 127.0.0.1   --port 7443   --data "$HOME/.vss-server"   --public-origin http://127.0.0.1:7443
```

Open `http://127.0.0.1:7443` for the compatibility status page. Public server deployment requires `--public-origin https://...` and maintained TLS termination in front of the local JAyoTee listener. The status page is not the mobile application architecture.

## Build the native iOS client

```sh
cd "$HOME/dev/vss"
export HEY_ROOT="$HOME/dev/hey-lang"

./bin/vss ios plan
./bin/vss ios launch
```

`ios plan` is portable and proves direct LLVM/Mach-O generation. `ios launch`
requires a Mac with Xcode and produces the target-host simulator receipt.
The generated app uses UIKit and calls native JAyoTee functions directly.

## Verify and package

```sh
cd "$HOME/dev/vss"
HEY_ROOT="$HOME/dev/hey-lang" ./bin/verify
./bin/package v0.1.0 "$HOME/Desktop/vss-v0.1.0.zip"
./bin/package v0.2.0 "$HOME/Desktop/vss-v0.2.0.zip"
./bin/package v0.3.0 "$HOME/Desktop/vss-v0.3.0.zip"
./bin/package v0.4.0 "$HOME/Desktop/vss-v0.4.0.zip"
./bin/package v0.5.0 "$HOME/Desktop/vss-v0.5.0.zip"
./bin/package v0.6.0 "$HOME/Desktop/vss-v0.6.0.zip"
```

The PWA remains only a browser compatibility/status surface. The maintained mobile path is native UIKit. Full iOS VSS envelope encryption/decryption and ciphertext revision synchronization remain the next application receipts.
