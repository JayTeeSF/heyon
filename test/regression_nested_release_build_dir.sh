#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
OUT="build/regression-nested-release"
rm -rf "$OUT"
make --no-print-directory -j4 BUILD_DIR="$OUT" RELEASE_BUILD_DIR="$OUT/release-$(uname -s)-$(uname -m)" release-build >/dev/null
test -f "$OUT/release-$(uname -s)-$(uname -m)/.dir"
test -x "$OUT/release-$(uname -s)-$(uname -m)/hey-selfc"
test -x "$OUT/release-$(uname -s)-$(uname -m)/hey-toolchain"
test -x "$OUT/release-$(uname -s)-$(uname -m)/hey"
printf 'nested release build directory regression ok\n'
