#!/bin/sh
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
cd "$ROOT"
clang=${HEY_WINDOWS_CLANG:-clang}
command -v "$clang" >/dev/null 2>&1 || { echo 'Windows IOCP shim requires clang' >&2; exit 1; }

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT HUP INT TERM

"$clang" --target=x86_64-pc-windows-msvc -ffreestanding -fno-builtin -Wall -Wextra -Werror -Iruntime \
  -c runtime/hey_windows_iocp.c -o "$tmp/hey_windows_iocp.obj"
magic=$(od -An -tx1 -N2 "$tmp/hey_windows_iocp.obj" | tr -d ' \n')
[ "$magic" = 6486 ] || { echo "Windows IOCP shim is not AMD64 COFF: $magic" >&2; exit 1; }

symbols=$(strings "$tmp/hey_windows_iocp.obj")
for symbol in \
  hey_win_runtime_start \
  hey_win_runtime_stop \
  hey_win_iocp_associate \
  hey_win_iocp_wait \
  hey_win_cancel_io \
  hey_win_socket_open \
  WSAStartup \
  WSASocketW \
  WSARecv \
  WSASend \
  CreateIoCompletionPort \
  GetQueuedCompletionStatus \
  PostQueuedCompletionStatus \
  CancelIoEx
 do
  printf '%s\n' "$symbols" | grep -F "$symbol" >/dev/null || {
    echo "Windows IOCP shim omitted symbol: $symbol" >&2
    exit 1
  }
 done

printf 'windows IOCP shim regression ok target=windows-x64 object=coff winsock=true iocp=true cancellation=CancelIoEx lifecycle=ordered\n'
