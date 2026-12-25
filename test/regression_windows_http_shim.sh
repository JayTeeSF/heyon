#!/bin/sh
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
cd "$ROOT"
clang=${HEY_WINDOWS_CLANG:-clang}
command -v "$clang" >/dev/null 2>&1 || { echo 'Windows HTTP shim requires clang' >&2; exit 1; }

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT HUP INT TERM

for unit in process iocp http managed
do
  "$clang" --target=x86_64-pc-windows-msvc -ffreestanding -fno-builtin -Wall -Wextra -Werror -Iruntime \
    -c "runtime/hey_windows_${unit}.c" -o "$tmp/${unit}.obj"
  magic=$(od -An -tx1 -N2 "$tmp/${unit}.obj" | tr -d ' \n')
  [ "$magic" = 6486 ] || { echo "Windows ${unit} shim is not AMD64 COFF: $magic" >&2; exit 1; }
done

http_symbols=$(strings "$tmp/http.obj")
for symbol in \
  hey_win_http_start \
  hey_win_http_open \
  hey_win_http_set_callback \
  hey_win_http_send \
  hey_win_http_receive \
  hey_win_http_read \
  hey_win_http_cancel \
  WinHttpOpen \
  WinHttpSetTimeouts \
  WinHttpConnect \
  WinHttpOpenRequest \
  WinHttpSendRequest \
  WinHttpReceiveResponse \
  WinHttpReadData \
  WinHttpSetStatusCallback \
  WinHttpCloseHandle
 do
  printf '%s\n' "$http_symbols" | grep -F "$symbol" >/dev/null || {
    echo "Windows HTTP shim omitted symbol: $symbol" >&2
    exit 1
  }
 done

managed_symbols=$(strings "$tmp/managed.obj")
for symbol in hey_win_managed_runtime_start hey_win_managed_runtime_stop hey_win_http_stop hey_win_runtime_stop
 do
  printf '%s\n' "$managed_symbols" | grep -F "$symbol" >/dev/null || {
    echo "Windows managed runtime omitted symbol: $symbol" >&2
    exit 1
  }
 done

if grep -E 'SECURITY_FLAG_IGNORE|IGNORE_CERT|CERT_CN_INVALID|CERT_DATE_INVALID' runtime/hey_windows_http.c >/dev/null 2>&1
then
  echo 'Windows HTTP shim disables validating TLS' >&2
  exit 1
fi

printf 'windows HTTP/TLS shim regression ok target=windows-x64 object=coff transport=WinHTTP trust=system async=true streaming=true lifecycle=managed\n'
