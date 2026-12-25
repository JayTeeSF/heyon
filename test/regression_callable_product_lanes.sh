#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
OUT=build/regression-callable-product-lanes
CACHE="${HEY_COMPILER_BUILD_DIR:-$ROOT/build/selfhost-compiler-cache}"
rm -rf "$OUT"
mkdir -p "$OUT" "$CACHE"
# A missing product compiler is a failure, never a skip.
[ -x "$ROOT/build/hey-selfc" ] || { echo 'callable product lanes: build/hey-selfc is missing; run make build/hey-selfc' >&2; exit 1; }

for source in \
  specs/language/950_callable_values_and_dispatch.hey \
  specs/language/951_callable_actor_transport.hey \
  specs/language/952_bound_callable_closure.hey \
  specs/language/955_callable_jobs_payload.hey
do
  base=$(basename "$source" .hey)
  for host in native-c llvm; do
    HEY_COMPILER_BUILD_DIR="$CACHE" \
    ./bin/subcmds/heyon-selfc \
      --emit-mir "$source" \
      -o "$OUT/$base-$host.mir" >/dev/null
  done
  cmp "$OUT/$base-native-c.mir" "$OUT/$base-llvm.mir"
  ./bin/heyon build "$source" -o "$OUT/$base" >/dev/null
  "$OUT/$base" > "$OUT/$base.out" 2> "$OUT/$base.err"
done

grep -F 'callable' "$OUT/950_callable_values_and_dispatch.out" >/dev/null
grep -F 'actor_definition' "$OUT/951_callable_actor_transport.out" >/dev/null
grep -F '42' "$OUT/952_bound_callable_closure.out" >/dev/null
grep -F '42' "$OUT/955_callable_jobs_payload.out" >/dev/null
printf 'callable product compiler lanes regression ok\n'
