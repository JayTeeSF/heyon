#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
OUT=build/regression-callable-product-lanes
CACHE="${JYT_COMPILER_BUILD_DIR:-$ROOT/build/selfhost-compiler-cache}"
rm -rf "$OUT"
mkdir -p "$OUT" "$CACHE"
# A missing product compiler is a failure, never a skip.
[ -x "$ROOT/build/jyt-selfc" ] || { echo 'callable product lanes: build/jyt-selfc is missing; run make build/jyt-selfc' >&2; exit 1; }

for source in \
  specs/language/950_callable_values_and_dispatch.jyt \
  specs/language/951_callable_actor_transport.jyt \
  specs/language/952_bound_callable_closure.jyt \
  specs/language/955_callable_jobs_payload.jyt
do
  base=$(basename "$source" .jyt)
  for host in native-c llvm; do
    JYT_COMPILER_BUILD_DIR="$CACHE" \
    ./bin/subcmds/jayotee-selfc \
      --emit-mir "$source" \
      -o "$OUT/$base-$host.mir" >/dev/null
  done
  cmp "$OUT/$base-native-c.mir" "$OUT/$base-llvm.mir"
  ./bin/jayotee build "$source" -o "$OUT/$base" >/dev/null
  "$OUT/$base" > "$OUT/$base.out" 2> "$OUT/$base.err"
done

grep -F 'callable' "$OUT/950_callable_values_and_dispatch.out" >/dev/null
grep -F 'actor_definition' "$OUT/951_callable_actor_transport.out" >/dev/null
grep -F '42' "$OUT/952_bound_callable_closure.out" >/dev/null
grep -F '42' "$OUT/955_callable_jobs_payload.out" >/dev/null
printf 'callable product compiler lanes regression ok\n'
