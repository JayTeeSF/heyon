#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"

hey_bin="${JYT_BIN:-${HEY_RUN:-}}"
if [ -z "$hey_bin" ]; then
  if [ -x ./bin/jayotee ]; then
    hey_bin=./bin/jayotee
  elif [ -n "${JYT_COMPILER_BUILD_DIR:-}" ] && [ -x "$JYT_COMPILER_BUILD_DIR/hey" ]; then
    hey_bin="$JYT_COMPILER_BUILD_DIR/hey"
  elif [ -x ./build/jayotee ]; then
    hey_bin=./build/jayotee
  else
    hey_bin="${JYT_BIN:-./bin/jayotee}"
  fi
fi

exec "$hey_bin" tools/check_camelcase_modules.jyt "$@"
