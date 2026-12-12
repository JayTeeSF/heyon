#!/usr/bin/env sh
set -eu
cd "$(dirname "$0")/.."
if command -v make >/dev/null 2>&1; then
  make test
else
  ./bin/subcmds/jayotee-test
fi
