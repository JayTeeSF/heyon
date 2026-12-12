#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
FOREIGN="${TMPDIR:-/tmp}/hey-lang-foreign-checkout-$$"
trap 'rm -rf "$FOREIGN"' EXIT HUP INT TERM
mkdir -p "$FOREIGN/stdlib" "$FOREIGN/build" "$FOREIGN/bin" "$FOREIGN/cache"
printf '#!/bin/sh\nexit 0\n' > "$FOREIGN/bin/jayotee"
chmod +x "$FOREIGN/bin/jayotee"

JYT_ROOT="$FOREIGN" \
JYT_STDLIB_PATH="$FOREIGN/stdlib" \
JYT_COMPILER_BUILD_DIR="$FOREIGN/build" \
JYT_CACHE_HOME="$FOREIGN/cache" \
JYT_HTGZ_KEEP_CACHE_HOME= \
PATH="$FOREIGN/build:$FOREIGN/bin:$PATH" \
sh -c '
  set -eu
  cd "$1"
  . ./libexec/htgz-env.sh
  test "$JYT_ROOT" = "$1"
  test "$JYT_STDLIB_PATH" = "$1/stdlib"
  test "$JYT_COMPILER_BUILD_DIR" = "$1/build"
  test "$JYT_HTGZ_ROOT" = "$1"
  test "$HTGZ_ROOT" = "$1"
  case ":$PATH:" in
    *":$2/build:"*|*":$2/bin:"*) exit 42 ;;
  esac
  case "$JYT_CACHE_HOME" in
    "$2"/*) exit 41 ;;
  esac
' sh "$ROOT" "$FOREIGN"

printf '%s\n' 'PASS: htgz-env makes the current checkout authoritative'
