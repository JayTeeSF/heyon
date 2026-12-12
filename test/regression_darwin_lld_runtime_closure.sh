#!/bin/sh
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
cd "$ROOT"

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT HUP INT TERM
llvm=$tmp/llvm
lld=$tmp/lld
resource=$llvm/lib/clang/fixture/include
stage=$tmp/stage
mkdir -p "$llvm/bin" "$llvm/lib" "$lld/bin" "$lld/lib" "$resource"

cat > "$llvm/bin/clang" <<'SH'
#!/bin/sh
printf 'fixture clang\n'
SH
cat > "$lld/bin/ld64.lld" <<'SH'
#!/bin/sh
printf 'fixture ld64.lld\n'
SH
chmod +x "$llvm/bin/clang" "$lld/bin/ld64.lld"
printf 'llvm-runtime\n' > "$llvm/lib/libLLVM-fixture.dylib"
printf 'lld-runtime\n' > "$lld/lib/liblldELF.dylib"
printf 'resource\n' > "$resource/stddef.h"

output=$(./bin/subcmds/jayotee-stage-darwin-toolchain \
  --clang "$llvm/bin/clang" \
  --lld "$lld/bin/ld64.lld" \
  --resource-dir "$resource" \
  --dest "$stage" \
  --llvm-prefix "$llvm")

printf '%s\n' "$output" | grep 'lld_runtime_source=true' >/dev/null
test -x "$stage/bin/clang"
test -x "$stage/bin/ld64.lld"
test -f "$stage/lib/libLLVM-fixture.dylib"
test -f "$stage/lib/liblldELF.dylib"
test -f "$stage/lib/clang/fixture/include/stddef.h"

printf 'darwin lld runtime closure regression ok separate_prefix=true merged_libs=true relocated_linker_dependency=true\n'
