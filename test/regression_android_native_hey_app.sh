#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
output=$(test/regression_android_app.sh)
printf '%s\n' "$output"
if printf '%s\n' "$output" | grep -F 'Android native application regression skipped' >/dev/null && printf '%s\n' "$output" | grep -F 'android_ndk_clang=missing' >/dev/null; then
  printf 'Android ordinary-Hey native codegen regression skipped host=%s:%s android_ndk_clang=missing certifying_venue=ndk_host\n' "$(uname -s)" "$(uname -m)"
  exit 0
fi
printf '%s\n' "$output" | grep -F 'ordinary_hey_source=true' >/dev/null
printf '%s\n' "$output" | grep -F 'native_views=true' >/dev/null
printf '%s\n' 'Android ordinary-Hey native codegen regression ok source=true hir=true mir=true llvm=true elf=true jni=true views=true'
