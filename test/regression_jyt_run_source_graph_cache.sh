#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
OUT=build/regression-hey-run-source-graph-cache
rm -rf "$OUT"
mkdir -p "$OUT/project" "$OUT/run-cache" "$OUT/parser-cache" "$OUT/source-index-cache"

cat > "$OUT/project/dependency.jyt" <<'HEY'
module CacheDependency
  fn value()
    return 'one'
  end
end
HEY
cat > "$OUT/project/first.jyt" <<'HEY'
#!/usr/bin/env hey
import './dependency.jyt'
program
  says CacheDependency.value()
end
HEY
cp "$OUT/project/first.jyt" "$OUT/project/second.jyt"
chmod 0755 "$OUT/project/first.jyt" "$OUT/project/second.jyt"

run_script() {
  label="$1"
  script="$2"
  JYT_ROOT="$ROOT" \
  JYT_RUN_CACHE_DIR="$OUT/run-cache" \
  JYT_PARSER_CACHE_DIR="$OUT/parser-cache" \
  JYT_SOURCE_INDEX_CACHE_DIR="$OUT/source-index-cache" \
  JYT_RUN_TRACE=1 \
  "$ROOT/build/jayotee" "$script" > "$OUT/$label.out" 2> "$OUT/$label.err"
}

run_script first-v1 "$OUT/project/first.jyt"
run_script second-v1 "$OUT/project/second.jyt"

test "$(cat "$OUT/first-v1.out")" = one
test "$(cat "$OUT/second-v1.out")" = one
first_key="$(sed -n 's/.*cache=miss key=//p' "$OUT/first-v1.err")"
second_key="$(sed -n 's/.*cache=miss key=//p' "$OUT/second-v1.err")"
test -n "$first_key"
test -n "$second_key"
test "$first_key" != "$second_key"

sed 's/return '\''one'\''/return '\''two'\''/' "$OUT/project/dependency.jyt" > "$OUT/project/dependency.next"
mv "$OUT/project/dependency.next" "$OUT/project/dependency.jyt"
run_script first-v2 "$OUT/project/first.jyt"
test "$(cat "$OUT/first-v2.out")" = two
third_key="$(sed -n 's/.*cache=miss key=//p' "$OUT/first-v2.err")"
test -n "$third_key"
test "$third_key" != "$first_key"

run_script first-hit "$OUT/project/first.jyt"
grep -F 'index=hit key=' "$OUT/first-hit.err" >/dev/null
grep -F 'cache=hit backend=llvm key=' "$OUT/first-hit.err" >/dev/null

test "$(find "$OUT/run-cache" -type f -name '*.build-cache.json' | wc -l | tr -d ' ')" -ge 3
test "$(find "$OUT/source-index-cache" -maxdepth 1 -type f -name '*.json' | wc -l | tr -d ' ')" -ge 2

printf '%s\n' 'Hey run source-graph cache regression ok script_paths_distinct=true dependency_change_invalidates=true cache_hit=true parser_graph=true llvm=true'
