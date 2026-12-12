#!/bin/sh
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
cd "$ROOT"
for token in \
  'windows native runtime receipt ok' \
  'platform=true' \
  'process_child=true' \
  'files=true' \
  'mappings=true' \
  'threads=true' \
  'iocp=true' \
  'winhttp=true' \
  'system_trust=true'; do
  grep -F "$token" runtime/hey_windows_native_receipt.c >/dev/null
done
grep -F 'clang-cl.exe' tools/windows/jyt-windows-native-verify.ps1 >/dev/null
grep -F '@("kernel32", "ws2_32")' tools/windows/jyt-windows-native-verify.ps1 >/dev/null
if grep -F 'winhttp.lib' tools/windows/jyt-windows-native-verify.ps1 >/dev/null; then
  echo 'WinHTTP is dynamically loaded and must not be linked as an unused import library' >&2
  exit 1
fi
grep -F 'Invoke-HeyLoggedNative -Stage "compile-process-child"' tools/windows/jyt-windows-native-verify.ps1 >/dev/null
grep -F 'Invoke-HeyLoggedNative -Stage "execute-process-child"' tools/windows/jyt-windows-native-verify.ps1 >/dev/null
grep -F 'test/fixtures/process/exit_zero_child.c' tools/windows/jyt-windows-native-verify.ps1 >/dev/null
grep -F 'Invoke-HeyLoggedNative -Stage "compile-native-receipt"' tools/windows/jyt-windows-native-verify.ps1 >/dev/null
grep -F 'Invoke-HeyLoggedNative -Stage "execute-native-receipt"' tools/windows/jyt-windows-native-verify.ps1 >/dev/null
printf 'windows native receipt contract ok compile=true execute=true generated_child=true platform=true process=true files=true mappings=true threads=true iocp=true winhttp=true trust=system winhttp_link=dynamically-loaded\n'
