#!/bin/sh
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
cd "$ROOT"
clang=${JYT_WINDOWS_CLANG:-clang}
command -v "$clang" >/dev/null 2>&1 || { echo 'Windows platform shim requires clang' >&2; exit 1; }

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT HUP INT TERM

"$clang" \
  --target=x86_64-pc-windows-msvc \
  -ffreestanding -fno-builtin -Wall -Wextra -Werror \
  -Iruntime -c runtime/jyt_windows_platform.c \
  -o "$tmp/jyt_windows_platform.obj"

magic=$(od -An -tx1 -N2 "$tmp/jyt_windows_platform.obj" | tr -d ' \n')
[ "$magic" = 6486 ] || { echo "Windows platform shim is not AMD64 COFF: $magic" >&2; exit 1; }

for symbol in \
  jyt_win_utf8_to_utf16 \
  jyt_win_thread_start \
  jyt_win_mutex_create \
  jyt_win_clock_now \
  jyt_win_executable_path \
  jyt_win_file_open \
  jyt_win_mapping_create \
  jyt_win_virtual_alloc \
  CreateThread \
  CreateFileW \
  CreateFileMappingW
 do
  strings "$tmp/jyt_windows_platform.obj" | grep -F "$symbol" >/dev/null || {
    echo "Windows platform shim omitted symbol: $symbol" >&2
    exit 1
  }
 done

printf 'windows platform shim regression ok target=windows-x64 object=coff path=utf-16 threads=true files=true mappings=true\n'
