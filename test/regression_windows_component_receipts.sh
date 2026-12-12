#!/bin/sh
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
cd "$ROOT"

source_file=runtime/jyt_windows_component_receipt.c
verifier=tools/windows/jyt-windows-native-verify.ps1
bundle=tools/jyt_windows_test_bundle.jyt
for path in "$source_file" "$verifier" "$bundle"; do test -f "$path"; done

for component in CONTROL PLATFORM PROCESS IOCP HTTP MANAGED; do
  grep -F "JYT_WINDOWS_COMPONENT_$component" "$source_file" >/dev/null
done

# Assert the DECLARATIONS, not interpolated stage names: the verifier executes the array in declaration order.
last=0
for component in control platform process iocp http managed; do
  line=$(grep -nF "Name = \"$component\"" "$verifier" | head -1 | cut -d: -f1)
  test -n "$line"
  if [ "$line" -le "$last" ]; then
    echo "Windows component declaration order is not monotonic at $component" >&2
    exit 1
  fi
  last=$line
done
loop_line=$(grep -nF 'foreach ($component in $components)' "$verifier" | head -1 | cut -d: -f1)
aggregate_line=$(grep -nF '$exeBuild = Join-Path $Out "hey-windows-native-receipt.exe"' "$verifier" | head -1 | cut -d: -f1)
test -n "$loop_line"
test -n "$aggregate_line"
test "$loop_line" -gt "$last"
test "$aggregate_line" -gt "$loop_line"
grep -F 'Invoke-HeyLoggedNative -Stage "execute-component-$name"' "$verifier" >/dev/null
grep -F 'compile-process-child' "$verifier" >/dev/null
grep -F 'execute-process-child' "$verifier" >/dev/null
grep -F '$componentRunArguments = @($processChild)' "$verifier" >/dev/null
grep -F 'run_generated_child(argv[1])' "$source_file" >/dev/null
grep -F 'Invoke-HeyLoggedNative -Stage "execute-native-receipt"' "$verifier" >/dev/null

grep -F 'windows-native-component-evidence.txt' "$verifier" >/dev/null
grep -F 'components=control,platform,process,iocp,http,managed' "$verifier" >/dev/null
grep -F 'blocked_component=$($Matches[1])' "$verifier" >/dev/null
grep -F 'component=$name status=blocked' "$verifier" >/dev/null
grep -F 'component=aggregate status=blocked' "$verifier" >/dev/null
grep -F "'runtime/jyt_windows_component_receipt.c'" "$bundle" >/dev/null

aggregate=$(awk '/\$sources = @\(/,/^\)/ { print }' "$verifier")
if printf '%s\n' "$aggregate" | grep -F 'jyt_windows_managed.c' >/dev/null; then
  echo 'aggregate native receipt still links the separately tested unused managed object' >&2
  exit 1
fi
if grep -F 'winhttp.lib' "$verifier" >/dev/null; then
  echo 'Windows verifier links WinHTTP despite runtime dynamic loading' >&2
  exit 1
fi

clang_path=${JYT_WINDOWS_CLANG:-$(command -v clang 2>/dev/null || true)}
if [ -n "$clang_path" ] && [ -x "$clang_path" ]; then
  tmp=$(mktemp -d)
  trap 'rm -rf "$tmp"' EXIT HUP INT TERM
  for component in CONTROL PLATFORM PROCESS IOCP HTTP MANAGED; do
    "$clang_path" --target=x86_64-pc-windows-msvc -ffreestanding -fno-builtin -Wall -Wextra -Werror \
      -D_WIN32 -D"JYT_WINDOWS_COMPONENT_$component=1" -Iruntime -c "$source_file" -o "$tmp/$component.obj"
    test -s "$tmp/$component.obj"
  done
fi

printf 'windows component receipt regression ok components=6 order=least-to-most generated_child=true aggregate=lean winhttp=dynamically-loaded\n'
