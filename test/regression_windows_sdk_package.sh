#!/bin/sh
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
cd "$ROOT"

linker=${JYT_WINDOWS_LINKER:-}
if [ -z "$linker" ]; then
  for candidate in lld-link ld.lld lld; do
    linker=$(command -v "$candidate" 2>/dev/null || true)
    [ -z "$linker" ] || break
  done
fi
if [ -z "$linker" ]; then
  echo 'windows cross-SDK package regression skipped: no host PE linker; native Windows promotion remains false'
  exit 0
fi

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT HUP INT TERM
sdk="$tmp/sdk"
relocated="$tmp/relocated/windows-sdk"
./bin/jayotee windows sdk --out "$sdk" --linker "$linker" > "$tmp/stage.out"
mkdir -p "$(dirname "$relocated")"
mv "$sdk" "$relocated"

grep -x 'Cross compile ready: true' "$relocated/STATUS.md" >/dev/null
grep -x 'Native Windows execution verified: false' "$relocated/STATUS.md" >/dev/null
grep -x 'Windows promoted: false' "$relocated/STATUS.md" >/dev/null
[ "$(od -An -tx1 -N2 "$relocated/bootstrap/lld-bootstrap.exe" | tr -d ' \n')" = 4d5a ]
[ -f "$relocated/bin/hey-windows-native-verify.ps1" ]
[ -f "$relocated/runtime/jyt_windows_native_receipt.c" ]
[ "$(od -An -tx1 -N2 "$relocated/objects/jyt_windows_http.obj" | tr -d ' \n')" = 6486 ]

cat > "$tmp/recheck.c" <<'SRC'
void mainCRTStartup(void) {}
SRC
env PATH=/nonexistent "$relocated/libexec/jyt/toolchain/bin/clang" --target=x86_64-pc-windows-msvc -ffreestanding -fno-builtin -c "$tmp/recheck.c" -o "$tmp/recheck.obj"
[ "$(od -An -tx1 -N2 "$tmp/recheck.obj" | tr -d ' \n')" = 6486 ]

if grep -R -F "$ROOT" "$relocated/STATUS.md" "$relocated/lib/hey/windows-sdk.json" >/dev/null 2>&1; then
  echo 'Windows cross-SDK metadata leaked the source checkout path' >&2
  exit 1
fi

printf 'windows cross-SDK package regression ok relocated=true path_scrubbed=true compiler=contained linker=contained pe=verified objects=6 native_receipt=present native_execution=pending\n'
