#!/usr/bin/env sh
# SPDX-License-Identifier: MPL-2.0
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
if [ ! -x "$ROOT/bin/hey-install" ]; then
  mkdir -p "$ROOT/build"
  "${CC:-cc}" -O2 -std=c11 "$ROOT/bootstrap.c" -o "$ROOT/build/bootstrap"
  "$ROOT/build/bootstrap" --jobs "${HEY_BUILD_JOBS:-4}"
fi
exec "$ROOT/bin/hey-install" "$@"
