#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
OUT=build/regression-async-reactor-product-lanes
CACHE="${HEY_COMPILER_BUILD_DIR:-$ROOT/build/selfhost-compiler-cache}"
rm -rf "$OUT"
mkdir -p "$OUT" "$CACHE"
# A missing product compiler is a failure, never a skip.
[ -x "$ROOT/build/hey-selfc" ] || { echo 'async reactor: build/hey-selfc is missing; run make build/hey-selfc' >&2; exit 1; }

for source in \
  specs/language/956_async_readiness_reactor.hey \
  specs/language/957_async_readiness_cancellation.hey \
  specs/language/958_async_readiness_timeout.hey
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

grep -F 'ready' "$OUT/956_async_readiness_reactor.out" >/dev/null
grep -F 'cancelled' "$OUT/957_async_readiness_cancellation.out" >/dev/null
grep -F 'true' "$OUT/958_async_readiness_timeout.out" >/dev/null
printf 'async reactor product compiler lanes regression ok\n'
