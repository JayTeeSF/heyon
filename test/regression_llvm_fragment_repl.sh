#!/usr/bin/env sh
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
cd "$ROOT"
# A missing product tool is a failure, never a skip and never an implicit build.
for tool in build/hey build/hey; do
  [ -x "$tool" ] || { echo "llvm fragment repl: RED $tool is missing (run make $tool)" >&2; exit 1; }
done
out=build/regression-llvm-fragment-repl
rm -rf "$out"
mkdir -p "$out"
HEY_ROOT="$ROOT" \
  ./build/hey tools/benchmark_llvm_fragment.hey \
    test/fixtures/compiler/repl_llvm_fragment.hey \
    "$out/cache" >"$out/receipt"
grep -F 'llvm fragment benchmark ok compiled=true warm_cache=true backend=llvm compiler_started=false' "$out/receipt" >/dev/null
cat "$out/receipt"
