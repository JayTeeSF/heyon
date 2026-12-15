#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
OUT=build/regression-tls-product-lanes
CACHE="${HEY_COMPILER_BUILD_DIR:-$ROOT/build/selfhost-compiler-cache}"
rm -rf "$OUT"
mkdir -p "$OUT" "$CACHE"

# stage0 lane retired: stage 0 deleted -- the `--compiler-backend native-c` host (a pipeline built by stage 0) and its
# MIR byte comparison went with it. The product host emits the MIR and `hey build` (formerly heyc build) builds the
# provider contract, which must answer true. RED: an answer other than true.
[ -x build/hey-selfc ] || { echo 'tls_product_lanes: build/hey-selfc is missing (run make build/hey-selfc)' >&2; exit 1; }
for host in llvm; do
  HEY_COMPILER_BUILD_DIR="$CACHE" \
  ./bin/subcmds/heyon-selfc \
    --emit-mir specs/language/959_tls_provider_and_stream_contract.hey \
    -o "$OUT/$host.mir" >/dev/null
done
test -s "$OUT/llvm.mir"
./bin/heyon build specs/language/959_tls_provider_and_stream_contract.hey -o "$OUT/provider" >/dev/null
"$OUT/provider" > "$OUT/provider.out"
grep -Fx 'true' "$OUT/provider.out" >/dev/null

test/regression_tls_validation.sh
printf 'TLS product compiler lanes regression ok\n'
