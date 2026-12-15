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

# ------------------------------------------------------------------------------
# 9. Wave 972 Hardening Regressions (P1-1..P1-3, P2-1..P2-3)
# ------------------------------------------------------------------------------

# P1-1: --targets verification against ML-DSA-65-verified SHA256SUMS
EXTRA_TARGET="linux-x64"
TARGET_ARCHIVE="heyon-target-${REL_VER}-${EXTRA_TARGET}.tar.gz"
MOCK_TGT_SDK="$TMP/mock-sdk-targets/heyon-${REL_VER}-${HOST_TARGET}"
mkdir -p "$MOCK_TGT_SDK/bin"
cat > "$MOCK_TGT_SDK/bin/heyon" <<'EOF'
#!/bin/sh
if [ "${1:-}" = "doctor" ]; then
  echo "heyon doctor: ok"
  exit 0
fi
if [ "${1:-}" = "target" ] && [ "${2:-}" = "add" ]; then
  printf '%s\n' "$*" >> "$(dirname "$0")/../targets_added.log"
  exit 0
fi
echo "heyon 0.1.7"
EOF
chmod +x "$MOCK_TGT_SDK/bin/heyon"

mkdir -p "$TMP/mock-target-pack/lib/hey/targets/${EXTRA_TARGET}"
printf 'runtime-stub\n' > "$TMP/mock-target-pack/lib/hey/targets/${EXTRA_TARGET}/stub.txt"

REL_TGT_OK="$TMP/rel-targets-ok"
mkdir -p "$REL_TGT_OK"
tar -czf "$REL_TGT_OK/$ARCHIVE_NAME" -C "$TMP/mock-sdk-targets" "heyon-${REL_VER}-${HOST_TARGET}"
tar -czf "$REL_TGT_OK/$TARGET_ARCHIVE" -C "$TMP/mock-target-pack" "lib"
MAIN_TGT_SHA="$(sha256_of "$REL_TGT_OK/$ARCHIVE_NAME")"
EXTRA_TGT_SHA="$(sha256_of "$REL_TGT_OK/$TARGET_ARCHIVE")"
{
  printf '%s  %s\n' "$MAIN_TGT_SHA" "$ARCHIVE_NAME"
  printf '%s  %s\n' "$EXTRA_TGT_SHA" "$TARGET_ARCHIVE"
} > "$REL_TGT_OK/SHA256SUMS"

expect_ok "9a-prep. sign-release with listed cross-target archive" \
  "$PQ_TOOL" sign-release \
    --sums "$REL_TGT_OK/SHA256SUMS" \
    --release-version "$REL_VER" \
    --key "$KEYS_V1/signing.key.pem" \
    --key-id "heyon-release-2026-01" \
    --version 1 \
    --expires-days 30 \
    --now "$NOW_T0" \
    --out-dir "$REL_TGT_OK"

INSTALL_TGT_OK="$TMP/install-tgt-ok"
expect_ok "9a. P1-1: install.sh --targets with verified listed archive PASS" \
  env HEYON_PQ_NOW="$NOW_VALID" \
    sh "$INSTALL_SH" \
      --from-dir "$REL_TGT_OK" \
      --version "$REL_VER" \
      --prefix "$INSTALL_TGT_OK" \
      --trust-root "$KEYS_V1/trust-root.json" \
      --targets "$EXTRA_TARGET" \
      --no-alias \
      --no-modify-path

if grep -F "target add ${EXTRA_TARGET} --from-archive " "$INSTALL_TGT_OK/targets_added.log" >/dev/null 2>&1; then
  pass "9a-check. install.sh passed verified --from-archive to heyon target add"
else
  fail "9a-check. expected heyon target add --from-archive invocation"
fi

# 9b: P1-1 tampered target archive -> FAIL-CLOSED
REL_TGT_TAMPER="$TMP/rel-targets-tamper"
mkdir -p "$REL_TGT_TAMPER"
cp "$REL_TGT_OK/$ARCHIVE_NAME" "$REL_TGT_OK/$TARGET_ARCHIVE" "$REL_TGT_OK/SHA256SUMS" "$REL_TGT_OK/SHA256SUMS.sig" "$REL_TGT_TAMPER/"
printf 'tampered' >> "$REL_TGT_TAMPER/$TARGET_ARCHIVE"
expect_refuse "9b. P1-1: install.sh --targets with tampered archive FAIL-CLOSED" \
  "SHA-256 checksum mismatch for target archive" \
  env HEYON_PQ_NOW="$NOW_VALID" \
    sh "$INSTALL_SH" \
      --from-dir "$REL_TGT_TAMPER" \
      --version "$REL_VER" \
      --prefix "$TMP/install-tgt-bad1" \
      --trust-root "$KEYS_V1/trust-root.json" \
      --targets "$EXTRA_TARGET" \
      --no-alias \
      --no-modify-path

# 9c: P1-1 unlisted target archive (exists in --from-dir, absent from SHA256SUMS) -> FAIL-CLOSED
REL_TGT_UNLISTED="$TMP/rel-targets-unlisted"
mkdir -p "$REL_TGT_UNLISTED"
cp "$REL_DIR/$ARCHIVE_NAME" "$REL_DIR/SHA256SUMS" "$REL_DIR/SHA256SUMS.sig" "$REL_TGT_UNLISTED/"
cp "$REL_TGT_OK/$TARGET_ARCHIVE" "$REL_TGT_UNLISTED/$TARGET_ARCHIVE"
expect_refuse "9c. P1-1: install.sh --targets with unlisted archive under --trust-root FAIL-CLOSED" \
  "SHA256SUMS does not contain an entry for target archive" \
  env HEYON_PQ_NOW="$NOW_VALID" \
    sh "$INSTALL_SH" \
      --from-dir "$REL_TGT_UNLISTED" \
      --version "$REL_VER" \
      --prefix "$TMP/install-tgt-bad2" \
      --trust-root "$KEYS_V1/trust-root.json" \
      --targets "$EXTRA_TARGET" \
      --no-alias \
      --no-modify-path

# 9d: P1-1 missing target archive in --from-dir under --trust-root -> FAIL-CLOSED
expect_refuse "9d. P1-1: install.sh --targets missing archive under --trust-root FAIL-CLOSED" \
  "target archive for ${EXTRA_TARGET} not found" \
  env HEYON_PQ_NOW="$NOW_VALID" \
    sh "$INSTALL_SH" \
      --from-dir "$REL_DIR" \
      --version "$REL_VER" \
      --prefix "$TMP/install-tgt-bad3" \
      --trust-root "$KEYS_V1/trust-root.json" \
      --targets "$EXTRA_TARGET" \
      --no-alias \
      --no-modify-path

# P1-2: Empty release_version on heyon-sha256sums with --version pinned -> FAIL-CLOSED
REL_EMPTY_VER="$TMP/rel-empty-ver"
mkdir -p "$REL_EMPTY_VER"
cp "$REL_DIR/$ARCHIVE_NAME" "$REL_DIR/SHA256SUMS" "$REL_DIR/heyon-${REL_VER}.release.sig.json" "$REL_EMPTY_VER/"
sed 's/"release_version": "[^"]*"/"release_version": ""/' "$REL_DIR/SHA256SUMS.sig" > "$REL_EMPTY_VER/SHA256SUMS.sig"

expect_refuse "9e. P1-2: verify-release refuses empty release_version on SHA256SUMS.sig" \
  "pq_wrong_identity" \
  "$PQ_TOOL" verify-release \
    --sums "$REL_EMPTY_VER/SHA256SUMS" \
    --sums-sig "$REL_EMPTY_VER/SHA256SUMS.sig" \
    --release-sig "$REL_EMPTY_VER/heyon-${REL_VER}.release.sig.json" \
    --release-version "$REL_VER" \
    --trust-root "$KEYS_V1/trust-root.json" \
    --now "$NOW_VALID"

expect_refuse "9f. P1-2: install.sh --version pinned refuses empty release_version on SHA256SUMS.sig" \
  "release_version mismatch" \
  env HEYON_PQ_NOW="$NOW_VALID" \
    sh "$INSTALL_SH" \
      --from-dir "$REL_EMPTY_VER" \
      --version "$REL_VER" \
      --prefix "$TMP/install-empty-ver" \
      --trust-root "$KEYS_V1/trust-root.json" \
      --no-alias \
      --no-modify-path

# P1-3: Reject CR/LF/NUL in canonical-message string fields and comma in roles/revoked_key_ids (sign & verify)
NL_KEY_ID="$(printf 'heyon-release\ninjected')"
CR_REL_VER="$(printf '0.1.7\rinjected')"

expect_refuse "9g. P1-3 sign: sign-registry refuses LF in --key-id" \
  "pq_invalid_field" \
  "$PQ_TOOL" sign-registry \
    --registry "$REG_DIR/registry-v1.json" \
    --key "$KEYS_V1/signing.key.pem" \
    --key-id "$NL_KEY_ID" \
    --version 1 \
    --expires-days 30 \
    --now "$NOW_T0" \
    --out "$TMP/bad-nl.sig.json"

expect_refuse "9h. P1-3 sign: sign-release refuses CR in --release-version" \
  "pq_invalid_field" \
  "$PQ_TOOL" sign-release \
    --sums "$REL_DIR/SHA256SUMS" \
    --release-version "$CR_REL_VER" \
    --key "$KEYS_V1/signing.key.pem" \
    --key-id "heyon-release-2026-01" \
    --version 1 \
    --expires-days 30 \
    --now "$NOW_T0" \
    --out-dir "$TMP/bad-cr-rel"

sed 's/"key_id": "heyon-release-2026-01"/"key_id": "heyon-release-2026-01\\nevil"/' "$REG_DIR/registry-v1.sig.json" > "$TMP/env-nl-kid.sig.json"
expect_refuse "9i. P1-3 verify: verify-registry refuses injected LF in key_id" \
  "pq_invalid_field" \
  "$PQ_TOOL" verify-registry \
    --registry "$REG_DIR/registry-v1.json" \
    --sig "$TMP/env-nl-kid.sig.json" \
    --trust-root "$KEYS_V1/trust-root.json" \
    --now "$NOW_VALID"

sed 's/"subject": "registry-v1"/"subject": "registry-v1\\revil"/' "$REG_DIR/registry-v1.sig.json" > "$TMP/env-cr-subj.sig.json"
expect_refuse "9j. P1-3 verify: verify-registry refuses injected CR in subject" \
  "pq_invalid_field" \
  "$PQ_TOOL" verify-registry \
    --registry "$REG_DIR/registry-v1.json" \
    --sig "$TMP/env-cr-subj.sig.json" \
    --trust-root "$KEYS_V1/trust-root.json" \
    --now "$NOW_VALID"

sed 's/"target_file": "registry-v1.json"/"target_file": "registry-v1.json\\nevil"/' "$REG_DIR/registry-v1.sig.json" > "$TMP/env-nl-tgt.sig.json"
expect_refuse "9k. P1-3 verify: verify-registry refuses injected LF in target_file" \
  "pq_invalid_field" \
  "$PQ_TOOL" verify-registry \
    --registry "$REG_DIR/registry-v1.json" \
    --sig "$TMP/env-nl-tgt.sig.json" \
    --trust-root "$KEYS_V1/trust-root.json" \
    --now "$NOW_VALID"

sed 's/"key_id": "heyon-release-2026-01"/"key_id": "heyon-release-2026-01\\u0000evil"/' "$REG_DIR/registry-v1.sig.json" > "$TMP/env-nul-kid.sig.json"
expect_refuse "9l. P1-3 verify: verify-registry refuses injected NUL in key_id" \
  "pq_invalid_field" \
  "$PQ_TOOL" verify-registry \
    --registry "$REG_DIR/registry-v1.json" \
    --sig "$TMP/env-nul-kid.sig.json" \
    --trust-root "$KEYS_V1/trust-root.json" \
    --now "$NOW_VALID"

sed 's/"roles": \["registry","release"\]/"roles": ["registry,release"]/' "$KEYS_V1/trust-root.json" > "$TMP/root-comma-role.json"
expect_refuse "9m. P1-3 verify: verify-registry refuses comma in trust-root roles" \
  "pq_invalid_field" \
  "$PQ_TOOL" verify-registry \
    --registry "$REG_DIR/registry-v1.json" \
    --sig "$REG_DIR/registry-v1.sig.json" \
    --trust-root "$TMP/root-comma-role.json" \
    --now "$NOW_VALID"

sed 's/"revoked_key_ids": \[\]/"revoked_key_ids": ["k1,k2"]/' "$KEYS_V1/trust-root.json" > "$TMP/root-comma-revoked.json"
expect_refuse "9n. P1-3 verify: verify-registry refuses comma in revoked_key_ids" \
  "pq_invalid_field" \
  "$PQ_TOOL" verify-registry \
    --registry "$REG_DIR/registry-v1.json" \
    --sig "$REG_DIR/registry-v1.sig.json" \
    --trust-root "$TMP/root-comma-revoked.json" \
    --now "$NOW_VALID"

REL_NL_KID="$TMP/rel-nl-kid"
mkdir -p "$REL_NL_KID"
cp "$REL_DIR/$ARCHIVE_NAME" "$REL_DIR/SHA256SUMS" "$REL_NL_KID/"
sed 's/"key_id": "heyon-release-2026-01"/"key_id": "heyon-release-2026-01\\n"/' "$REL_DIR/SHA256SUMS.sig" > "$REL_NL_KID/SHA256SUMS.sig"
expect_refuse "9o. P1-3 install.sh: refuses trailing LF in key_id" \
  "forbidden control character" \
  env HEYON_PQ_NOW="$NOW_VALID" \
    sh "$INSTALL_SH" \
      --from-dir "$REL_NL_KID" \
      --version "$REL_VER" \
      --prefix "$TMP/install-nl-kid" \
      --trust-root "$KEYS_V1/trust-root.json" \
      --no-alias \
      --no-modify-path

expect_refuse "9p. P1-3 install.sh: refuses comma in trust-root roles" \
  "forbidden character" \
  env HEYON_PQ_NOW="$NOW_VALID" \
    sh "$INSTALL_SH" \
      --from-dir "$REL_DIR" \
      --version "$REL_VER" \
      --prefix "$TMP/install-comma-role" \
      --trust-root "$TMP/root-comma-role.json" \
      --no-alias \
      --no-modify-path

expect_refuse "9q. P1-3 install.sh: refuses comma in trust-root revoked_key_ids" \
  "forbidden character" \
  env HEYON_PQ_NOW="$NOW_VALID" \
    sh "$INSTALL_SH" \
      --from-dir "$REL_DIR" \
      --version "$REL_VER" \
      --prefix "$TMP/install-comma-revoked" \
      --trust-root "$TMP/root-comma-revoked.json" \
      --no-alias \
      --no-modify-path

# P2-1: One-sided trust-root not_after expired with empty not_before (and vice versa) -> FAIL-CLOSED
sed -e 's/"not_before": "[^"]*"/"not_before": ""/' -e 's/"not_after": "[^"]*"/"not_after": "2026-12-16T00:00:00Z"/' \
  "$KEYS_V1/trust-root.json" > "$TMP/root-onesided-expired.json"

expect_refuse "9r. P2-1: verify-registry refuses expired not_after with empty not_before" \
  "pq_sig_expired" \
  "$PQ_TOOL" verify-registry \
    --registry "$REG_DIR/registry-v1.json" \
    --sig "$REG_DIR/registry-v1.sig.json" \
    --trust-root "$TMP/root-onesided-expired.json" \
    --now "$NOW_VALID"

expect_refuse "9s. P2-1: install.sh refuses expired not_after with empty not_before" \
  "PQ trust root key expired" \
  env HEYON_PQ_NOW="$NOW_VALID" \
    sh "$INSTALL_SH" \
      --from-dir "$REL_DIR" \
      --version "$REL_VER" \
      --prefix "$TMP/install-onesided-exp" \
      --trust-root "$TMP/root-onesided-expired.json" \
      --no-alias \
      --no-modify-path

sed -e 's/"not_before": "[^"]*"/"not_before": "2027-01-01T00:00:00Z"/' -e 's/"not_after": "[^"]*"/"not_after": ""/' \
  "$KEYS_V1/trust-root.json" > "$TMP/root-onesided-future.json"

expect_refuse "9t. P2-1: verify-registry refuses future not_before with empty not_after" \
  "pq_key_not_yet_valid" \
  "$PQ_TOOL" verify-registry \
    --registry "$REG_DIR/registry-v1.json" \
    --sig "$REG_DIR/registry-v1.sig.json" \
    --trust-root "$TMP/root-onesided-future.json" \
    --now "$NOW_VALID"

expect_refuse "9u. P2-1: install.sh refuses future not_before with empty not_after" \
  "PQ trust root key not yet valid" \
  env HEYON_PQ_NOW="$NOW_VALID" \
    sh "$INSTALL_SH" \
      --from-dir "$REL_DIR" \
      --version "$REL_VER" \
      --prefix "$TMP/install-onesided-fut" \
      --trust-root "$TMP/root-onesided-future.json" \
      --no-alias \
      --no-modify-path

# P2-3: Far-future issued_at (> now + 300s) on envelopes and rotation certs + mismatched monotonic_version
NOW_FUTURE="2026-12-25T12:00:00Z"

expect_ok "9v-prep. sign-registry with future issued_at" \
  "$PQ_TOOL" sign-registry \
    --registry "$REG_DIR/registry-v1.json" \
    --key "$KEYS_V1/signing.key.pem" \
    --key-id "heyon-release-2026-01" \
    --version 1 \
    --expires-days 30 \
    --now "$NOW_FUTURE" \
    --out "$TMP/registry-future.sig.json"

expect_refuse "9v. P2-3: verify-registry refuses far-future envelope issued_at" \
  "pq_sig_not_yet_valid" \
  "$PQ_TOOL" verify-registry \
    --registry "$REG_DIR/registry-v1.json" \
    --sig "$TMP/registry-future.sig.json" \
    --trust-root "$KEYS_V1/trust-root.json" \
    --now "$NOW_VALID"

ROT_FUTURE="$TMP/key-rotation-future.sig.json"
expect_ok "9w-prep. rotate-key with future issued_at" \
  "$PQ_TOOL" rotate-key \
    --root-key "$KEYS_V1/root.key.pem" \
    --root-key-id "heyon-root-2026" \
    --new-pub "$KEYS_V2/signing.pub.pem" \
    --new-key-id "heyon-release-2026-02" \
    --expires-days 180 \
    --now "$NOW_FUTURE" \
    --out "$ROT_FUTURE"

expect_refuse "9w. P2-3: verify-registry refuses far-future rotation cert issued_at" \
  "pq_sig_not_yet_valid" \
  "$PQ_TOOL" verify-registry \
    --registry "$REG_DIR/registry-v1.json" \
    --sig "$REG_DIR/registry-v1-rot.sig.json" \
    --trust-root "$KEYS_V1/trust-root.json" \
    --rotation "$ROT_FUTURE" \
    --now "$NOW_VALID"

REL_FUTURE="$TMP/rel-future"
mkdir -p "$REL_FUTURE"
cp "$REL_DIR/$ARCHIVE_NAME" "$REL_DIR/SHA256SUMS" "$REL_FUTURE/"
expect_ok "9x-prep. sign-release with future issued_at" \
  "$PQ_TOOL" sign-release \
    --sums "$REL_FUTURE/SHA256SUMS" \
    --release-version "$REL_VER" \
    --key "$KEYS_V1/signing.key.pem" \
    --key-id "heyon-release-2026-01" \
    --version 1 \
    --expires-days 30 \
    --now "$NOW_FUTURE" \
    --out-dir "$REL_FUTURE"

expect_refuse "9x. P2-3: install.sh refuses far-future SHA256SUMS.sig issued_at" \
  "PQ signature not yet valid" \
  env HEYON_PQ_NOW="$NOW_VALID" \
    sh "$INSTALL_SH" \
      --from-dir "$REL_FUTURE" \
      --version "$REL_VER" \
      --prefix "$TMP/install-future-env" \
      --trust-root "$KEYS_V1/trust-root.json" \
      --no-alias \
      --no-modify-path

expect_refuse "9y. P2-3: install.sh refuses far-future rotation cert issued_at" \
  "PQ key rotation certificate not yet valid" \
  env HEYON_PQ_NOW="$NOW_VALID" \
    sh "$INSTALL_SH" \
      --from-dir "$REL_ROT_DIR" \
      --version "$REL_VER" \
      --prefix "$TMP/install-future-rot" \
      --trust-root "$KEYS_V1/trust-root.json" \
      --rotation "$ROT_FUTURE" \
      --no-alias \
      --no-modify-path

REL_V2_DIR="$TMP/rel-v2"
mkdir -p "$REL_V2_DIR"
cp "$REL_DIR/SHA256SUMS" "$REL_V2_DIR/SHA256SUMS"
expect_ok "9z-prep. sign-release v2 for monotonic_version cross-check" \
  "$PQ_TOOL" sign-release \
    --sums "$REL_V2_DIR/SHA256SUMS" \
    --release-version "$REL_VER" \
    --key "$KEYS_V1/signing.key.pem" \
    --key-id "heyon-release-2026-01" \
    --version 2 \
    --expires-days 30 \
    --now "$NOW_T0" \
    --out-dir "$REL_V2_DIR"

expect_refuse "9z. P2-3: verify-release refuses mismatched monotonic_version between SHA256SUMS.sig and release.sig.json" \
  "pq_version_mismatch" \
  "$PQ_TOOL" verify-release \
    --sums "$REL_DIR/SHA256SUMS" \
    --sums-sig "$REL_DIR/SHA256SUMS.sig" \
    --release-sig "$REL_V2_DIR/heyon-${REL_VER}.release.sig.json" \
    --release-version "$REL_VER" \
    --trust-root "$KEYS_V1/trust-root.json" \
    --now "$NOW_VALID"

# P2-2: Verify install.ps1 PQ helpers use case-sensitive comparison operators
INSTALL_PS1="$ROOT/tools/install/install.ps1"
if grep -F -- "-cne" "$INSTALL_PS1" >/dev/null 2>&1 \
  && grep -F -- "-ceq" "$INSTALL_PS1" >/dev/null 2>&1 \
  && grep -F -- "-ccontains" "$INSTALL_PS1" >/dev/null 2>&1 \
  && grep -F -- "-cnotcontains" "$INSTALL_PS1" >/dev/null 2>&1; then
  pass "9za. P2-2: install.ps1 PQ helpers use case-sensitive -ceq/-cne/-ccontains/-cnotcontains"
else
  fail "9za. P2-2: install.ps1 missing case-sensitive PQ comparison operators"
fi

printf '=== Wave 972 PQ Test Suite Summary: %d passed, %d failed ===\n' "$PASS_COUNT" "$FAIL_COUNT"
