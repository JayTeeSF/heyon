#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT HUP INT TERM
cache="$work/cache"
source="$work/cached-llvm.hey"
cp "$ROOT/test/fixtures/compiler/shebang_cached_llvm.hey" "$source"
chmod +x "$source"

run_source() {
  PATH="$ROOT/bin:$PATH" \
  HEY_ROOT="$ROOT" \
  HEY_RUN_CACHE_DIR="$cache" \
  HEY_RUN_TRACE=1 \
    "$source"
}

run_source > "$work/first.out" 2> "$work/first.err"
printf 'llvm-ok\n' > "$work/expected"
cmp "$work/expected" "$work/first.out"
grep -F 'cache=miss' "$work/first.err" >/dev/null
grep -F 'cache=published backend=llvm' "$work/first.err" >/dev/null
if grep -F 'native-c' "$work/first.err" >/dev/null
then
  echo 'source execution mentioned native-C' >&2
  exit 1
fi
if grep -Fqx 'nil' "$work/first.out"
then
  echo 'first shebang run leaked nil' >&2
  exit 1
fi

receipt="$(find "$cache" -mindepth 2 -maxdepth 2 -type f -name backend.txt -print | head -1)"
app="$(find "$cache" -mindepth 2 -maxdepth 2 -type f -name program -print | head -1)"
test -n "$receipt"
test -n "$app"
test -x "$app"
test "$(cat "$receipt")" = 'llvm'

run_source > "$work/second.out" 2> "$work/second.err"
cmp "$work/expected" "$work/second.out"
grep -F 'cache=hit backend=llvm' "$work/second.err" >/dev/null
if grep -F 'cache=miss' "$work/second.err" >/dev/null
then
  echo 'cache hit unexpectedly recompiled the application' >&2
  exit 1
fi

invalid="$work/invalid.hey"
cat > "$invalid" <<'HEY'
#!/usr/bin/env hey
program
  let broken =
end
HEY
chmod +x "$invalid"
if PATH="$ROOT/bin:$PATH" HEY_ROOT="$ROOT" HEY_RUN_CACHE_DIR="$cache" "$invalid" > "$work/invalid.out" 2> "$work/invalid.err"
then
  echo 'invalid source unexpectedly compiled' >&2
  exit 1
fi
if grep -F 'native-c' "$work/invalid.err" >/dev/null
then
  echo 'invalid source attempted a native-C path' >&2
  exit 1
fi
test "$(find "$cache" -mindepth 2 -maxdepth 2 -type f -name backend.txt -print | wc -l | tr -d ' ')" = '1'

unrelated_source="$work/shebang-unrelated-cwd.hey"
unrelated_cache="$work/unrelated-cache"
unrelated_cwd="$work/unrelated-cwd"
cp "$ROOT/test/fixtures/compiler/shebang_unrelated_cwd.hey" "$unrelated_source"
chmod +x "$unrelated_source"
mkdir -p "$unrelated_cwd"
(
  cd "$unrelated_cwd"
  PATH="$ROOT/bin:$PATH" \
  HEY_ROOT="$ROOT" \
  HEY_STDLIB_PATH="$ROOT/stdlib" \
  HEY_RUN_CACHE_DIR="$unrelated_cache" \
  HEY_RUN_TRACE=1 \
    "$unrelated_source" > "$work/unrelated.out" 2> "$work/unrelated.err"
)
printf '42\n' > "$work/unrelated.expected"
cmp "$work/unrelated.expected" "$work/unrelated.out"
grep -F 'cache=published backend=llvm' "$work/unrelated.err" >/dev/null

printf 'shebang cached LLVM regression ok first_miss=true second_hit=true backend=llvm nil_echo=false native_c=false unrelated_cwd=true stdlib=resolved\n'
