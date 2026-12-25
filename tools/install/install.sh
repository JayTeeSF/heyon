#!/bin/sh
# Heyon Programming Language one-line installer for macOS and Linux.
# Usage:
#   curl -fsSL https://heyon.dev/install.sh | sh
#   sh install.sh [--version VER] [--prefix DIR] [--from-dir DIR] [--trust-root FILE] [--rotation FILE] [--allow-unsigned] [--targets CSV] [--runtime-only] [--no-alias] [--no-modify-path]

set -eu

HEYON_DEFAULT_VERSION="0.1.14"
HEYON_DEFAULT_BASE_URL="https://dl.heyon.dev"
HEYON_FALLBACK_BASE_URL="https://github.com/JayTeeSF/heyon-releases/releases/download"

usage() {
  cat <<'EOF'
Heyon Language Installer (macOS & Linux)

Usage:
  install.sh [OPTIONS]

Options:
  --version VER       Heyon version to install (default: 0.1.14)
  --prefix DIR        Installation root (default: ~/.heyon)
  --from-dir DIR      Install from a local release directory (offline/CI mode)
  --base-url URL      Release download base URL
  --trust-root FILE   Pinned heyon-trust-root-v1 JSON for ML-DSA-65 verification (or HEYON_TRUST_ROOT)
  --rotation FILE     Optional SLH-DSA key-rotation.sig.json delegation certificate (or HEYON_KEY_ROTATION)
  --allow-unsigned    Explicitly allow SHA-256-only install when no trust root is required
  --targets CSV       Comma-separated extra cross-compile targets to install
  --runtime-only      Install only the lightweight Heyon runner + stdlib (Mode 2 deploy)
  --no-alias          Do not install the short native `hey` symlink
  --no-modify-path    Do not modify shell rc files (~/.zshrc, ~/.bashrc, ~/.profile)
  -h, --help          Show this help message
EOF
}

say() {
  printf 'heyon-install: %s\n' "$*"
}

die() {
  printf 'heyon-install: error: %s\n' "$*" >&2
  exit 1
}

detect_target() {
  os=$(uname -s 2>/dev/null || echo unknown)
  arch=$(uname -m 2>/dev/null || echo unknown)
  case "$os" in
    Darwin)
      case "$arch" in
        arm64|aarch64) echo "darwin-arm64" ;;
        x86_64|amd64)  echo "darwin-x64" ;;
        *) die "unsupported macOS architecture: $arch" ;;
      esac
      ;;
    Linux)
      case "$arch" in
        x86_64|amd64)  echo "linux-x64" ;;
        arm64|aarch64) echo "linux-arm64" ;;
        *) die "unsupported Linux architecture: $arch" ;;
      esac
      ;;
    *)
      die "unsupported operating system: $os (use install.ps1 on Windows)"
      ;;
  esac
}

download_once() {
  url=$1
  dest=$2
  if command -v curl >/dev/null 2>&1; then
    curl -fsSL --retry 3 -o "$dest" "$url"
  elif command -v wget >/dev/null 2>&1; then
    wget -qO "$dest" "$url"
  else
    die "neither curl nor wget is available for downloading $url"
  fi
}

download_file() {
  url=$1
  dest=$2
  if download_once "$url" "$dest"; then
    return 0
  fi
  case "$url" in
    "${HEYON_DEFAULT_BASE_URL}/"*)
      fb_url="${HEYON_FALLBACK_BASE_URL}/${url#${HEYON_DEFAULT_BASE_URL}/}"
      say "primary download failed; trying mirror ${fb_url}"
      download_once "$fb_url" "$dest"
      ;;
    *)
      return 1
      ;;
  esac
}

sha256_file() {
  file=$1
  if command -v sha256sum >/dev/null 2>&1; then
    sha256sum "$file" | awk '{print tolower($1)}'
  elif command -v shasum >/dev/null 2>&1; then
    shasum -a 256 "$file" | awk '{print tolower($1)}'
  else
    die "SHA-256 tool unavailable (need sha256sum or shasum)"
  fi
}

find_openssl_35() {
  req_algo=${1:-ML-DSA-65}
  for cand in \
    "${HEY_OPENSSL_BIN:-}" \
    /opt/homebrew/opt/openssl@3/bin/openssl \
    /usr/local/opt/openssl@3/bin/openssl \
    "$(command -v openssl 2>/dev/null || true)"
  do
    [ -n "$cand" ] && [ -x "$cand" ] || continue
    ver=$("$cand" version 2>/dev/null || true)
    maj_min=$(printf '%s' "$ver" | awk '/^OpenSSL [0-9]+\.[0-9]+\./ { split($2, a, "."); print a[1], a[2] }')
    [ -n "$maj_min" ] || continue
    maj=$(printf '%s' "$maj_min" | awk '{print $1}')
    min=$(printf '%s' "$maj_min" | awk '{print $2}')
    if [ "$maj" -gt 3 ] || { [ "$maj" -eq 3 ] && [ "$min" -ge 5 ]; }; then
      if "$cand" list -signature-algorithms 2>/dev/null | grep -F "$req_algo" >/dev/null 2>&1; then
        printf '%s\n' "$cand"
        return 0
      fi
    fi
  done
  die "ML-DSA-65 verification requires OpenSSL >= 3.5.0 with ${req_algo} support (set HEY_OPENSSL_BIN or install openssl@3)"
}

check_no_nul_bytes() {
  file_path=$1
  label=$2
  LC_ALL=C tr -d '\000' < "$file_path" | cmp -s - "$file_path" \
    || die "PQ verification failed: forbidden NUL byte in ${label}"
}

json_extract_string() {
  json_file=$1
  key_name=$2
  allow_nl=${3:-0}
  awk -v key="$key_name" -v allow_nl="$allow_nl" '
    BEGIN { buf = "" }
    { buf = buf $0 "\n" }
    END {
      pat = "\"" key "\""
      rest = buf
      found = 0
      while ((pos = index(rest, pat)) > 0) {
        after = substr(rest, pos + length(pat))
        if (after ~ /^[ \t\r\n]*:/) {
          sub(/^[ \t\r\n]*:[ \t\r\n]*/, "", after)
          rest = after
          found = 1
          break
        }
        rest = after
      }
      if (!found) exit 2
      if (substr(rest, 1, 1) != "\"") exit 3
      i = 2
      n = length(rest)
      out = ""
      while (i <= n) {
        c = substr(rest, i, 1)
        if (c == "\"") {
          printf "%s", out
          exit 0
        }
        if (c == "\n" || c == "\r") exit 3
        if (c == "\\") {
          i++
          if (i > n) exit 3
          e = substr(rest, i, 1)
          if (e == "n") {
            if (!allow_nl) exit 3
            out = out "\n"
          } else if (e == "r") {
            if (!allow_nl) exit 3
            out = out "\r"
          } else if (e == "t") {
            out = out "\t"
          } else if (e == "\"" || e == "\\" || e == "/") {
            out = out e
          } else {
            exit 3
          }
        } else {
          out = out c
        }
        i++
      }
      exit 3
    }
  ' "$json_file"
}

json_get_field() {
  jf_file=$1
  jf_key=$2
  jf_rc=0
  jf_out=$(json_extract_string "$jf_file" "$jf_key" 0) || jf_rc=$?
  if [ "$jf_rc" -eq 0 ]; then
    printf '%s' "$jf_out"
    return 0
  elif [ "$jf_rc" -eq 2 ]; then
    return 0
  else
    die "PQ verification failed: forbidden control character (CR/LF/NUL) or invalid string in ${jf_key}"
  fi
}

json_extract_int() {
  json_file=$1
  key_name=$2
  awk -v key="$key_name" '
    BEGIN { buf = "" }
    { buf = buf $0 "\n" }
    END {
      pat = "\"" key "\""
      rest = buf
      found = 0
      while ((pos = index(rest, pat)) > 0) {
        after = substr(rest, pos + length(pat))
        if (after ~ /^[ \t\r\n]*:/) {
          sub(/^[ \t\r\n]*:[ \t\r\n]*/, "", after)
          rest = after
          found = 1
          break
        }
        rest = after
      }
      if (!found) exit 1
      if (match(rest, /^[0-9]+/)) {
        printf "%s", substr(rest, RSTART, RLENGTH)
        exit 0
      }
      exit 1
    }
  ' "$json_file"
}

json_array_csv() {
  json_file=$1
  key_name=$2
  awk -v key="$key_name" '
    BEGIN { buf = "" }
    { buf = buf $0 "\n" }
    END {
      pat = "\"" key "\""
      rest = buf
      found = 0
      while ((pos = index(rest, pat)) > 0) {
        after = substr(rest, pos + length(pat))
        if (after ~ /^[ \t\r\n]*:/) {
          sub(/^[ \t\r\n]*:[ \t\r\n]*/, "", after)
          rest = after
          found = 1
          break
        }
        rest = after
      }
      if (!found) exit 2
      if (substr(rest, 1, 1) != "[") exit 3
      i = 2
      n = length(rest)
      out = ""
      count = 0
      while (i <= n) {
        c = substr(rest, i, 1)
        while (i <= n && (c == " " || c == "\t" || c == "\r" || c == "\n")) {
          i++
          c = substr(rest, i, 1)
        }
        if (i > n) exit 3
        if (c == "]") {
          printf "%s", out
          exit 0
        }
        if (count > 0) {
          if (c != ",") exit 3
          i++
          c = substr(rest, i, 1)
          while (i <= n && (c == " " || c == "\t" || c == "\r" || c == "\n")) {
            i++
            c = substr(rest, i, 1)
          }
        }
        if (i > n || c != "\"") exit 3
        i++
        item = ""
        closed = 0
        while (i <= n) {
          ch = substr(rest, i, 1)
          if (ch == "\"") {
            closed = 1
            i++
            break
          }
          if (ch == "," || ch == "\n" || ch == "\r") exit 3
          if (ch == "\\") {
            i++
            if (i > n) exit 3
            e = substr(rest, i, 1)
            if (e == "\"" || e == "\\" || e == "/") item = item e
            else if (e == "t") item = item "\t"
            else exit 3
          } else {
            item = item ch
          }
          i++
        }
        if (!closed) exit 3
        out = (count == 0 ? item : out "," item)
        count++
      }
      exit 3
    }
  ' "$json_file"
}

json_get_csv_field() {
  ja_file=$1
  ja_key=$2
  ja_rc=0
  ja_out=$(json_array_csv "$ja_file" "$ja_key") || ja_rc=$?
  if [ "$ja_rc" -eq 0 ]; then
    printf '%s' "$ja_out"
    return 0
  elif [ "$ja_rc" -eq 2 ]; then
    return 0
  else
    die "PQ verification failed: forbidden character (CR/LF/NUL/comma) or invalid array in ${ja_key}"
  fi
}

csv_contains() {
  csv_list=$1
  needle=$2
  case "$needle" in
    *,*) return 1 ;;
  esac
  case ",${csv_list}," in
    *",${needle},"*) return 0 ;;
    *) return 1 ;;
  esac
}

validate_utc_iso8601() {
  ts=$1
  printf '%s' "$ts" | awk '
    /^[0-9][0-9][0-9][0-9]-[0-9][0-9]-[0-9][0-9]T[0-9][0-9]:[0-9][0-9]:[0-9][0-9]Z$/ {
      mo = substr($0, 6, 2) + 0
      da = substr($0, 9, 2) + 0
      hr = substr($0, 12, 2) + 0
      mi = substr($0, 15, 2) + 0
      sc = substr($0, 18, 2) + 0
      if (mo >= 1 && mo <= 12 && da >= 1 && da <= 31 && hr <= 23 && mi <= 59 && sc <= 59) exit 0
    }
    { exit 1 }
  '
}

utc_lt() {
  awk -v a="$1" -v b="$2" 'BEGIN { exit !(a < b) }'
}

utc_gt() {
  awk -v a="$1" -v b="$2" 'BEGIN { exit !(a > b) }'
}

utc_to_epoch_s() {
  awk -v ts="$1" '
    BEGIN {
      yr = substr(ts, 1, 4) + 0
      mo = substr(ts, 6, 2) + 0
      da = substr(ts, 9, 2) + 0
      hr = substr(ts, 12, 2) + 0
      mi = substr(ts, 15, 2) + 0
      sc = substr(ts, 18, 2) + 0
      y = (mo <= 2) ? yr - 1 : yr
      era = int(y / 400)
      if (y < 0 && y % 400 != 0) era--
      yoe = y - era * 400
      mp = (mo > 2) ? mo - 3 : mo + 9
      doy = int((153 * mp + 2) / 5) + da - 1
      doe = yoe * 365 + int(yoe / 4) - int(yoe / 100) + doy
      days = era * 146097 + doe - 719468
      printf "%.0f\n", days * 86400 + hr * 3600 + mi * 60 + sc
    }
  '
}

utc_future_skew_exceeded() {
  issued_s=$(utc_to_epoch_s "$1")
  now_s=$(utc_to_epoch_s "$2")
  max_skew=${3:-300}
  awk -v i="$issued_s" -v n="$now_s" -v s="$max_skew" 'BEGIN { exit !(i > n + s) }'
}

verify_pq_signature_openssl() {
  openssl_bin=$1
  pub_file=$2
  expected_algo=$3
  msg_file=$4
  sig_b64=$5
  work_dir=$6
  key_hdr=$("$openssl_bin" pkey -pubin -in "$pub_file" -text -noout 2>/dev/null | head -n 1 || true)
  case "$key_hdr" in
    "${expected_algo} "*) ;;
    *) die "PQ verification failed: public key algorithm mismatch (expected ${expected_algo})" ;;
  esac
  printf '%s' "$sig_b64" > "$work_dir/sig.b64"
  "$openssl_bin" base64 -d -A -in "$work_dir/sig.b64" -out "$work_dir/sig.bin" 2>/dev/null \
    || die "PQ verification failed: malformed base64 signature"
  [ -s "$work_dir/sig.bin" ] || die "PQ verification failed: empty decoded signature"
  "$openssl_bin" pkeyutl -verify -pubin -inkey "$pub_file" -sigfile "$work_dir/sig.bin" -in "$msg_file" -rawin >/dev/null 2>&1 \
    || die "PQ verification failed: ${expected_algo} signature invalid"
}

verify_sums_pq_signature() {
  sums_file=$1
  sums_sig=$2
  trust_root=$3
  rot_file=$4
  expected_ver=$5
  work_dir=$6

  [ -s "$sums_sig" ] || die "unsigned-downgrade refused: SHA256SUMS.sig is missing or empty"
  [ -f "$trust_root" ] || die "trust root not found: $trust_root"
  check_no_nul_bytes "$sums_sig" "SHA256SUMS.sig"
  check_no_nul_bytes "$trust_root" "trust-root"

  now_iso=${HEYON_PQ_NOW:-$(date -u +%Y-%m-%dT%H:%M:%SZ)}
  validate_utc_iso8601 "$now_iso" || die "invalid UTC timestamp for HEYON_PQ_NOW: $now_iso"

  env_schema=$(json_get_field "$sums_sig" "schema")
  env_algo=$(json_get_field "$sums_sig" "algorithm")
  env_subject=$(json_get_field "$sums_sig" "subject")
  env_key_id=$(json_get_field "$sums_sig" "key_id")
  env_target=$(json_get_field "$sums_sig" "target_file")
  env_sha=$(json_get_field "$sums_sig" "payload_sha256")
  env_ver=$(json_extract_int "$sums_sig" "monotonic_version" || true)
  env_issued=$(json_get_field "$sums_sig" "issued_at")
  env_expires=$(json_get_field "$sums_sig" "expires_at")
  env_rel_ver=$(json_get_field "$sums_sig" "release_version")
  env_sig_b64=$(json_get_field "$sums_sig" "signature_b64")

  [ "$env_schema" = "heyon-sig-v1" ] || die "PQ verification failed: unsupported envelope schema"
  [ "$env_algo" = "ML-DSA-65" ] || die "PQ verification failed: expected ML-DSA-65 algorithm"
  [ "$env_subject" = "heyon-sha256sums" ] || die "PQ wrong-identity refused: expected subject heyon-sha256sums, got ${env_subject}"
  [ "$env_target" = "SHA256SUMS" ] || die "PQ wrong-identity refused: expected target_file SHA256SUMS, got ${env_target}"
  [ -n "$env_key_id" ] || die "PQ verification failed: missing key_id"
  [ -n "$env_ver" ] && [ "$env_ver" -ge 1 ] || die "PQ verification failed: invalid monotonic_version"
  [ -n "$env_sig_b64" ] || die "PQ verification failed: missing signature_b64"

  if [ -n "$expected_ver" ] && [ "$env_rel_ver" != "$expected_ver" ]; then
    die "PQ wrong-identity refused: release_version mismatch (expected ${expected_ver}, got ${env_rel_ver})"
  fi

  validate_utc_iso8601 "$env_issued" || die "PQ verification failed: invalid issued_at"
  validate_utc_iso8601 "$env_expires" || die "PQ verification failed: invalid expires_at"
  utc_gt "$env_expires" "$env_issued" || die "PQ verification failed: expires_at must be after issued_at"
  if utc_future_skew_exceeded "$env_issued" "$now_iso" 300; then
    die "PQ signature not yet valid: issued_at ${env_issued} is in the future (now=${now_iso})"
  fi
  if utc_gt "$now_iso" "$env_expires"; then
    die "PQ signature expired at ${env_expires} (now=${now_iso})"
  fi

  actual_sums_sha=$(sha256_file "$sums_file")
  env_sha_low=$(printf '%s' "$env_sha" | tr 'A-Z' 'a-z')
  if [ "$actual_sums_sha" != "$env_sha_low" ]; then
    die "PQ tamper refused: SHA256SUMS digest mismatch (expected ${env_sha_low}, got ${actual_sums_sha})"
  fi

  root_schema=$(json_get_field "$trust_root" "schema")
  [ "$root_schema" = "heyon-trust-root-v1" ] || die "PQ verification failed: unsupported trust root schema"
  revoked_csv=$(json_get_csv_field "$trust_root" "revoked_key_ids")

  openssl_bin=$(find_openssl_35 "ML-DSA-65")
  signing_pub_file="$work_dir/signing.pub.pem"
  resolved_key=0

  if [ -n "$rot_file" ]; then
    [ -f "$rot_file" ] || die "PQ verification failed: rotation file not found: $rot_file"
    check_no_nul_bytes "$rot_file" "key-rotation"
    root_alg=$(json_get_field "$trust_root" "root_algorithm")
    root_kid=$(json_get_field "$trust_root" "root_key_id")
    json_extract_string "$trust_root" "root_public_key_pem" 1 > "$work_dir/root.pub.pem" || true
    [ "$root_alg" = "SLH-DSA-SHA2-128s" ] && [ -n "$root_kid" ] && [ -s "$work_dir/root.pub.pem" ] \
      || die "PQ verification failed: trust root lacks offline SLH-DSA-SHA2-128s root"
    rot_schema=$(json_get_field "$rot_file" "schema")
    rot_root_alg=$(json_get_field "$rot_file" "root_algorithm")
    rot_root_kid=$(json_get_field "$rot_file" "root_key_id")
    rot_del_kid=$(json_get_field "$rot_file" "delegated_key_id")
    rot_del_alg=$(json_get_field "$rot_file" "delegated_algorithm")
    json_extract_string "$rot_file" "delegated_public_key_pem" 1 > "$work_dir/del.pub.pem" || true
    rot_roles=$(json_get_csv_field "$rot_file" "delegated_roles")
    rot_revoked=$(json_get_csv_field "$rot_file" "revoked_key_ids")
    rot_issued=$(json_get_field "$rot_file" "issued_at")
    rot_expires=$(json_get_field "$rot_file" "expires_at")
    rot_sig_b64=$(json_get_field "$rot_file" "signature_b64")
    [ "$rot_schema" = "heyon-key-rotation-v1" ] && [ "$rot_root_alg" = "SLH-DSA-SHA2-128s" ] \
      && [ "$rot_root_kid" = "$root_kid" ] && [ "$rot_del_alg" = "ML-DSA-65" ] \
      && [ -n "$rot_del_kid" ] && [ -s "$work_dir/del.pub.pem" ] \
      || die "PQ verification failed: invalid rotation certificate metadata"
    validate_utc_iso8601 "$rot_issued" && validate_utc_iso8601 "$rot_expires" \
      && utc_gt "$rot_expires" "$rot_issued" || die "PQ verification failed: invalid rotation validity window"
    if utc_future_skew_exceeded "$rot_issued" "$now_iso" 300; then
      die "PQ key rotation certificate not yet valid: issued_at ${rot_issued} is in the future (now=${now_iso})"
    fi
    if utc_gt "$now_iso" "$rot_expires"; then
      die "PQ key rotation certificate expired at ${rot_expires}"
    fi
    del_pub_sha=$(sha256_file "$work_dir/del.pub.pem")
    printf 'HEYON-PQ-KEY-ROTATION-V1\n%s\n%s\n%s\n%s\n%s\n%s\n%s\n%s\n' \
      "$rot_root_kid" "$rot_del_kid" "$rot_del_alg" "$del_pub_sha" \
      "$rot_roles" "$rot_revoked" "$rot_issued" "$rot_expires" > "$work_dir/rot.msg"
    slh_openssl=$(find_openssl_35 "SLH-DSA-SHA2-128s")
    verify_pq_signature_openssl "$slh_openssl" "$work_dir/root.pub.pem" "SLH-DSA-SHA2-128s" "$work_dir/rot.msg" "$rot_sig_b64" "$work_dir"
    if [ -n "$rot_revoked" ]; then
      revoked_csv="${revoked_csv:+${revoked_csv},}${rot_revoked}"
    fi
    if [ "$env_key_id" = "$rot_del_kid" ]; then
      csv_contains "$rot_roles" "release" || die "PQ wrong-identity refused: rotated key lacks release role"
      cp "$work_dir/del.pub.pem" "$signing_pub_file"
      resolved_key=1
    fi
  fi

  if csv_contains "$revoked_csv" "$env_key_id"; then
    die "PQ key revoked: ${env_key_id}"
  fi

  if [ "$resolved_key" -eq 0 ]; then
    pin_kid=$(json_get_field "$trust_root" "key_id")
    pin_alg=$(json_get_field "$trust_root" "algorithm")
    pin_roles=$(json_get_csv_field "$trust_root" "roles")
    pin_nb=$(json_get_field "$trust_root" "not_before")
    pin_na=$(json_get_field "$trust_root" "not_after")
    [ "$pin_kid" = "$env_key_id" ] && [ "$pin_alg" = "ML-DSA-65" ] \
      || die "PQ wrong-identity refused: untrusted key_id ${env_key_id}"
    csv_contains "$pin_roles" "release" || die "PQ wrong-identity refused: pinned key lacks release role"
    if [ -n "$pin_nb" ]; then
      validate_utc_iso8601 "$pin_nb" || die "PQ trust root has invalid not_before"
      if utc_lt "$now_iso" "$pin_nb"; then
        die "PQ trust root key not yet valid (not_before=${pin_nb}, now=${now_iso})"
      fi
    fi
    if [ -n "$pin_na" ]; then
      validate_utc_iso8601 "$pin_na" || die "PQ trust root has invalid not_after"
      if utc_gt "$now_iso" "$pin_na"; then
        die "PQ trust root key expired (not_after=${pin_na}, now=${now_iso})"
      fi
    fi
    if [ -n "$pin_nb" ] && [ -n "$pin_na" ]; then
      utc_gt "$pin_na" "$pin_nb" || die "PQ trust root has invalid validity window (not_after must be after not_before)"
    fi
    json_extract_string "$trust_root" "public_key_pem" 1 > "$signing_pub_file" \
      || die "PQ verification failed: missing public_key_pem in trust root"
  fi

  printf 'HEYON-PQ-SIG-V1\n%s\n%s\n%s\n%s\n%s\n%s\n%s\n%s\n' \
    "$env_subject" "$env_key_id" "$env_target" "$actual_sums_sha" \
    "$env_ver" "$env_issued" "$env_expires" "$env_rel_ver" > "$work_dir/env.msg"
  verify_pq_signature_openssl "$openssl_bin" "$signing_pub_file" "ML-DSA-65" "$work_dir/env.msg" "$env_sig_b64" "$work_dir"
  say "verified ML-DSA-65 signature on SHA256SUMS (key_id=${env_key_id}, v${env_ver})"
}

lookup_expected_sha256() {
  sums_file=$1
  artifact_name=$2
  awk -v target="$artifact_name" '
    {
      hash = tolower($1)
      name = $2
      sub(/^\*/, "", name)
      sub(/^\.\//, "", name)
      if (name == target) {
        print hash
        exit 0
      }
    }
  ' "$sums_file"
}

trim_ws() {
  printf '%s' "$1" | awk '{ gsub(/^[ \t]+|[ \t]+$/, ""); printf "%s", $0 }'
}

stage_and_verify_extra_targets() {
  t_csv=$1
  t_ver=$2
  t_from_dir=$3
  t_base_url=$4
  t_sums=$5
  t_req_pq=$6
  t_stage_dir=$7

  mkdir -p "$t_stage_dir"
  t_old_ifs=$IFS
  IFS=,
  for raw_t in $t_csv; do
    IFS=$t_old_ifs
    extra_t=$(trim_ws "$raw_t")
    if [ -n "$extra_t" ]; then
      case "$extra_t" in
        */*|*\\*|*..*) die "invalid cross-compile target name: ${extra_t}" ;;
      esac
      found_cand=""
      found_sha=""
      if [ -n "$t_from_dir" ]; then
        for cand in \
          "heyon-target-${t_ver}-${extra_t}.tar.gz" \
          "heyon-target-${t_ver}-${extra_t}.zip" \
          "hey-target-${t_ver}-${extra_t}.tar.gz" \
          "hey-target-${t_ver}-${extra_t}.zip"
        do
          if [ -f "$t_from_dir/$cand" ]; then
            found_cand="$cand"
            break
          fi
        done
        if [ -n "$found_cand" ]; then
          cp "$t_from_dir/$found_cand" "$t_stage_dir/$found_cand"
          found_sha=$(lookup_expected_sha256 "$t_sums" "$found_cand")
          if [ -n "$found_sha" ]; then
            actual_t_sha=$(sha256_file "$t_stage_dir/$found_cand")
            if [ "$actual_t_sha" != "$found_sha" ]; then
              die "SHA-256 checksum mismatch for target archive ${found_cand} (expected ${found_sha}, got ${actual_t_sha})"
            fi
            say "verified target SHA-256 (${found_cand}: ${actual_t_sha})"
          elif [ "$t_req_pq" -eq 1 ]; then
            die "PQ verification failed: SHA256SUMS does not contain an entry for target archive ${found_cand}"
          else
            say "warning: SHA256SUMS does not contain an entry for ${found_cand}; proceeding without PQ verification"
          fi
        elif [ "$t_req_pq" -eq 1 ]; then
          die "PQ verification failed: target archive for ${extra_t} not found in --from-dir: ${t_from_dir}"
        fi
      else
        for cand in \
          "heyon-target-${t_ver}-${extra_t}.tar.gz" \
          "heyon-target-${t_ver}-${extra_t}.zip" \
          "hey-target-${t_ver}-${extra_t}.tar.gz" \
          "hey-target-${t_ver}-${extra_t}.zip"
        do
          cand_sha=$(lookup_expected_sha256 "$t_sums" "$cand")
          if [ -n "$cand_sha" ]; then
            found_cand="$cand"
            found_sha="$cand_sha"
            break
          fi
        done
        if [ -n "$found_cand" ]; then
          say "downloading ${t_base_url}/v${t_ver}/${found_cand}"
          download_file "${t_base_url}/v${t_ver}/${found_cand}" "$t_stage_dir/$found_cand"
          actual_t_sha=$(sha256_file "$t_stage_dir/$found_cand")
          if [ "$actual_t_sha" != "$found_sha" ]; then
            die "SHA-256 checksum mismatch for target archive ${found_cand} (expected ${found_sha}, got ${actual_t_sha})"
          fi
          say "verified target SHA-256 (${found_cand}: ${actual_t_sha})"
        elif [ "$t_req_pq" -eq 1 ]; then
          die "PQ verification failed: SHA256SUMS does not contain an entry for target ${extra_t}"
        fi
      fi
    fi
    IFS=,
  done
  IFS=$t_old_ifs
}

atomic_symlink() {
  target_path=$1
  link_path=$2
  link_dir=$(dirname "$link_path")
  mkdir -p "$link_dir"
  tmp_link="${link_path}.tmp.$$"
  rm -f "$tmp_link"
  ln -s "$target_path" "$tmp_link"
  if mv -fh "$tmp_link" "$link_path" 2>/dev/null; then
    return 0
  fi
  if mv -fT "$tmp_link" "$link_path" 2>/dev/null; then
    return 0
  fi
  rm -f "$tmp_link" "$link_path"
  ln -s "$target_path" "$link_path"
}

existing_non_heyon_hey() {
  prefix_bin=$1
  found=$(command -v hey 2>/dev/null || true)
  [ -n "$found" ] || return 1
  case "$found" in
    "$prefix_bin/hey"|*/.heyon/bin/hey|*/.hey/bin/hey) return 1 ;;
  esac
  if [ -L "$found" ]; then
    tgt=$(readlink "$found" 2>/dev/null || true)
    case "$tgt" in
      *heyon*|*hey-lang*) return 1 ;;
    esac
  fi
  printf '%s\n' "$found"
  return 0
}

detect_shell_rc() {
  home_dir=$1
  user_shell=${SHELL:-}
  case "$user_shell" in
    */zsh)
      printf '%s\n' "$home_dir/.zshrc"
      ;;
    */bash)
      if [ "$(uname -s 2>/dev/null || echo '')" = "Darwin" ] && [ -f "$home_dir/.bash_profile" ]; then
        printf '%s\n' "$home_dir/.bash_profile"
      else
        printf '%s\n' "$home_dir/.bashrc"
      fi
      ;;
    *)
      printf '%s\n' "$home_dir/.profile"
      ;;
  esac
}

update_shell_path() {
  prefix_bin=$1
  rc_file=$(detect_shell_rc "$HOME")
  mkdir -p "$(dirname "$rc_file")"
  touch "$rc_file"
  if grep -F "$prefix_bin" "$rc_file" >/dev/null 2>&1; then
    say "PATH already configured in $rc_file"
    return 0
  fi
  {
    printf '\n# Heyon programming language\n'
    printf 'export PATH="%s:$PATH"\n' "$prefix_bin"
  } >> "$rc_file"
  say "added $prefix_bin to PATH in $rc_file"
}

main() {
  version=""
  prefix="${HOME:-.}/.heyon"
  from_dir=""
  base_url="$HEYON_DEFAULT_BASE_URL"
  targets_csv=""
  trust_root="${HEYON_TRUST_ROOT:-}"
  rotation_file="${HEYON_KEY_ROTATION:-}"
  allow_unsigned=0
  runtime_only=0
  install_alias=1
  modify_path=1

  while [ "$#" -gt 0 ]; do
    case "$1" in
      --version)
        [ "$#" -ge 2 ] || die "--version requires a value"
        version=$2
        shift 2
        ;;
      --version=*)
        version=${1#--version=}
        shift
        ;;
      --prefix)
        [ "$#" -ge 2 ] || die "--prefix requires a value"
        prefix=$2
        shift 2
        ;;
      --prefix=*)
        prefix=${1#--prefix=}
        shift
        ;;
      --from-dir)
        [ "$#" -ge 2 ] || die "--from-dir requires a value"
        from_dir=$2
        shift 2
        ;;
      --from-dir=*)
        from_dir=${1#--from-dir=}
        shift
        ;;
      --base-url)
        [ "$#" -ge 2 ] || die "--base-url requires a value"
        base_url=$2
        shift 2
        ;;
      --base-url=*)
        base_url=${1#--base-url=}
        shift
        ;;
      --trust-root)
        [ "$#" -ge 2 ] || die "--trust-root requires a value"
        trust_root=$2
        shift 2
        ;;
      --trust-root=*)
        trust_root=${1#--trust-root=}
        shift
        ;;
      --rotation)
        [ "$#" -ge 2 ] || die "--rotation requires a value"
        rotation_file=$2
        shift 2
        ;;
      --rotation=*)
        rotation_file=${1#--rotation=}
        shift
        ;;
      --allow-unsigned)
        allow_unsigned=1
        shift
        ;;
      --targets)
        [ "$#" -ge 2 ] || die "--targets requires a value"
        targets_csv=$2
        shift 2
        ;;
      --targets=*)
        targets_csv=${1#--targets=}
        shift
        ;;
      --runtime-only)
        runtime_only=1
        shift
        ;;
      --no-alias)
        install_alias=0
        shift
        ;;
      --no-modify-path)
        modify_path=0
        shift
        ;;
      -h|--help)
        usage
        exit 0
        ;;
      *)
        die "unknown option: $1 (try --help)"
        ;;
    esac
  done

  target=$(detect_target)
  if [ "$runtime_only" -eq 1 ] && [ -n "$targets_csv" ]; then
    die "--targets cannot be combined with --runtime-only"
  fi

  require_pq_sig=0
  if [ -n "$trust_root" ] || [ "${HEYON_REQUIRE_PQ_SIG:-0}" = "1" ]; then
    require_pq_sig=1
  fi
  if [ "$require_pq_sig" -eq 1 ] && [ "$allow_unsigned" -eq 1 ]; then
    die "--allow-unsigned cannot be combined with --trust-root or HEYON_REQUIRE_PQ_SIG=1"
  fi
  if [ "$require_pq_sig" -eq 1 ] && [ -z "$trust_root" ]; then
    die "HEYON_REQUIRE_PQ_SIG=1 requires --trust-root FILE or HEYON_TRUST_ROOT"
  fi

  archive_prefix="heyon"
  if [ -z "$version" ]; then
    if [ -n "$from_dir" ]; then
      matched=""
      for cand in "$from_dir"/heyon-*-"${target}"-slim.tar.gz "$from_dir"/heyon-*-"${target}".tar.gz "$from_dir"/hey-*-"${target}".tar.gz; do
        if [ -f "$cand" ]; then
          matched=$(basename "$cand")
          break
        fi
      done
      if [ -n "$matched" ]; then
        case "$matched" in
          hey-*) archive_prefix="hey"; tmp_v=${matched#hey-} ;;
          *)     archive_prefix="heyon"; tmp_v=${matched#heyon-} ;;
        esac
        tmp_v=${tmp_v%-"${target}"-slim.tar.gz}
        version=${tmp_v%-"${target}".tar.gz}
      else
        version="$HEYON_DEFAULT_VERSION"
      fi
    else
      version="$HEYON_DEFAULT_VERSION"
    fi
  fi

  archive_name="${archive_prefix}-${version}-${target}.tar.gz"
  if [ -n "$from_dir" ]; then
    if [ -f "$from_dir/heyon-${version}-${target}-slim.tar.gz" ]; then
      archive_name="heyon-${version}-${target}-slim.tar.gz"
      archive_prefix="heyon"
    elif [ -f "$from_dir/heyon-${version}-${target}.tar.gz" ]; then
      archive_name="heyon-${version}-${target}.tar.gz"
      archive_prefix="heyon"
    elif [ -f "$from_dir/hey-${version}-${target}.tar.gz" ]; then
      archive_name="hey-${version}-${target}.tar.gz"
      archive_prefix="hey"
    fi
  fi

  tmp_dir=$(mktemp -d "${TMPDIR:-/tmp}/heyon-install.XXXXXX")
  trap 'rm -rf "$tmp_dir"' EXIT HUP INT TERM

  archive_file="$tmp_dir/$archive_name"
  sums_file="$tmp_dir/SHA256SUMS"
  sums_sig_file="$tmp_dir/SHA256SUMS.sig"

  say "installing Heyon v${version} (${target}) into ${prefix}"

  if [ -n "$from_dir" ]; then
    [ -d "$from_dir" ] || die "--from-dir does not exist: $from_dir"
    [ -f "$from_dir/$archive_name" ] || die "archive not found in --from-dir: $from_dir/$archive_name"
    [ -f "$from_dir/SHA256SUMS" ] || die "SHA256SUMS not found in --from-dir: $from_dir/SHA256SUMS"
    cp "$from_dir/$archive_name" "$archive_file"
    cp "$from_dir/SHA256SUMS" "$sums_file"
    if [ "$require_pq_sig" -eq 1 ]; then
      [ -s "$from_dir/SHA256SUMS.sig" ] || die "unsigned-downgrade refused: SHA256SUMS.sig not found in --from-dir: $from_dir"
      cp "$from_dir/SHA256SUMS.sig" "$sums_sig_file"
    fi
  else
    release_url="${base_url}/v${version}"
    say "downloading ${release_url}/${archive_name}"
    download_file "${release_url}/${archive_name}" "$archive_file"
    download_file "${release_url}/SHA256SUMS" "$sums_file"
    if [ "$require_pq_sig" -eq 1 ]; then
      download_file "${release_url}/SHA256SUMS.sig" "$sums_sig_file" \
        || die "unsigned-downgrade refused: failed downloading ${release_url}/SHA256SUMS.sig"
    fi
  fi

  if [ "$require_pq_sig" -eq 1 ]; then
    pq_work_dir="$tmp_dir/pq-verify"
    mkdir -p "$pq_work_dir"
    verify_sums_pq_signature "$sums_file" "$sums_sig_file" "$trust_root" "$rotation_file" "$version" "$pq_work_dir"
  elif [ "$allow_unsigned" -eq 1 ]; then
    say "warning: --allow-unsigned specified; skipping ML-DSA-65 signature verification (SHA-256 only)"
  else
    say "note: no --trust-root provided; verifying SHA-256 only (pass --trust-root FILE or set HEYON_REQUIRE_PQ_SIG=1 to enforce ML-DSA-65)"
  fi

  expected_sha=$(lookup_expected_sha256 "$sums_file" "$archive_name")
  [ -n "$expected_sha" ] || die "SHA256SUMS does not contain an entry for ${archive_name}"
  actual_sha=$(sha256_file "$archive_file")
  if [ "$actual_sha" != "$expected_sha" ]; then
    die "SHA-256 checksum mismatch for ${archive_name} (expected ${expected_sha}, got ${actual_sha})"
  fi
  say "verified SHA-256 (${actual_sha})"

  targets_stage_dir="$tmp_dir/targets"
  if [ -n "$targets_csv" ]; then
    stage_and_verify_extra_targets "$targets_csv" "$version" "$from_dir" "$base_url" "$sums_file" "$require_pq_sig" "$targets_stage_dir"
  fi

  toolchains_dir="$prefix/toolchains"
  mkdir -p "$toolchains_dir" "$prefix/bin"
  stage_dir="$toolchains_dir/.stage.$$"
  rm -rf "$stage_dir"
  mkdir -p "$stage_dir"

  tar -xzf "$archive_file" -C "$stage_dir"

  extracted_root=""
  for cand_root in \
    "$stage_dir/heyon-${version}-${target}" \
    "$stage_dir/heyon-${version}-${target}-slim" \
    "$stage_dir/hey-${version}-${target}" \
    "$stage_dir"
  do
    if [ -x "$cand_root/bin/heyon" ]; then
      extracted_root="$cand_root"
      break
    fi
  done
  [ -n "$extracted_root" ] || die "unexpected archive layout: missing bin/heyon"

  install_dir="$toolchains_dir/$version"
  rm -rf "$install_dir"
  mv "$extracted_root" "$install_dir"
  rm -rf "$stage_dir"

  if [ "$runtime_only" -eq 1 ]; then
    say "pruning dev/IDE/cross-compile tools (--runtime-only mode)"
    rm -f \
      "$install_dir/bin/heyon-package" \
      "$install_dir/bin/heyon-packager" \
      "$install_dir/bin/heyon-install" \
      "$install_dir/bin/heyon-lsp" \
      "$install_dir/bin/heyon-fix" \
      "$install_dir/bin/heyon-explain" \
      "$install_dir/bin/heyon-audit" \
      "$install_dir/bin/heyon-native" \
      "$install_dir/libexec/hey/hey-lsp" \
      "$install_dir/libexec/hey/hey-repl" \
      "$install_dir/libexec/hey/hey-fix" \
      "$install_dir/libexec/hey/hey-explain" \
      "$install_dir/libexec/hey/hey-audit" \
      "$install_dir/libexec/hey/hey-native-gen" \
      "$install_dir/libexec/hey/hey-package" \
      "$install_dir/libexec/hey/hey-packager" \
      "$install_dir/libexec/hey/hey-install"
    if [ -d "$install_dir/lib/hey/targets" ]; then
      for tdir in "$install_dir/lib/hey/targets"/*; do
        [ -e "$tdir" ] || continue
        if [ "$(basename "$tdir")" != "$target" ]; then
          rm -rf "$tdir"
        fi
      done
    fi
    if [ -d "$install_dir/libexec/hey/codegen/stubs" ]; then
      for sdir in "$install_dir/libexec/hey/codegen/stubs"/*; do
        [ -e "$sdir" ] || continue
        if [ "$(basename "$sdir")" != "$target" ]; then
          rm -rf "$sdir"
        fi
      done
    fi
    printf 'runtime-only\n' > "$install_dir/INSTALL_MODE.txt"
  else
    printf 'full-sdk\n' > "$install_dir/INSTALL_MODE.txt"
  fi

  # Clean up legacy pre-toolchains flat ~/.heyon directories (identified by
  # top-level runtime/hey_runtime.h or non-symlink stdlib/Version.hey). Only a
  # dedicated Heyon prefix (basename .heyon or heyon) that is NOT a git checkout
  # is touched: a shared prefix such as /usr/local owns include/, lib/ and docs/
  # for other software, and a git repo root owns its source tree.
  dedicated_prefix=0
  prefix_base="$(basename "${prefix:-/}")"
  case "$prefix_base" in
    .heyon|heyon) dedicated_prefix=1 ;;
  esac
  if [ "$dedicated_prefix" -eq 1 ] && [ ! -e "$prefix/.git" ] && { \
       { [ -d "$prefix/runtime" ] && [ ! -L "$prefix/runtime" ] && [ -f "$prefix/runtime/hey_runtime.h" ]; } || \
       { [ -d "$prefix/stdlib" ] && [ ! -L "$prefix/stdlib" ] && [ -f "$prefix/stdlib/Version.hey" ]; }; \
     }; then
    for stale_entry in runtime stdlib tools specs examples docs build compiler include README.md; do
      if [ -e "$prefix/$stale_entry" ] && [ ! -L "$prefix/$stale_entry" ]; then
        rm -rf "$prefix/$stale_entry"
      fi
    done
    if [ -d "$prefix/lib" ] && [ ! -L "$prefix/lib" ] && [ -d "$prefix/lib/hey" ]; then
      rm -rf "$prefix/lib/hey"
      rmdir "$prefix/lib" 2>/dev/null || true
    fi
    if [ -d "$prefix/libexec" ] && [ ! -L "$prefix/libexec" ] && [ -d "$prefix/libexec/hey" ]; then
      rm -rf "$prefix/libexec/hey" "$prefix/libexec/hey-target-profile" \
        "$prefix/libexec/hey-target-profile.build-cache.json" "$prefix/libexec/heyon-command"
      rmdir "$prefix/libexec" 2>/dev/null || true
    fi
  fi

  atomic_symlink "toolchains/$version" "$prefix/current"
  for top_link in stdlib include compiler tools lib libexec runtime; do
    [ "$dedicated_prefix" -eq 1 ] || break
    [ ! -e "$prefix/.git" ] || break
    if [ -d "$install_dir/$top_link" ]; then
      if [ -L "$prefix/$top_link" ] || [ ! -e "$prefix/$top_link" ]; then
        atomic_symlink "current/$top_link" "$prefix/$top_link"
      fi
    else
      if [ -L "$prefix/$top_link" ]; then
        rm -f "$prefix/$top_link"
      fi
    fi
  done
  if [ "$runtime_only" -eq 1 ]; then
    rm -f \
      "$prefix/bin/heyon-compile" "$prefix/bin/heyon-package" "$prefix/bin/heyon-packager" "$prefix/bin/heyon-install" \
      "$prefix/bin/heyon-lsp" "$prefix/bin/heyon-fix" "$prefix/bin/heyon-audit" "$prefix/bin/heyon-explain" "$prefix/bin/heyon-native"
    atomic_symlink "../current/bin/heyon" "$prefix/bin/heyon"
  else
    atomic_symlink "../current/bin/heyon" "$prefix/bin/heyon"
    for tool in heyon-compile heyon-package heyon-packager heyon-install heyon-lsp heyon-fix heyon-rebrand heyon-audit heyon-explain heyon-native hey-compile hey-package hey-packager hey-install; do
      if [ -x "$install_dir/bin/$tool" ] || [ -L "$install_dir/bin/$tool" ]; then
        atomic_symlink "../current/bin/$tool" "$prefix/bin/$tool"
      fi
    done
  fi

  if [ "$install_alias" -eq 1 ]; then
    if other_hey=$(existing_non_heyon_hey "$prefix/bin"); then
      say "skipping native 'hey' symlink because another 'hey' exists on PATH: $other_hey"
      rm -f "$prefix/bin/hey"
    else
      atomic_symlink "heyon" "$prefix/bin/hey"
    fi
  else
    rm -f "$prefix/bin/hey"
  fi

  if [ -n "$targets_csv" ]; then
    old_ifs=$IFS
    IFS=,
    for raw_t in $targets_csv; do
      IFS=$old_ifs
      extra_t=$(trim_ws "$raw_t")
      if [ -n "$extra_t" ]; then
        staged_pack=""
        for cand in \
          "heyon-target-${version}-${extra_t}.tar.gz" \
          "heyon-target-${version}-${extra_t}.zip" \
          "hey-target-${version}-${extra_t}.tar.gz" \
          "hey-target-${version}-${extra_t}.zip"
        do
          if [ -f "$targets_stage_dir/$cand" ]; then
            staged_pack="$targets_stage_dir/$cand"
            break
          fi
        done
        if [ -n "$staged_pack" ]; then
          "$prefix/bin/heyon" target add "$extra_t" --from-archive "$staged_pack"
        elif [ "$require_pq_sig" -eq 1 ]; then
          die "PQ verification failed: missing verified archive for target ${extra_t}"
        else
          "$prefix/bin/heyon" target add "$extra_t"
        fi
      fi
      IFS=,
    done
    IFS=$old_ifs
  fi

  if [ "$modify_path" -eq 1 ]; then
    update_shell_path "$prefix/bin"
  fi

  say "running heyon doctor"
  "$prefix/bin/heyon" doctor

  say "installation complete: $prefix/bin/heyon"
}

main "$@"
