#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT HUP INT TERM
project="$work/project"
cache="$work/cache"
mkdir -p \
  "$project/packages/hey_android/0.1.0/docs/humans" \
  "$project/packages/hey_web/0.1.2/docs"
printf 'android docs\n' > "$project/packages/hey_android/0.1.0/docs/README.md"
printf 'human docs\n' > "$project/packages/hey_android/0.1.0/docs/humans/a.md"
printf 'web docs\n' > "$project/packages/hey_web/0.1.2/docs/index.html"
cp "$ROOT/test/fixtures/compiler/package_index_llvm.hey" "$project/generate-index.hey"
chmod +x "$project/generate-index.hey"

cat > "$work/expected" <<'OUT'
Generated ./packages/index.html
hey_android/0.1.0/docs/
hey_android/0.1.0/docs/README.md
hey_android/0.1.0/docs/humans/a.md
hey_web/0.1.2/docs/
hey_web/0.1.2/docs/index.html
OUT

run_index() {
  (
    cd "$project"
    PATH="$ROOT/bin:$PATH" \
    HEY_ROOT="$ROOT" \
    HEY_STDLIB_PATH="$ROOT/stdlib" \
    HEY_RUN_CACHE_DIR="$cache" \
    HEY_RUN_TRACE=1 \
      ./generate-index.hey
  )
}

run_index > "$work/first.out" 2> "$work/first.err"
cmp "$work/expected" "$work/first.out"
grep -F 'cache=miss' "$work/first.err" >/dev/null
grep -F 'cache=published backend=llvm' "$work/first.err" >/dev/null
if grep -F 'native-c' "$work/first.err" >/dev/null
then
  echo 'package-index source execution mentioned native-C' >&2
  exit 1
fi

grep -F '<p>Generated ' "$project/packages/index.html" >/dev/null
grep -F '2026-07-17T00:00:00Z</p>' "$project/packages/index.html" >/dev/null
for link in \
  'hey_android/0.1.0/docs/' \
  'hey_android/0.1.0/docs/README.md' \
  'hey_android/0.1.0/docs/humans/a.md' \
  'hey_web/0.1.2/docs/' \
  'hey_web/0.1.2/docs/index.html'
do
  grep -F "href=\"$link\"" "$project/packages/index.html" >/dev/null
done

run_index > "$work/second.out" 2> "$work/second.err"
cmp "$work/expected" "$work/second.out"
grep -F 'cache=hit backend=llvm' "$work/second.err" >/dev/null
if grep -F 'cache=miss' "$work/second.err" >/dev/null
then
  echo 'package-index cache hit unexpectedly rebuilt' >&2
  exit 1
fi
receipt="$(find "$cache" -mindepth 2 -maxdepth 2 -type f -name backend.txt -print | head -1)"
test -n "$receipt"
test "$(cat "$receipt")" = llvm

printf 'package index LLVM regression ok first_miss=true second_hit=true backend=llvm links=5 atomic=true\n'
