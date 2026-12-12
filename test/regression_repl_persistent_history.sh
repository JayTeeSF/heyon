#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
WORK=build/regression-repl-persistent-history
rm -rf "$WORK"
mkdir -p "$WORK/home" "$WORK/project"

printf '%s\n' 'let home_value = 1' 'quit' | HOME="$WORK/home" ./bin/jayotee --quiet >/dev/null
[ -f "$WORK/home/.hey_history" ]
grep -F 'let home_value = 1' "$WORK/home/.hey_history" >/dev/null

printf 'let local_old = 2\n' > "$WORK/project/.hey_history"
(
  cd "$WORK/project"
  printf '%s\n' 'let local_new = 3 # retained without comment' 'quit' | HOME="$ROOT/$WORK/home" "$ROOT/bin/jayotee" --quiet >/dev/null
)
grep -F 'let local_old = 2' "$WORK/project/.hey_history" >/dev/null
grep -F 'let local_new = 3' "$WORK/project/.hey_history" >/dev/null
if grep -F 'retained without comment' "$WORK/project/.hey_history" >/dev/null; then
  echo 'inline comment leaked into persistent history' >&2
  exit 1
fi
if grep -F 'let local_new = 3' "$WORK/home/.hey_history" >/dev/null; then
  echo 'project-local history did not override home history' >&2
  exit 1
fi
printf 'persistent REPL history regression ok\n'
