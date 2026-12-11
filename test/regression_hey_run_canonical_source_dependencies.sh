#!/usr/bin/env sh
# The outer cache consumes the canonical admitted dependency owner, never the
# parser's visited map or a source-line scanner. Use explicit current tools.
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
PIPELINE="${PIPELINE:-$ROOT/build/hey-selfc-pipeline-product}"
RESOLVER="${RESOLVER:-$ROOT/build/hey-resolve}"
if [ -z "${OUT:-}" ]; then
  OUT="$ROOT/build/regression-hey-run-canonical-source-deps"
  rm -rf "$OUT"
fi
export PIPELINE RESOLVER OUT
ruby "$ROOT/test/gate_canonical_source_dependencies.rb"
printf 'hey run canonical source dependencies regression ok\n'
