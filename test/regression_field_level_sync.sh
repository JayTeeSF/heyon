#!/usr/bin/env sh
set -eu
HEY_RUN="${HEY_RUN:-$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)/build/heyon}"
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT HUP INT TERM
# (`hey build`) are each held to the pinned expected output. A missing product tool fails, never skips.
[ -x "$ROOT/build/hey-selfc" ] || { echo 'field level sync: build/hey-selfc is missing; run make build/hey-selfc' >&2; exit 1; }
expected='field_sync=true'
"$HEY_RUN" test/fixtures/compiler/field_level_sync.hey > "$tmp/interpreter"
./bin/heyon build test/fixtures/compiler/field_level_sync.hey -o "$tmp/llvm" >/dev/null
"$tmp/llvm" > "$tmp/llvm.out"
for output in "$tmp/interpreter" "$tmp/llvm.out"; do
  test "$(cat "$output")" = "$expected"
done
printf '%s\n' 'field level sync regression ok hlc=true same_ms=true descendant=true tombstone=true concurrent_conflict=true deterministic=true independent_fields=true interpreter=true llvm=true stage0=retired'
