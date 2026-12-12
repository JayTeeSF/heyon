#!/usr/bin/env sh
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
cd "$ROOT"
for tool in build/jyt-selfc; do
  [ -x "$tool" ] || { echo "compile request: $tool is missing; run make $tool" >&2; exit 1; }
done
out=build/regression-compile-request
rm -rf "$out" && mkdir -p "$out"
./build/jayotee tools/check_compile_request.jyt
JYT_COMPILER_BUILD_DIR="$out/compiler" \
  ./build/jyt-selfc --receipt examples/hello.jyt -o "$out/hello" >"$out/receipt"
grep '^selfhost_emitter_backend=llvm$' "$out/receipt" >/dev/null
grep '^selfhost_output_backend=llvm$' "$out/receipt" >/dev/null
grep '^selfhost_consumer=hey-llvm-text$' "$out/receipt" >/dev/null
grep '^selfhost_hir=hey-hir-' "$out/receipt" >/dev/null
grep '^selfhost_mir=hey-mir-' "$out/receipt" >/dev/null
test -f "$out/hello.build-cache.json"
printf 'compile request regression ok canonical=true selfc=true script=true hir_hash=true mir_hash=true llvm_emitter=true\n'
