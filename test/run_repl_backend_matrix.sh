#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"; cd "$ROOT"
# The REPL lane and the product compiled lane (`bin/jayotee build`) must each print the expected transcript.
# stage0 lane retired: stage 0 deleted. The old loop over `heyc --backends` (self-hosted, llvm, native-c, each built with
# `heyc build --backend`) and its "exactly 3 selectable public backends" count tested stage 0's backend table; the
# product has one compiler and no --backend option.
# RED: a planted wrong transcript must differ from the compiled output.
[ -x build/jyt-selfc ] || { echo "repl backend matrix: RED build/jyt-selfc is missing (run make build/jyt-selfc)" >&2; exit 1; }
if [ -x build/jyt-repl ]; then HEY_REPL="./build/jyt-repl"; else HEY_REPL="./bin/jayotee"; fi
out_dir="build/repl-backend-matrix"; rm -rf "$out_dir"; mkdir -p "$out_dir"
program="$out_dir/repl_backend_supported_subset.jyt"
cat > "$program" <<'HEY'
program
  says "Hello, Ada"
  let i = 0
  while i < 3
    says i
    set i = i + 1
  end
  if i == 3
    says "done"
  else
    says "bad"
  end
end
HEY
cat > "$out_dir/compiled.expected" <<'OUT'
Hello, Ada
0
1
2
done
OUT
cat > "$out_dir/repl_backend_supported_subset.in" <<'HEY'
program
  says "Hello, Ada"
  let i = 0
  while i < 3
    says i
    set i = i + 1
  end
  if i == 3
    says "done"
  else
    says "bad"
  end
end
quit
HEY
cp "$out_dir/compiled.expected" "$out_dir/repl.expected"
"$HEY_REPL" --quiet < "$out_dir/repl_backend_supported_subset.in" > "$out_dir/repl.out" 2>&1; diff -u "$out_dir/repl.expected" "$out_dir/repl.out"
app="$out_dir/product-app"
output="$out_dir/product.out"
./bin/jayotee build "$program" -o "$app" >/dev/null
"$app" > "$output" 2>&1
diff -u "$out_dir/compiled.expected" "$output"
sed 's/^done$/bad/' "$out_dir/compiled.expected" > "$out_dir/planted.expected"
if cmp -s "$out_dir/planted.expected" "$output"; then
  echo "repl backend matrix: RED control matched a planted wrong transcript" >&2
  exit 1
fi
printf 'repl backend matrix ok lanes=repl,product built_by=bin/jayotee build\n'
