#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
TMP=$(mktemp -d "${TMPDIR:-/tmp}/hey-case-index-regression.XXXXXX")
trap 'rm -rf "$TMP"' EXIT HUP INT TERM
REPO="$TMP/repo"
mkdir -p "$REPO/stdlib"
git -C "$REPO" init -q
git -C "$REPO" config user.name 'Hey Regression'
git -C "$REPO" config user.email 'hey-regression@example.invalid'
git -C "$REPO" config core.ignorecase true
printf '%s\n' old-collections > "$REPO/stdlib/collections.jyt"
printf '%s\n' old-version > "$REPO/stdlib/version.jyt"
git -C "$REPO" add -A
git -C "$REPO" commit -qm base

# Case-only canonical replacements on a case-insensitive checkout: the temporary hop is required on macOS.
mv "$REPO/stdlib/collections.jyt" "$REPO/stdlib/.collections.case-hop"
mv "$REPO/stdlib/.collections.case-hop" "$REPO/stdlib/Collections.jyt"
mv "$REPO/stdlib/version.jyt" "$REPO/stdlib/.version.case-hop"
mv "$REPO/stdlib/.version.case-hop" "$REPO/stdlib/Version.jyt"
printf '%s\n' new-collections > "$REPO/stdlib/Collections.jyt"
printf '%s\n' new-version > "$REPO/stdlib/Version.jyt"

git -C "$REPO" add -A
if git -C "$REPO" ls-files | grep -Fqx 'stdlib/Collections.jyt'; then
  echo 'regression setup did not reproduce the core.ignorecase staging failure' >&2
  exit 1
fi

"$ROOT/libexec/jyt-normalize-canonical-module-index" "$REPO" >/dev/null
paths="$TMP/paths.txt"
git -C "$REPO" ls-files | LC_ALL=C sort > "$paths"
grep -Fqx 'stdlib/Collections.jyt' "$paths"
grep -Fqx 'stdlib/Version.jyt' "$paths"
! grep -Fqx 'stdlib/collections.jyt' "$paths"
! grep -Fqx 'stdlib/version.jyt' "$paths"
git -C "$REPO" commit -qm canonical-case
test -z "$(git -C "$REPO" status --porcelain=v1)"

# Idempotence matters because checkpoint and release paths may both normalize.
"$ROOT/libexec/jyt-normalize-canonical-module-index" "$REPO" >/dev/null
test -z "$(git -C "$REPO" status --porcelain=v1)"

printf '%s\n' 'canonical module Git index case regression ok core_ignorecase=true explicit_index_rewrite=true commit_clean=true'
