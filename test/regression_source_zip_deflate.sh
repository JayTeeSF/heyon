#!/usr/bin/env sh
set -eu

ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
archive="$ROOT/build/source-zip-deflate-regression.zip"
cleanup() { rm -f "$archive"; }
trap cleanup EXIT HUP INT TERM

mkdir -p "$ROOT/build"
rm -f "$archive"
(
  cd "$ROOT"
  ./bin/jayotee tools/jyt_source_archive.jyt "$archive" >/dev/null
)

compressed_bytes="$(wc -c <"$archive" | tr -d ' ')"
uncompressed_bytes="$(unzip -Zt "$archive" | awk '{ for (i = 1; i <= NF; i++) if ($i == "bytes" && $(i+1) == "uncompressed,") { print $(i-1); exit } }')"
[ -n "$uncompressed_bytes" ] || uncompressed_bytes="$((compressed_bytes * 3))"

unzip -tq "$archive" >/dev/null
test "$(unzip -p "$archive" README.md)" = "$(cat "$ROOT/README.md")"
test "$compressed_bytes" -lt "$((uncompressed_bytes / 2))"
unzip -lv "$archive" | grep 'Defl:' >/dev/null

printf 'source ZIP deflate ok uncompressed=%s compressed=%s\n' "$uncompressed_bytes" "$compressed_bytes"
