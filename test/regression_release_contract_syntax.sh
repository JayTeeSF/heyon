#!/bin/sh
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
cd "$ROOT"

issues=$(mktemp)
trap 'rm -f "$issues"' EXIT HUP INT TERM

# Source-shape mistakes, not legal alternative syntax; keep the gate lexical so a release contract can run it without rebuilding the compiler.
if grep -R -n -E '^[[:space:]]*else if[[:space:]]' specs stdlib tools examples test/fixtures/workloads challenges --include='*.hey' > "$issues"; then
  cat "$issues" >&2
  echo 'release contract syntax: use a nested else/if block; `else if` is invalid Hey' >&2
  exit 1
fi

if grep -R -n -F '!(require(' specs stdlib tools examples test/fixtures/workloads challenges --include='*.hey' > "$issues"; then
  cat "$issues" >&2
  echo 'release contract syntax: negate the condition passed to require, not require itself' >&2
  exit 1
fi

if grep -R -n -E '^[[:space:]]*fn[[:space:]]+[A-Za-z_][A-Za-z0-9_]*\?\?\(' specs stdlib tools examples test/fixtures/workloads challenges --include='*.hey' > "$issues"; then
  cat "$issues" >&2
  echo 'release contract syntax: predicate declarations end in exactly one ?' >&2
  exit 1
fi

printf 'release contract syntax regression ok else_if=0 malformed_negated_require=0 doubled_predicate_suffix=0\n'
