# Post-Quantum Release & Registry Signing (ML-DSA-65 + SLH-DSA)

A SHA-256 checksum only tells you a download arrived without corruption. If an attacker replaces **both** the tarball and `SHA256SUMS` on a mirror, SHA-256 passes happily.

Heyon signs release checksums, release manifests, and package registry indexes with **ML-DSA-65 (FIPS 204)** — a NIST-standardized post-quantum digital signature — and verifies them against a **pinned trust root** before extracting a single file. Optionally, an **offline SLH-DSA-SHA2-128s (FIPS 205)** hash-based root key can rotate online signing keys and revoke old ones without shipping a new trust root.

## What Gets Signed

Every Heyon release or registry publish produces versioned, expiry-stamped envelopes in the `heyon-sig-v1` schema:

| Artifact | Signature File | Subject Identity | Role Required |
| --- | --- | --- | --- |
| `registry-v1.json` | `registry-v1.sig.json` | `registry-v1` | `registry` |
| `SHA256SUMS` | `SHA256SUMS.sig` | `heyon-sha256sums` | `release` |
| `SHA256SUMS` (release attestation) | `heyon-<VER>.release.sig.json` | `heyon-release` | `release` |

### Canonical Envelope (`heyon-sig-v1`)

```json
{
  "schema": "heyon-sig-v1",
  "algorithm": "ML-DSA-65",
  "subject": "heyon-sha256sums",
  "key_id": "heyon-release-key-1",
  "target_file": "SHA256SUMS",
  "payload_sha256": "<64-char lowercase hex SHA-256>",
  "monotonic_version": 1,
  "issued_at": "2026-12-15T00:00:00Z",
  "expires_at": "2027-01-14T00:00:00Z",
  "release_version": "0.1.7",
  "signature_b64": "<base64 raw ML-DSA-65 signature>"
}
```

The ML-DSA-65 signature is computed over an unambiguous, domain-separated, LF-delimited canonical message:

```text
HEYON-PQ-SIG-V1\n
<subject>\n
<key_id>\n
<target_file>\n
<payload_sha256>\n
<monotonic_version>\n
<issued_at>\n
<expires_at>\n
<release_version>\n
```

Because every metadata field is inside the signed bytes, an attacker cannot extend `expires_at`, bump `monotonic_version`, or replay a `SHA256SUMS.sig` as a `registry-v1.sig.json`.

## Pinned Trust Root & Offline SLH-DSA Key Rotation

Verifiers never trust a public key shipped next to the download. Instead, they verify against a pinned **`heyon-trust-root-v1`** file (containing **public keys only — never private keys**):

```json
{
  "schema": "heyon-trust-root-v1",
  "key_id": "heyon-release-key-1",
  "algorithm": "ML-DSA-65",
  "public_key_pem": "-----BEGIN PUBLIC KEY-----\n...\n-----END PUBLIC KEY-----\n",
  "roles": ["registry", "release"],
  "not_before": "2026-12-15T00:00:00Z",
  "not_after": "2027-12-15T00:00:00Z",
  "revoked_key_ids": [],
  "root_key_id": "heyon-offline-root-1",
  "root_algorithm": "SLH-DSA-SHA2-128s",
  "root_public_key_pem": "-----BEGIN PUBLIC KEY-----\n...\n-----END PUBLIC KEY-----\n"
}
```

### Rotating an Online Signing Key Without Breaking Clients

If you need to retire `heyon-release-key-1` and move to `heyon-release-key-2`:

1. Keep `root.key.pem` (SLH-DSA-SHA2-128s) offline.
2. Generate a fresh ML-DSA-65 signing keypair (`heyon-release-key-2`).
3. Sign a `key-rotation.sig.json` delegation certificate with the offline SLH-DSA root, optionally listing `--revoke-key-id heyon-release-key-1`.
4. Pass `--rotation key-rotation.sig.json` when verifying. The verifier checks the SLH-DSA signature against the pinned `root_public_key_pem`, enforces the rotation expiry window, accepts `heyon-release-key-2`, and **immediately refuses** anything signed by revoked `heyon-release-key-1`.

## The 5 Fail-Closed Refusal Classes

Every verifier (`heyon-pq-sign`, `install.sh`, and `install.ps1`) fails closed — it never silently skips verification or falls back to unsigned SHA-256 when a trust root is configured.

1. **Tamper Refusal** — Changing even a single byte of `registry-v1.json`, `SHA256SUMS`, or the signature envelope breaks either `payload_sha256` or the ML-DSA-65 signature check and aborts immediately.
2. **Wrong-Identity Refusal** — Replaying a `heyon-sha256sums` signature as `registry-v1`, mismatches in `target_file` or `release_version`, keys missing the required role (`registry` vs `release`), algorithm substitution (non-ML-DSA-65 key), or signatures from an untrusted/revoked `key_id` are all refused.
3. **Expiry Refusal** — Every envelope and rotation certificate carries UTC timestamps (`issued_at` < `expires_at`). If the current UTC time (`now`, or `--now` / `HEYON_PQ_NOW` in tests) is past `expires_at`, verification fails closed so attackers cannot freeze clients on stale metadata forever.
4. **Rollback Refusal** — Each envelope carries a strictly positive integer `monotonic_version`. When `--state-file` is provided, any valid signature with a `monotonic_version` lower than the recorded high-water mark for that subject is refused. A higher version passes and atomically advances the high-water mark.
5. **Unsigned-Downgrade Refusal** — Missing or empty `.sig` / `.sig.json` files are refused outright. In `install.sh` / `install.ps1`, whenever `--trust-root` (or `HEYON_TRUST_ROOT`) or `HEYON_REQUIRE_PQ_SIG=1` is set, `--allow-unsigned` is forbidden and a missing `SHA256SUMS.sig` aborts before extraction.

## Everyday Commands

> **Prerequisite:** OpenSSL **3.5.0+** (e.g., Homebrew `openssl@3` 3.6.4 on macOS). The tools automatically prefer `$HEY_OPENSSL_BIN`, `/opt/homebrew/opt/openssl@3/bin/openssl`, and `/usr/local/opt/openssl@3/bin/openssl` over older system/conda OpenSSL binaries.

### 1. Generate Signing Keys & Trust Root (with Offline SLH-DSA Root)

```sh
./bin/subcmds/heyon-pq-sign keygen \
  --out-dir ./pq-keys \
  --key-id heyon-release-2026-01 \
  --with-slh-dsa-root
```

Keep `signing.key.pem` and `root.key.pem` secret (mode `0600`, never committed to git). Distribute only `trust-root.json`.

### 2. Sign & Verify the Package Registry

```sh
./bin/subcmds/heyon-pq-sign sign-registry \
  --registry registry-v1.json \
  --key ./pq-keys/signing.key.pem \
  --key-id heyon-release-2026-01 \
  --version 1 \
  --expires-days 30 \
  --out registry-v1.sig.json

./bin/subcmds/heyon-pq-sign verify-registry \
  --registry registry-v1.json \
  --sig registry-v1.sig.json \
  --trust-root ./pq-keys/trust-root.json \
  --state-file ~/.heyon/pq-state.json
```

### 3. Sign & Verify a Release (`SHA256SUMS.sig` + `*.release.sig.json`)

```sh
./bin/subcmds/heyon-pq-sign sign-release \
  --sums ./release/SHA256SUMS \
  --release-version 0.1.7 \
  --key ./pq-keys/signing.key.pem \
  --key-id heyon-release-2026-01 \
  --version 1 \
  --expires-days 90 \
  --out-dir ./release

./bin/subcmds/heyon-pq-sign verify-release \
  --sums ./release/SHA256SUMS \
  --sums-sig ./release/SHA256SUMS.sig \
  --release-sig ./release/heyon-0.1.7.release.sig.json \
  --release-version 0.1.7 \
  --trust-root ./pq-keys/trust-root.json \
  --state-file ~/.heyon/pq-state.json
```

### 4. Rotate Signing Key with the Offline SLH-DSA Root

```sh
./bin/subcmds/heyon-pq-sign rotate-key \
  --root-key ./pq-keys/root.key.pem \
  --new-pub ./pq-keys-v2/signing.pub.pem \
  --new-key-id heyon-release-2026-02 \
  --revoke-key-id heyon-release-2026-01 \
  --expires-days 180 \
  --out ./key-rotation.sig.json
```

### 5. Install SDK with Pinned Trust Root Enforcement

**macOS / Linux (`tools/install/install.sh`):**

```sh
sh tools/install/install.sh \
  --from-dir ./release \
  --prefix ~/.heyon \
  --trust-root ./pq-keys/trust-root.json
```

**Windows PowerShell (`tools/install/install.ps1`):**

```powershell
.\tools\install\install.ps1 `
  -FromDir .\release `
  -Prefix "$env:LOCALAPPDATA\Heyon" `
  -TrustRoot .\pq-keys\trust-root.json
```

Setting `HEYON_REQUIRE_PQ_SIG=1` (with `HEYON_TRUST_ROOT=/path/to/trust-root.json`) enforces ML-DSA-65 verification globally and refuses any unsigned downgrade.
