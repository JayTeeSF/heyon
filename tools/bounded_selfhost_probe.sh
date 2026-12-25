#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
exec "$ROOT/bin/heyon" "$ROOT/tools/hey_bounded_probe.hey" "$@"
