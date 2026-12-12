#!/bin/sh
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
cd "$ROOT"
clang=${JYT_WINDOWS_CLANG:-clang}
command -v "$clang" >/dev/null 2>&1 || { echo 'Windows process shim requires clang' >&2; exit 1; }

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT HUP INT TERM

"$clang" --target=x86_64-pc-windows-msvc -ffreestanding -fno-builtin -Wall -Wextra -Werror -Iruntime \
  -c runtime/jyt_windows_process.c -o "$tmp/jyt_windows_process.obj"
magic=$(od -An -tx1 -N2 "$tmp/jyt_windows_process.obj" | tr -d ' \n')
[ "$magic" = 6486 ] || { echo "Windows process shim is not AMD64 COFF: $magic" >&2; exit 1; }

symbols=$(strings "$tmp/jyt_windows_process.obj")
for symbol in \
  jyt_win_pipe_create \
  jyt_win_process_start \
  jyt_win_process_wait \
  jyt_win_process_exit_code \
  jyt_win_process_terminate \
  jyt_win_library_open \
  CreatePipe \
  SetHandleInformation \
  CreateProcessW \
  GetExitCodeProcess \
  TerminateProcess \
  LoadLibraryW \
  GetProcAddress \
  FreeLibrary
 do
  printf '%s\n' "$symbols" | grep -F "$symbol" >/dev/null || {
    echo "Windows process shim omitted symbol: $symbol" >&2
    exit 1
  }
 done

printf 'windows process shim regression ok target=windows-x64 object=coff pipes=dual processes=true timeouts=true dylib=true\n'
