#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"; cd "$ROOT"
if [ -x build/jyt-repl ]; then HEY_REPL="./build/jyt-repl"; else HEY_REPL="./bin/jayotee"; fi
out_dir="build/repl-selfhost-import-smoke"; rm -rf "$out_dir"; mkdir -p "$out_dir"
cat > "$out_dir/input.in" <<'HEY'
import "stdlib/JytSource.jyt"
import "stdlib/JytTokens.jyt"
import "stdlib/JytSyntaxTree.jyt"
let src = make_synthetic_source_text_file(0, "<inline>", "program\n  says \"ok\"\nend\n")
let tokens = read_source_file_into_tokens(src)
let tree = JytSyntaxTree.parse_unit_tokens(tokens, 0)
says len(tokens) > 0
says tree != nil
quit
HEY
"$HEY_REPL" --quiet < "$out_dir/input.in" > "$out_dir/out.txt" 2>&1
true_count="$(grep -c '^true$' "$out_dir/out.txt")"
if [ "$true_count" != "2" ]; then cat "$out_dir/out.txt" >&2; exit 1; fi
printf 'repl selfhost import smoke ok\n'
