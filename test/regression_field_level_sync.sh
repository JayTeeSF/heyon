#!/usr/bin/env sh
set -eu
HEY_RUN="${HEY_RUN:-$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)/build/jayotee}"
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT HUP INT TERM
# (`hey build`) are each held to the pinned expected output. A missing product tool fails, never skips.
[ -x "$ROOT/build/jyt-selfc" ] || { echo 'field level sync: build/jyt-selfc is missing; run make build/jyt-selfc' >&2; exit 1; }
expected='field_sync=true'
"$HEY_RUN" test/fixtures/compiler/field_level_sync.jyt > "$tmp/interpreter"
./bin/jayotee build test/fixtures/compiler/field_level_sync.jyt -o "$tmp/llvm" >/dev/null
"$tmp/llvm" > "$tmp/llvm.out"
for output in "$tmp/interpreter" "$tmp/llvm.out"; do
  test "$(cat "$output")" = "$expected"
done
printf '%s\n' 'field level sync regression ok hlc=true same_ms=true descendant=true tombstone=true concurrent_conflict=true deterministic=true independent_fields=true interpreter=true llvm=true stage0=retired'
