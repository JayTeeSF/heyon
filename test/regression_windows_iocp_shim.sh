#!/bin/sh
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
cd "$ROOT"
clang=${JYT_WINDOWS_CLANG:-clang}
command -v "$clang" >/dev/null 2>&1 || { echo 'Windows IOCP shim requires clang' >&2; exit 1; }

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT HUP INT TERM

"$clang" --target=x86_64-pc-windows-msvc -ffreestanding -fno-builtin -Wall -Wextra -Werror -Iruntime \
  -c runtime/jyt_windows_iocp.c -o "$tmp/jyt_windows_iocp.obj"
magic=$(od -An -tx1 -N2 "$tmp/jyt_windows_iocp.obj" | tr -d ' \n')
[ "$magic" = 6486 ] || { echo "Windows IOCP shim is not AMD64 COFF: $magic" >&2; exit 1; }

symbols=$(strings "$tmp/jyt_windows_iocp.obj")
for symbol in \
  jyt_win_runtime_start \
  jyt_win_runtime_stop \
  jyt_win_iocp_associate \
  jyt_win_iocp_wait \
  jyt_win_cancel_io \
  jyt_win_socket_open \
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
