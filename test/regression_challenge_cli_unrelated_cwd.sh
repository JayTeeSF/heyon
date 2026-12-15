#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT INT TERM HUP

cp "$ROOT/challenges/run-length/solution.hey" "$TMP/candidate.hey"
(
  cd "$TMP"
  "$ROOT/bin/heyon" challenge list | grep 'Hey challenges: 4 maintained exercises' >/dev/null
  "$ROOT/bin/heyon" challenge check run-length candidate.hey | grep 'challenge check ok slug=run-length' >/dev/null
)

printf '%s\n' 'challenge cli unrelated cwd ok list=true candidate_relative=true'
