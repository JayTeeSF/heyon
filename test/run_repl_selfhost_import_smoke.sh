#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"; cd "$ROOT"
if [ -x build/hey-repl ]; then HEY_REPL="./build/hey-repl"; else HEY_REPL="./bin/heyon"; fi
out_dir="build/repl-selfhost-import-smoke"; rm -rf "$out_dir"; mkdir -p "$out_dir"
cat > "$out_dir/input.in" <<'HEY'
import "stdlib/HeySource.hey"
import "stdlib/HeyTokens.hey"
import "stdlib/HeySyntaxTree.hey"
let src = make_synthetic_source_text_file(0, "<inline>", "program\n  says \"ok\"\nend\n")
let tokens = read_source_file_into_tokens(src)
let tree = HeySyntaxTree.parse_unit_tokens(tokens, 0)
says len(tokens) > 0
says tree != nil
quit
HEY
"$HEY_REPL" --quiet < "$out_dir/input.in" > "$out_dir/out.txt" 2>&1
true_count="$(grep -c '^true$' "$out_dir/out.txt")"
if [ "$true_count" != "2" ]; then cat "$out_dir/out.txt" >&2; exit 1; fi
printf 'repl selfhost import smoke ok\n'
