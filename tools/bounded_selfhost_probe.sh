#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
exec "$ROOT/bin/jayotee" "$ROOT/tools/jyt_bounded_probe.jyt" "$@"
