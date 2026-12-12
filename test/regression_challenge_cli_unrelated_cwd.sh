#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT INT TERM HUP

cp "$ROOT/challenges/run-length/solution.jyt" "$TMP/candidate.jyt"
(
  cd "$TMP"
  "$ROOT/bin/jayotee" challenge list | grep 'Hey challenges: 4 maintained exercises' >/dev/null
  "$ROOT/bin/jayotee" challenge check run-length candidate.jyt | grep 'challenge check ok slug=run-length' >/dev/null
)

printf '%s\n' 'challenge cli unrelated cwd ok list=true candidate_relative=true'
