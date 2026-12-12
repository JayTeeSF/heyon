#!/bin/sh
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
cd "$ROOT"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT HUP INT TERM
./bin/jayotee mobile ios native-app \
  --source examples/mobile/native_ios_app.jyt \
  --out "$tmp/app" \
  --plan-only > "$tmp/out"
grep -F 'native_hey_codegen=true' "$tmp/out" >/dev/null
test -f "$tmp/app/src/app.ll"
test -f "$tmp/app/objects/app-simulator.o"
file "$tmp/app/objects/app-simulator.o" | grep -F 'Mach-O 64-bit' >/dev/null
# The native query checked the caller ABI; the glue transports its symbols.
{
  IFS= read -r manifest_symbol
  IFS= read -r action_symbol
  if IFS= read -r unexpected_symbol; then exit 1; fi
} < "$tmp/app/src/app.host-symbols"
test -n "$manifest_symbol"
test -n "$action_symbol"
grep -F "define ptr @$manifest_symbol()" "$tmp/app/src/app.ll" >/dev/null
grep -F "define ptr @$action_symbol(ptr " "$tmp/app/src/app.ll" >/dev/null
grep -F "extern JytValue *$manifest_symbol(void);" "$tmp/app/src/main.m" >/dev/null
grep -F 'UINavigationController' "$tmp/app/src/main.m" >/dev/null
grep -F '"native_hey_codegen":true' "$tmp/app/receipt.json" >/dev/null
grep -F '"app_store_architecture":"native"' "$tmp/app/receipt.json" >/dev/null
printf 'iOS native app regression ok ordinary_hey_source=true hir=true mir=true direct_llvm=true mach_o=true uikit=true native_callback=true\n'
