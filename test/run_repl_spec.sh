#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
spec="$1"
expected="${spec%.in}.out"
mkdir -p build
if [ -x build/jyt-repl ]; then HEY_REPL="./build/jyt-repl"; else HEY_REPL="./bin/jayotee"; fi
actual="build/repl-spec-$(basename "${spec%.in}").actual"
"$HEY_REPL" --quiet < "$spec" > "$actual" 2>&1
diff -u "$expected" "$actual"
