#!/usr/bin/env bash
set -euo pipefail

ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
TMP="$(mktemp -d "${TMPDIR:-/tmp}/hey-source-installer-inventory.XXXXXX")"
trap 'rm -rf "$TMP"' EXIT INT TERM
OUT="$TMP/source.zip"

HEY_ROOT="$ROOT" "$ROOT/libexec/hey-zip-source" --out "$OUT" >"$TMP/output.txt"

test -s "$OUT"
unzip -tq "$OUT" >/dev/null
unzip -Z1 "$OUT" | grep -Fx 'install.sh' >/dev/null
test ! -e "$OUT.validation"
grep -F "wrote $OUT" "$TMP/output.txt" >/dev/null

echo 'source archive installer inventory regression ok install_sh=true self_validated=true temporary_extract_removed=true'
