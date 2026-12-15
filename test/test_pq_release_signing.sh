#!/bin/sh
# End-to-end post-quantum ML-DSA-65 + SLH-DSA-SHA2-128s signing, rotation, installer, and refusal test suite.
set -eu

SCRIPT_DIR="$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)"
ROOT="$(CDPATH= cd -- "$SCRIPT_DIR/.." && pwd)"
PQ_TOOL="$ROOT/bin/subcmds/heyon-pq-sign"
INSTALL_SH="$ROOT/tools/install/install.sh"

# Locate an existing Heyon binary if not already provided via HEYON_BIN.
if [ -z "${HEYON_BIN:-}" ]; then
  for cand in "$ROOT/bin/heyon" "$(command -v heyon 2>/dev/null || true)" "${HOME:-}/.heyon/bin/heyon" /Users/jthomas/dev/heyon/bin/heyon; do
    if [ -n "$cand" ] && [ -x "$cand" ]; then
      HEYON_BIN="$cand"
      break
    fi
  done
fi
[ -n "${HEYON_BIN:-}" ] && [ -x "$HEYON_BIN" ] || { echo "FAIL: HEYON_BIN not found" >&2; exit 1; }
export HEYON_BIN

TMP="$(mktemp -d "${TMPDIR:-/tmp}/heyon-pq-test.XXXXXX")"
trap 'rm -rf "$TMP"' EXIT HUP INT TERM

PASS_COUNT=0
FAIL_COUNT=0

pass() {
  PASS_COUNT=$((PASS_COUNT + 1))
  printf '  [PASS] %s\n' "$1"
}

fail() {
  FAIL_COUNT=$((FAIL_COUNT + 1))
  printf '  [FAIL] %s\n' "$1" >&2
  exit 1
}

expect_ok() {
  label=$1
  shift
  out_file="$TMP/cmd.out"
  if "$@" >"$out_file" 2>&1; then
    pass "$label"
  else
    cat "$out_file" >&2
    fail "$label (expected exit 0)"
  fi
}

expect_refuse() {
  label=$1
  pattern=$2
  shift 2
  out_file="$TMP/cmd.out"
  if "$@" >"$out_file" 2>&1; then
    cat "$out_file" >&2
    fail "$label (unexpectedly succeeded)"
  fi
  if [ -n "$pattern" ]; then
    if grep -E -- "$pattern" "$out_file" >/dev/null 2>&1; then
      pass "$label"
    else
      cat "$out_file" >&2
      fail "$label (refused, but output lacked expected pattern: $pattern)"
    fi
  else
    pass "$label"
  fi
}

sha256_of() {
  if command -v sha256sum >/dev/null 2>&1; then
    sha256sum "$1" | awk '{print tolower($1)}'
  else
    shasum -a 256 "$1" | awk '{print tolower($1)}'
  fi
}

detect_host_target() {
  os=$(uname -s)
  arch=$(uname -m)
  case "$os:$arch" in
    Darwin:arm64|Darwin:aarch64) echo "darwin-arm64" ;;
    Darwin:x86_64|Darwin:amd64)  echo "darwin-x64" ;;
    Linux:x86_64|Linux:amd64)    echo "linux-x64" ;;
    Linux:arm64|Linux:aarch64)   echo "linux-arm64" ;;
    *) fail "unsupported test host target: $os:$arch" ;;
  esac
}

NOW_T0="2026-12-15T12:00:00Z"
NOW_VALID="2026-12-20T12:00:00Z"
NOW_EXPIRED="2027-06-01T00:00:00Z"

printf '=== Wave 972 PQ Release & Registry Signing Test Suite ===\n'

# ------------------------------------------------------------------------------
# 1. Keygen (ML-DSA-65 + offline SLH-DSA-SHA2-128s root) + Registry Sign & Verify
# ------------------------------------------------------------------------------
KEYS_V1="$TMP/keys-v1"
KEYS_V2="$TMP/keys-v2"
KEYS_ROGUE="$TMP/keys-rogue"

expect_ok "1a. keygen ML-DSA-65 + offline SLH-DSA-SHA2-128s root" \
  "$PQ_TOOL" keygen --out-dir "$KEYS_V1" --key-id "heyon-release-2026-01" --root-key-id "heyon-root-2026" --with-slh-dsa-root --valid-days 365 --now "$NOW_T0"

if grep -F "PRIVATE KEY" "$KEYS_V1/trust-root.json" >/dev/null 2>&1; then
  fail "1b. trust-root.json leaked private key material"
else
  pass "1b. trust-root.json contains public keys only (zero private keys)"
fi

REG_DIR="$TMP/registry"
mkdir -p "$REG_DIR"
cat > "$REG_DIR/registry-v1.json" <<'EOF'
{"registry_version":1,"packages":{"demo":{"0.1.0":{"sha256":"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"}}}}
EOF

expect_ok "1c. sign-registry (v1)" \
  "$PQ_TOOL" sign-registry \
    --registry "$REG_DIR/registry-v1.json" \
    --key "$KEYS_V1/signing.key.pem" \
    --key-id "heyon-release-2026-01" \
    --version 1 \
    --expires-days 30 \
    --now "$NOW_T0" \
    --out "$REG_DIR/registry-v1.sig.json"

expect_ok "1d. verify-registry valid ML-DSA-65 signature" \
  "$PQ_TOOL" verify-registry \
    --registry "$REG_DIR/registry-v1.json" \
    --sig "$REG_DIR/registry-v1.sig.json" \
    --trust-root "$KEYS_V1/trust-root.json" \
    --now "$NOW_VALID"

# ------------------------------------------------------------------------------
# 2. Release Signing & Verification (SHA256SUMS.sig + heyon-0.1.7.release.sig.json)
# ------------------------------------------------------------------------------
HOST_TARGET="$(detect_host_target)"
REL_VER="0.1.7"
REL_DIR="$TMP/release"
mkdir -p "$REL_DIR"

MOCK_ROOT="$TMP/mock-sdk/heyon-${REL_VER}-${HOST_TARGET}"
mkdir -p "$MOCK_ROOT/bin"
cat > "$MOCK_ROOT/bin/heyon" <<'EOF'
#!/bin/sh
if [ "${1:-}" = "doctor" ]; then
  echo "heyon doctor: ok"
  exit 0
fi
echo "heyon 0.1.7"
EOF
chmod +x "$MOCK_ROOT/bin/heyon"

ARCHIVE_NAME="heyon-${REL_VER}-${HOST_TARGET}.tar.gz"
tar -czf "$REL_DIR/$ARCHIVE_NAME" -C "$TMP/mock-sdk" "heyon-${REL_VER}-${HOST_TARGET}"
ARCHIVE_SHA="$(sha256_of "$REL_DIR/$ARCHIVE_NAME")"
printf '%s  %s\n' "$ARCHIVE_SHA" "$ARCHIVE_NAME" > "$REL_DIR/SHA256SUMS"

expect_ok "2a. sign-release produces SHA256SUMS.sig and heyon-0.1.7.release.sig.json" \
  "$PQ_TOOL" sign-release \
    --sums "$REL_DIR/SHA256SUMS" \
    --release-version "$REL_VER" \
    --key "$KEYS_V1/signing.key.pem" \
    --key-id "heyon-release-2026-01" \
    --version 1 \
    --expires-days 30 \
    --now "$NOW_T0" \
    --out-dir "$REL_DIR"

expect_ok "2b. verify-release valid ML-DSA-65 release pair" \
  "$PQ_TOOL" verify-release \
    --sums "$REL_DIR/SHA256SUMS" \
    --sums-sig "$REL_DIR/SHA256SUMS.sig" \
    --release-sig "$REL_DIR/heyon-${REL_VER}.release.sig.json" \
    --release-version "$REL_VER" \
    --trust-root "$KEYS_V1/trust-root.json" \
    --now "$NOW_VALID"

# ------------------------------------------------------------------------------
# 3. Offline SLH-DSA-SHA2-128s Root Rotation + Revoked Old Key Refusal
# ------------------------------------------------------------------------------
expect_ok "3a. keygen rotated ML-DSA-65 signing key (v2)" \
  "$PQ_TOOL" keygen --out-dir "$KEYS_V2" --key-id "heyon-release-2026-02" --valid-days 365 --now "$NOW_T0"

ROT_FILE="$TMP/key-rotation.sig.json"
expect_ok "3b. rotate-key signed by offline SLH-DSA-SHA2-128s root (revoking old key)" \
  "$PQ_TOOL" rotate-key \
    --root-key "$KEYS_V1/root.key.pem" \
    --root-key-id "heyon-root-2026" \
    --new-pub "$KEYS_V2/signing.pub.pem" \
    --new-key-id "heyon-release-2026-02" \
    --revoke-key-id "heyon-release-2026-01" \
    --expires-days 180 \
    --now "$NOW_T0" \
    --out "$ROT_FILE"

expect_ok "3c. sign-registry with rotated ML-DSA-65 key v2" \
  "$PQ_TOOL" sign-registry \
    --registry "$REG_DIR/registry-v1.json" \
    --key "$KEYS_V2/signing.key.pem" \
    --key-id "heyon-release-2026-02" \
    --version 2 \
    --expires-days 30 \
    --now "$NOW_T0" \
    --out "$REG_DIR/registry-v1-rot.sig.json"

expect_ok "3d. verify-registry passes with rotated key + SLH-DSA delegation" \
  "$PQ_TOOL" verify-registry \
    --registry "$REG_DIR/registry-v1.json" \
    --sig "$REG_DIR/registry-v1-rot.sig.json" \
    --trust-root "$KEYS_V1/trust-root.json" \
    --rotation "$ROT_FILE" \
    --now "$NOW_VALID"

expect_refuse "3e. verify-registry REFUSES revoked old key_id under rotation" \
  "pq_key_revoked" \
  "$PQ_TOOL" verify-registry \
    --registry "$REG_DIR/registry-v1.json" \
    --sig "$REG_DIR/registry-v1.sig.json" \
    --trust-root "$KEYS_V1/trust-root.json" \
    --rotation "$ROT_FILE" \
    --now "$NOW_VALID"

ROT_TAMPERED="$TMP/key-rotation-tampered.sig.json"
sed 's/heyon-release-2026-02/heyon-release-2026-99/' "$ROT_FILE" > "$ROT_TAMPERED"
expect_refuse "3f. verify-registry REFUSES tampered SLH-DSA rotation cert" \
  "pq_rotation_sig_invalid" \
  "$PQ_TOOL" verify-registry \
    --registry "$REG_DIR/registry-v1.json" \
    --sig "$REG_DIR/registry-v1-rot.sig.json" \
    --trust-root "$KEYS_V1/trust-root.json" \
    --rotation "$ROT_TAMPERED" \
    --now "$NOW_VALID"

# ------------------------------------------------------------------------------
# 4. Tamper Refusal (registry payload, SHA256SUMS payload, signature bytes, metadata)
# ------------------------------------------------------------------------------
cp "$REG_DIR/registry-v1.json" "$TMP/registry-tampered.json"
printf ' ' >> "$TMP/registry-tampered.json"
expect_refuse "4a. tamper refusal: modified registry-v1.json" \
  "pq_tamper_detected|pq_wrong_identity" \
  "$PQ_TOOL" verify-registry \
    --registry "$TMP/registry-tampered.json" \
    --sig "$REG_DIR/registry-v1.sig.json" \
    --trust-root "$KEYS_V1/trust-root.json" \
    --now "$NOW_VALID"

# Keep exact target filename for payload_sha256 tamper check
TAMPER_REG_DIR="$TMP/tamper-reg"
mkdir -p "$TAMPER_REG_DIR"
cp "$REG_DIR/registry-v1.json" "$TAMPER_REG_DIR/registry-v1.json"
printf ' ' >> "$TAMPER_REG_DIR/registry-v1.json"
expect_refuse "4b. tamper refusal: modified registry-v1.json (exact filename)" \
  "pq_tamper_detected" \
  "$PQ_TOOL" verify-registry \
    --registry "$TAMPER_REG_DIR/registry-v1.json" \
    --sig "$REG_DIR/registry-v1.sig.json" \
    --trust-root "$KEYS_V1/trust-root.json" \
    --now "$NOW_VALID"

TAMPER_SUMS_DIR="$TMP/tamper-sums"
mkdir -p "$TAMPER_SUMS_DIR"
cp "$REL_DIR/SHA256SUMS" "$TAMPER_SUMS_DIR/SHA256SUMS"
printf '\n' >> "$TAMPER_SUMS_DIR/SHA256SUMS"
expect_refuse "4c. tamper refusal: modified SHA256SUMS" \
  "pq_tamper_detected" \
  "$PQ_TOOL" verify-release \
    --sums "$TAMPER_SUMS_DIR/SHA256SUMS" \
    --sums-sig "$REL_DIR/SHA256SUMS.sig" \
    --release-sig "$REL_DIR/heyon-${REL_VER}.release.sig.json" \
    --release-version "$REL_VER" \
    --trust-root "$KEYS_V1/trust-root.json" \
    --now "$NOW_VALID"

TAMPER_SIG="$TMP/registry-tampered.sig.json"
awk '
  /"signature_b64":/ {
    sub(/"signature_b64": "..../, "\"signature_b64\": \"AAAA")
  }
  { print }
' "$REG_DIR/registry-v1.sig.json" > "$TAMPER_SIG"
expect_refuse "4d. tamper refusal: corrupted ML-DSA-65 signature bytes" \
  "pq_sig_invalid|pq_sig_malformed" \
  "$PQ_TOOL" verify-registry \
    --registry "$REG_DIR/registry-v1.json" \
    --sig "$TAMPER_SIG" \
    --trust-root "$KEYS_V1/trust-root.json" \
    --now "$NOW_VALID"

TAMPER_META="$TMP/registry-tampered-exp.sig.json"
sed 's/"expires_at": "[^"]*"/"expires_at": "2029-01-01T00:00:00Z"/' "$REG_DIR/registry-v1.sig.json" > "$TAMPER_META"
expect_refuse "4e. tamper refusal: modified expires_at inside envelope" \
  "pq_sig_invalid" \
  "$PQ_TOOL" verify-registry \
    --registry "$REG_DIR/registry-v1.json" \
    --sig "$TAMPER_META" \
    --trust-root "$KEYS_V1/trust-root.json" \
    --now "$NOW_VALID"

# ------------------------------------------------------------------------------
# 5. Wrong-Identity Refusal (subject replay, wrong release_version, untrusted key)
# ------------------------------------------------------------------------------
expect_refuse "5a. wrong-identity refusal: replay SHA256SUMS.sig as registry-v1" \
  "pq_wrong_identity" \
  "$PQ_TOOL" verify-registry \
    --registry "$REG_DIR/registry-v1.json" \
    --sig "$REL_DIR/SHA256SUMS.sig" \
    --trust-root "$KEYS_V1/trust-root.json" \
    --now "$NOW_VALID"

expect_refuse "5b. wrong-identity refusal: release_version mismatch" \
  "pq_wrong_identity" \
  "$PQ_TOOL" verify-release \
    --sums "$REL_DIR/SHA256SUMS" \
    --sums-sig "$REL_DIR/SHA256SUMS.sig" \
    --release-sig "$REL_DIR/heyon-${REL_VER}.release.sig.json" \
    --release-version "0.1.8" \
    --trust-root "$KEYS_V1/trust-root.json" \
    --now "$NOW_VALID"

expect_ok "5c. keygen rogue ML-DSA-65 keypair" \
  "$PQ_TOOL" keygen --out-dir "$KEYS_ROGUE" --key-id "rogue-attacker-key" --now "$NOW_T0"

expect_ok "5d. sign-registry with untrusted rogue key" \
  "$PQ_TOOL" sign-registry \
    --registry "$REG_DIR/registry-v1.json" \
    --key "$KEYS_ROGUE/signing.key.pem" \
    --key-id "rogue-attacker-key" \
    --version 1 \
    --expires-days 30 \
    --now "$NOW_T0" \
    --out "$TMP/rogue-registry.sig.json"

expect_refuse "5e. wrong-identity refusal: untrusted key_id" \
  "pq_untrusted_key_id" \
  "$PQ_TOOL" verify-registry \
    --registry "$REG_DIR/registry-v1.json" \
    --sig "$TMP/rogue-registry.sig.json" \
    --trust-root "$KEYS_V1/trust-root.json" \
    --now "$NOW_VALID"

# ------------------------------------------------------------------------------
# 6. Expiry Refusal
# ------------------------------------------------------------------------------
expect_refuse "6a. expiry refusal: verify-registry past expires_at" \
  "pq_sig_expired" \
  "$PQ_TOOL" verify-registry \
    --registry "$REG_DIR/registry-v1.json" \
    --sig "$REG_DIR/registry-v1.sig.json" \
    --trust-root "$KEYS_V1/trust-root.json" \
    --now "$NOW_EXPIRED"

expect_refuse "6b. expiry refusal: verify-release past expires_at" \
  "pq_sig_expired" \
  "$PQ_TOOL" verify-release \
    --sums "$REL_DIR/SHA256SUMS" \
    --sums-sig "$REL_DIR/SHA256SUMS.sig" \
    --release-sig "$REL_DIR/heyon-${REL_VER}.release.sig.json" \
    --release-version "$REL_VER" \
    --trust-root "$KEYS_V1/trust-root.json" \
    --now "$NOW_EXPIRED"

# ------------------------------------------------------------------------------
# 7. Anti-Rollback Refusal
# ------------------------------------------------------------------------------
STATE_FILE="$TMP/pq-state.json"

expect_ok "7a. sign-registry monotonic_version=2" \
  "$PQ_TOOL" sign-registry \
    --registry "$REG_DIR/registry-v1.json" \
    --key "$KEYS_V1/signing.key.pem" \
    --key-id "heyon-release-2026-01" \
    --version 2 \
    --expires-days 30 \
    --now "$NOW_T0" \
    --out "$REG_DIR/registry-v2.sig.json"

expect_ok "7b. sign-registry monotonic_version=3" \
  "$PQ_TOOL" sign-registry \
    --registry "$REG_DIR/registry-v1.json" \
    --key "$KEYS_V1/signing.key.pem" \
    --key-id "heyon-release-2026-01" \
    --version 3 \
    --expires-days 30 \
    --now "$NOW_T0" \
    --out "$REG_DIR/registry-v3.sig.json"

expect_ok "7c. verify-registry v2 initializes high_water=2" \
  "$PQ_TOOL" verify-registry \
    --registry "$REG_DIR/registry-v1.json" \
    --sig "$REG_DIR/registry-v2.sig.json" \
    --trust-root "$KEYS_V1/trust-root.json" \
    --state-file "$STATE_FILE" \
    --now "$NOW_VALID"

expect_refuse "7d. rollback refusal: v1 < high_water(2)" \
  "pq_rollback_detected" \
  "$PQ_TOOL" verify-registry \
    --registry "$REG_DIR/registry-v1.json" \
    --sig "$REG_DIR/registry-v1.sig.json" \
    --trust-root "$KEYS_V1/trust-root.json" \
    --state-file "$STATE_FILE" \
    --now "$NOW_VALID"

expect_ok "7e. verify-registry v3 advances high_water=3" \
  "$PQ_TOOL" verify-registry \
    --registry "$REG_DIR/registry-v1.json" \
    --sig "$REG_DIR/registry-v3.sig.json" \
    --trust-root "$KEYS_V1/trust-root.json" \
    --state-file "$STATE_FILE" \
    --now "$NOW_VALID"

expect_refuse "7f. rollback refusal: v2 < high_water(3)" \
  "pq_rollback_detected" \
  "$PQ_TOOL" verify-registry \
    --registry "$REG_DIR/registry-v1.json" \
    --sig "$REG_DIR/registry-v2.sig.json" \
    --trust-root "$KEYS_V1/trust-root.json" \
    --state-file "$STATE_FILE" \
    --now "$NOW_VALID"

# ------------------------------------------------------------------------------
# 8. Unsigned-Downgrade Refusal + Live install.sh --from-dir End-to-End
# ------------------------------------------------------------------------------
expect_refuse "8a. unsigned-downgrade refusal: missing registry-v1.sig.json" \
  "pq_unsigned_downgrade" \
  "$PQ_TOOL" verify-registry \
    --registry "$REG_DIR/registry-v1.json" \
    --sig "$TMP/does-not-exist.sig.json" \
    --trust-root "$KEYS_V1/trust-root.json" \
    --now "$NOW_VALID"

: > "$TMP/empty.sig.json"
expect_refuse "8b. unsigned-downgrade refusal: empty registry-v1.sig.json" \
  "pq_unsigned_downgrade" \
  "$PQ_TOOL" verify-registry \
    --registry "$REG_DIR/registry-v1.json" \
    --sig "$TMP/empty.sig.json" \
    --trust-root "$KEYS_V1/trust-root.json" \
    --now "$NOW_VALID"

expect_refuse "8c. unsigned-downgrade refusal: missing SHA256SUMS.sig in verify-release" \
  "pq_unsigned_downgrade" \
  "$PQ_TOOL" verify-release \
    --sums "$REL_DIR/SHA256SUMS" \
    --sums-sig "$TMP/missing-SHA256SUMS.sig" \
    --release-sig "$REL_DIR/heyon-${REL_VER}.release.sig.json" \
    --release-version "$REL_VER" \
    --trust-root "$KEYS_V1/trust-root.json" \
    --now "$NOW_VALID"

# 8d: Live install.sh --from-dir with valid signed SHA256SUMS + SHA256SUMS.sig -> PASS
INSTALL_OK_PREFIX="$TMP/install-ok"
expect_ok "8d. install.sh --from-dir valid ML-DSA-65 signed release PASS" \
  env HEYON_PQ_NOW="$NOW_VALID" \
    sh "$INSTALL_SH" \
      --from-dir "$REL_DIR" \
      --version "$REL_VER" \
      --prefix "$INSTALL_OK_PREFIX" \
      --trust-root "$KEYS_V1/trust-root.json" \
      --no-alias \
      --no-modify-path

[ -x "$INSTALL_OK_PREFIX/bin/heyon" ] || fail "8d. installed bin/heyon missing"

# 8e: Live install.sh --from-dir with SLH-DSA rotated key -> PASS
REL_ROT_DIR="$TMP/release-rot"
mkdir -p "$REL_ROT_DIR"
cp "$REL_DIR/$ARCHIVE_NAME" "$REL_ROT_DIR/$ARCHIVE_NAME"
cp "$REL_DIR/SHA256SUMS" "$REL_ROT_DIR/SHA256SUMS"
expect_ok "8e-prep. sign-release with rotated ML-DSA-65 key v2" \
  "$PQ_TOOL" sign-release \
    --sums "$REL_ROT_DIR/SHA256SUMS" \
    --release-version "$REL_VER" \
    --key "$KEYS_V2/signing.key.pem" \
    --key-id "heyon-release-2026-02" \
    --version 2 \
    --expires-days 30 \
    --now "$NOW_T0" \
    --out-dir "$REL_ROT_DIR"

expect_ok "8e. install.sh --from-dir valid SLH-DSA rotated key PASS" \
  env HEYON_PQ_NOW="$NOW_VALID" \
    sh "$INSTALL_SH" \
      --from-dir "$REL_ROT_DIR" \
      --version "$REL_VER" \
      --prefix "$TMP/install-rot" \
      --trust-root "$KEYS_V1/trust-root.json" \
      --rotation "$ROT_FILE" \
      --no-alias \
      --no-modify-path

# 8f: install.sh tampered SHA256SUMS -> FAIL-CLOSED
REL_TAMPER_SUMS="$TMP/rel-tamper-sums"
mkdir -p "$REL_TAMPER_SUMS"
cp "$REL_DIR/$ARCHIVE_NAME" "$REL_DIR/SHA256SUMS" "$REL_DIR/SHA256SUMS.sig" "$REL_TAMPER_SUMS/"
printf '\n' >> "$REL_TAMPER_SUMS/SHA256SUMS"
expect_refuse "8f. install.sh tampered SHA256SUMS FAIL-CLOSED" \
  "PQ tamper refused" \
  env HEYON_PQ_NOW="$NOW_VALID" \
    sh "$INSTALL_SH" \
      --from-dir "$REL_TAMPER_SUMS" \
      --version "$REL_VER" \
      --prefix "$TMP/install-bad1" \
      --trust-root "$KEYS_V1/trust-root.json" \
      --no-alias \
      --no-modify-path

# 8g: install.sh tampered SHA256SUMS.sig -> FAIL-CLOSED
REL_TAMPER_SIG="$TMP/rel-tamper-sig"
mkdir -p "$REL_TAMPER_SIG"
cp "$REL_DIR/$ARCHIVE_NAME" "$REL_DIR/SHA256SUMS" "$REL_TAMPER_SIG/"
awk '
  /"signature_b64":/ {
    sub(/"signature_b64": "..../, "\"signature_b64\": \"AAAA")
  }
  { print }
' "$REL_DIR/SHA256SUMS.sig" > "$REL_TAMPER_SIG/SHA256SUMS.sig"
expect_refuse "8g. install.sh tampered SHA256SUMS.sig FAIL-CLOSED" \
  "PQ verification failed" \
  env HEYON_PQ_NOW="$NOW_VALID" \
    sh "$INSTALL_SH" \
      --from-dir "$REL_TAMPER_SIG" \
      --version "$REL_VER" \
      --prefix "$TMP/install-bad2" \
      --trust-root "$KEYS_V1/trust-root.json" \
      --no-alias \
      --no-modify-path

# 8h: install.sh wrong subject (registry-v1.sig.json copied as SHA256SUMS.sig) -> FAIL-CLOSED
REL_WRONG_SUBJ="$TMP/rel-wrong-subj"
mkdir -p "$REL_WRONG_SUBJ"
cp "$REL_DIR/$ARCHIVE_NAME" "$REL_DIR/SHA256SUMS" "$REL_WRONG_SUBJ/"
cp "$REG_DIR/registry-v1.sig.json" "$REL_WRONG_SUBJ/SHA256SUMS.sig"
expect_refuse "8h. install.sh wrong subject FAIL-CLOSED" \
  "PQ wrong-identity refused" \
  env HEYON_PQ_NOW="$NOW_VALID" \
    sh "$INSTALL_SH" \
      --from-dir "$REL_WRONG_SUBJ" \
      --version "$REL_VER" \
      --prefix "$TMP/install-bad3" \
      --trust-root "$KEYS_V1/trust-root.json" \
      --no-alias \
      --no-modify-path

# 8i: install.sh wrong key (rogue key) -> FAIL-CLOSED
REL_WRONG_KEY="$TMP/rel-wrong-key"
mkdir -p "$REL_WRONG_KEY"
cp "$REL_DIR/$ARCHIVE_NAME" "$REL_DIR/SHA256SUMS" "$REL_WRONG_KEY/"
expect_ok "8i-prep. sign-release with rogue key" \
  "$PQ_TOOL" sign-release \
    --sums "$REL_WRONG_KEY/SHA256SUMS" \
    --release-version "$REL_VER" \
    --key "$KEYS_ROGUE/signing.key.pem" \
    --key-id "rogue-attacker-key" \
    --version 1 \
    --expires-days 30 \
    --now "$NOW_T0" \
    --out-dir "$REL_WRONG_KEY"
expect_refuse "8i. install.sh untrusted key FAIL-CLOSED" \
  "PQ wrong-identity refused" \
  env HEYON_PQ_NOW="$NOW_VALID" \
    sh "$INSTALL_SH" \
      --from-dir "$REL_WRONG_KEY" \
      --version "$REL_VER" \
      --prefix "$TMP/install-bad4" \
      --trust-root "$KEYS_V1/trust-root.json" \
      --no-alias \
      --no-modify-path

# 8j: install.sh expired SHA256SUMS.sig -> FAIL-CLOSED
expect_refuse "8j. install.sh expired SHA256SUMS.sig FAIL-CLOSED" \
  "PQ signature expired" \
  env HEYON_PQ_NOW="$NOW_EXPIRED" \
    sh "$INSTALL_SH" \
      --from-dir "$REL_DIR" \
      --version "$REL_VER" \
      --prefix "$TMP/install-bad5" \
      --trust-root "$KEYS_V1/trust-root.json" \
      --no-alias \
      --no-modify-path

# 8k: install.sh missing SHA256SUMS.sig (unsigned downgrade) -> FAIL-CLOSED
REL_UNSIGNED="$TMP/rel-unsigned"
mkdir -p "$REL_UNSIGNED"
cp "$REL_DIR/$ARCHIVE_NAME" "$REL_DIR/SHA256SUMS" "$REL_UNSIGNED/"
expect_refuse "8k. install.sh unsigned downgrade (missing SHA256SUMS.sig) FAIL-CLOSED" \
  "unsigned-downgrade refused" \
  env HEYON_PQ_NOW="$NOW_VALID" \
    sh "$INSTALL_SH" \
      --from-dir "$REL_UNSIGNED" \
      --version "$REL_VER" \
      --prefix "$TMP/install-bad6" \
      --trust-root "$KEYS_V1/trust-root.json" \
      --no-alias \
      --no-modify-path

# 8l: install.sh HEYON_REQUIRE_PQ_SIG=1 forbids --allow-unsigned -> FAIL-CLOSED
expect_refuse "8l. install.sh HEYON_REQUIRE_PQ_SIG=1 + --allow-unsigned FAIL-CLOSED" \
  "--allow-unsigned cannot be combined" \
  env HEYON_REQUIRE_PQ_SIG=1 HEYON_TRUST_ROOT="$KEYS_V1/trust-root.json" \
    sh "$INSTALL_SH" \
      --from-dir "$REL_UNSIGNED" \
      --version "$REL_VER" \
      --prefix "$TMP/install-bad7" \
      --allow-unsigned \
      --no-alias \
      --no-modify-path

# 8m: install.sh with SLH-DSA rotation REFUSES revoked old signing key -> FAIL-CLOSED
expect_refuse "8m. install.sh SLH-DSA rotation refuses revoked old key FAIL-CLOSED" \
  "PQ key revoked" \
  env HEYON_PQ_NOW="$NOW_VALID" \
    sh "$INSTALL_SH" \
      --from-dir "$REL_DIR" \
      --version "$REL_VER" \
      --prefix "$TMP/install-bad8" \
      --trust-root "$KEYS_V1/trust-root.json" \
      --rotation "$ROT_FILE" \
      --no-alias \
      --no-modify-path

printf '=== Wave 972 PQ Test Suite Summary: %d passed, %d failed ===\n' "$PASS_COUNT" "$FAIL_COUNT"
