#!/usr/bin/env sh
# SPDX-License-Identifier: MPL-2.0
# Heyon from-repo source installer entrypoint (zero hardcoded tarballs).
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
if [ ! -x "$ROOT/bin/heyon-install" ]; then
  mkdir -p "$ROOT/build"
  "${CC:-cc}" -O2 -std=c11 "$ROOT/bootstrap.c" -o "$ROOT/build/bootstrap"
  "$ROOT/build/bootstrap" --jobs "${HEYON_BUILD_JOBS:-${HEY_BUILD_JOBS:-4}}"
fi
exec "$ROOT/bin/heyon-install" "$@"
