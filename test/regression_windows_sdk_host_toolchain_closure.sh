#!/bin/sh
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
cd "$ROOT"

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT HUP INT TERM
llvm="$tmp/llvm"
lld="$tmp/lld"
resource="$llvm/lib/clang/fixture/include"
stage="$tmp/stage"
shim="$tmp/shim/bin"
mkdir -p "$llvm/bin" "$llvm/lib" "$lld/bin" "$lld/lib" "$resource" "$shim"

cat > "$llvm/bin/clang" <<'FIXTURE'
#!/bin/sh
printf 'fixture clang\n'
FIXTURE
cat > "$lld/bin/lld-link" <<'FIXTURE'
#!/bin/sh
printf 'fixture lld-link\n'
FIXTURE
chmod +x "$llvm/bin/clang" "$lld/bin/lld-link"
printf 'llvm runtime\n' > "$llvm/lib/libLLVM-fixture.dylib"
ln -s ../../System/Library/Frameworks/Network.framework/Network "$llvm/lib/libnetwork.dylib"
printf 'lld runtime\n' > "$lld/lib/liblldCOFF-fixture.dylib"
printf 'lld ELF runtime\n' > "$lld/lib/liblldELF-fixture.dylib"
ln -s "../../llvm/bin/clang" "$shim/clang"
ln -s "../../lld/bin/lld-link" "$shim/lld-link"
printf 'resource\n' > "$resource/stddef.h"

output=$(./bin/subcmds/jayotee-stage-host-llvm-toolchain \
  --clang "$shim/clang" \
  --linker "$shim/lld-link" \
  --resource-dir "$resource" \
  --dest "$stage" \
  --host darwin-arm64)

printf '%s\n' "$output" | grep 'relocated_execution=passed' >/dev/null
printf '%s\n' "$output" | grep 'resolved_symlinks=true' >/dev/null
printf '%s\n' "$output" | grep 'lld_runtime_dependencies=2' >/dev/null
test -x "$stage/bin/clang"
test -x "$stage/bin/lld-link"
test -f "$stage/lib/libLLVM-fixture.dylib"
test ! -e "$stage/lib/libnetwork.dylib"
test -f "$stage/lib/liblldCOFF-fixture.dylib"
test -f "$stage/lib/liblldELF-fixture.dylib"
test -f "$stage/lib/clang/fixture/include/stddef.h"

wrapper=bin/subcmds/jayotee-windows-sdk
stage_tool=tools/jyt_windows_sdk_stage.jyt
grep -F 'jayotee-stage-host-llvm-toolchain' "$wrapper" >/dev/null
grep -F -- '--toolchain-lib-root "$tmp/toolchain/lib"' "$wrapper" >/dev/null
grep -F 'codesign --force --sign - "$compiler"' "$wrapper" >/dev/null
grep -F 'env PATH=/nonexistent "$compiler" --version' "$wrapper" >/dev/null
grep -F "host_runtime_closure: 'libexec/jyt/toolchain/lib'" "$stage_tool" >/dev/null
grep -F 'relocated_tool_execution_verified: true' "$stage_tool" >/dev/null

printf 'windows SDK host toolchain closure regression ok darwin_libs=merged symlink_prefixes=resolved lld_elf=present signing=ad-hoc relocated_execution=required\n'
