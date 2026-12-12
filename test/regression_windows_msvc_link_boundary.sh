#!/bin/sh
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
cd "$ROOT"

verifier=tools/windows/jyt-windows-native-verify.ps1

grep -F '@("/Fe:$Output", "/link") + $linkLibraries' "$verifier" >/dev/null
for library in kernel32 ws2_32; do
  grep -F "$library" "$verifier" >/dev/null
done
if grep -F 'winhttp.lib' "$verifier" >/dev/null; then
  echo 'WinHTTP import library is linked even though the runtime resolves WinHTTP dynamically' >&2
  exit 1
fi
if grep -F '@("/Fe:$Output") + $linkLibraries' "$verifier" >/dev/null; then
  echo 'MSVC libraries still appear before the /link driver boundary' >&2
  exit 1
fi
printf 'windows MSVC link-boundary regression ok driver=cl-or-clang-cl link_boundary=true system_libraries=2 winhttp=dynamically-loaded\n'
