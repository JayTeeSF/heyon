#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
spec="$1"
expected="${spec%.in}.out"
mkdir -p build
if [ -x build/hey-repl ]; then HEY_REPL="./build/hey-repl"; else HEY_REPL="./bin/heyon"; fi
actual="build/repl-spec-$(basename "${spec%.in}").actual"
"$HEY_REPL" --quiet < "$spec" > "$actual" 2>&1
diff -u "$expected" "$actual"
