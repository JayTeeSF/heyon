#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"

hey_bin="${HEY_BIN:-${HEY_RUN:-}}"
if [ -z "$hey_bin" ]; then
  if [ -x ./bin/heyon ]; then
    hey_bin=./bin/heyon
  elif [ -n "${HEY_COMPILER_BUILD_DIR:-}" ] && [ -x "$HEY_COMPILER_BUILD_DIR/hey" ]; then
    hey_bin="$HEY_COMPILER_BUILD_DIR/hey"
  elif [ -x ./build/heyon ]; then
    hey_bin=./build/heyon
  else
    hey_bin="${HEY_BIN:-./bin/heyon}"
  fi
fi

exec "$hey_bin" tools/check_camelcase_modules.hey "$@"
