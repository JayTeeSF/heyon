#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"

hey_bin="${HEY_BIN:-${HEY_RUN:-}}"
if [ -z "$hey_bin" ]; then
  if [ -x ./bin/hey ]; then
    hey_bin=./bin/hey
  elif [ -n "${HEY_COMPILER_BUILD_DIR:-}" ] && [ -x "$HEY_COMPILER_BUILD_DIR/hey" ]; then
    hey_bin="$HEY_COMPILER_BUILD_DIR/hey"
  elif [ -x ./build/hey ]; then
    hey_bin=./build/hey
  else
    hey_bin="${HEY_BIN:-./bin/hey}"
  fi
fi

exec "$hey_bin" tools/check_camelcase_modules.hey "$@"
