#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
TMP="${TMPDIR:-/tmp}/hey-tour-$$"
trap 'rm -rf "$TMP"' EXIT HUP INT TERM
mkdir -p "$TMP"
cd "$TMP"

list="$($ROOT/bin/jayotee tour list)"
printf '%s\n' "$list" | grep 'Tour of Hey: 8 executable lessons' >/dev/null
printf '%s\n' "$list" | grep '08  web' >/dev/null

verify="$($ROOT/bin/jayotee tour verify)"
printf '%s\n' "$verify" | grep 'tour verify ok lessons=8' >/dev/null
printf '%s\n' "$verify" | grep 'PASS: tour web routes remain ordinary callables' >/dev/null

printf '%s\n' 'executable tour ok cwd=unrelated lessons=8'
