#!/usr/bin/env sh
# A runtime error ends only its own actor (Erlang semantics, Maintainer 2026-10-22): siblings keep running,
# links and monitors see the reason, a supervisor restarts the child, and sends made before the failure are
# delivered. An error in the main program still exits 70. Failed turns release what they held.
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
. ./test/lib/resolved_route.sh
FIX="$ROOT/test/fixtures/actors/containment"
OUT="${BUILD_DIR:-$ROOT/build/gate-actor-failure-containment}"
rm -rf "$OUT"; mkdir -p "$OUT"
bounded() {
  if command -v gtimeout >/dev/null 2>&1; then gtimeout -k 3 60 "$@";
  elif command -v timeout >/dev/null 2>&1; then timeout -k 3 60 "$@";
  else "$@"; fi
}
failures=0
red() { printf 'RED: %s\n' "$*"; failures=$((failures + 1)); }

for src in "$FIX"/*.jyt; do
  name=$(basename "$src" .jyt)
  dir="$OUT/$name"
  if ! resolved_build "$src" "$dir"; then
    red "$name: build refused: $(grep -v '^selfhost_' "$dir/build.log" | head -1)"
    continue
  fi
  set +e
  bounded "$dir/app" >"$dir/out" 2>"$dir/err"
  rc=$?
  set -e
  if [ "$name" = main_error_exits ]; then
    [ "$rc" -eq 1 ] || [ "$rc" -eq 70 ] || { red "$name: exit status $rc, expected 1 or 70 ($(head -1 "$dir/err"))"; continue; }
  else
    [ "$rc" -eq 0 ] || { red "$name: exit status $rc, expected 0 ($(head -1 "$dir/err"))"; continue; }
  fi
  cmp -s "$FIX/$name.expected" "$dir/out" || { red "$name: output differs"; diff "$FIX/$name.expected" "$dir/out" | head -8; continue; }
  printf 'PASS: %s\n' "$name"
done

# Darwin only: everything a failed turn held is released. The one block the runtime keeps for the
# process lifetime is not a per-turn leak, so the count must not grow with the number of failures.
if [ "$(uname -s)" = Darwin ] && [ -x "$OUT/failed_turns_release/app" ]; then
  n=$(leaks --atExit -- "$OUT/failed_turns_release/app" 2>/dev/null | sed -n 's/^Process [0-9]*: \([0-9]*\) leaks\{0,1\} for.*/\1/p' | head -1)
  if [ -z "$n" ]; then red "failed_turns_release: leaks gave no count"
  elif [ "$n" -gt 1 ]; then red "failed_turns_release: $n leaked blocks after 200 failed turns"
  else printf 'PASS: failed_turns_release leaks=%s\n' "$n"; fi
fi

[ "$failures" -eq 0 ] || { printf 'gate_actor_failure_containment: %s RED\n' "$failures"; exit 1; }
printf 'gate_actor_failure_containment: PASS\n'
