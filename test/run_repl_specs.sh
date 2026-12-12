#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
if [ ! -x build/jyt-repl ]; then
  [ -x build/bootstrap ] || { mkdir -p build && "${CC:-cc}" -O2 -std=c11 bootstrap.c -o build/bootstrap; }
  ./build/bootstrap >/dev/null
fi
for input in specs/repl/*.in; do
  [ -e "$input" ] || continue
  expected="${input%.in}.out"
  name="${input#specs/repl/}"
  output="$(mktemp)"
  ./bin/jayotee < "$input" > "$output" 2>&1 || { cat "$output"; rm -f "$output"; exit 1; }
  while IFS= read -r expected_line; do
    [ -z "$expected_line" ] && continue
    if ! grep -F "$expected_line" "$output" >/dev/null; then
      echo "REPL spec failed: $name" >&2
      echo "missing: $expected_line" >&2
      echo "actual output:" >&2
      cat "$output" >&2
      rm -f "$output"
      exit 1
    fi
  done < "$expected"
  rm -f "$output"
  printf 'repl spec %s\n' "$name"
done
