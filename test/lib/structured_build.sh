#!/usr/bin/env sh
# structured_build.sh <root> <source.jyt> <prefix> [first phase]
# Runs test/lib/structured_route.sh's sr_build for a caller that is not a shell gate (a Ruby check).
# Evidence goes beside <prefix>; exits 1 and prints the failed phase when a phase fails.
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)"
OUT="$(dirname -- "$3")"
. "$ROOT/test/lib/structured_route.sh"
sr_build "$@"
