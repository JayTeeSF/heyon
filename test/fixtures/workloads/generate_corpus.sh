#!/bin/sh
# Deterministic synthetic Hey corpus generator for frontend scaling runs.
#
# No Ruby, no Python, no host scanning tools -- POSIX shell and printf only, so
# this stays runnable in an ordinary user's build environment (see the
# "ordinary builds must not require Ruby or Python" rule in
# docs/agents/restructure/PROMPT.md).
#
# Usage:
#   benchmarks/frontend/generate_corpus.sh <statement_count> <output_path>
#
# The emitted program is intentionally boring: one `let` binding per statement,
# a single arithmetic infix operator, and no nesting. That keeps the parser's
# per-node work flat so a superlinear curve can only come from the whole-value
# copying under measurement, not from input shape.
set -eu

if [ "$#" -ne 2 ]; then
  printf '%s\n' "usage: generate_corpus.sh <statement_count> <output_path>" >&2
  exit 64
fi

count=$1
output=$2

case "$count" in
  ''|*[!0-9]*) printf '%s\n' "generate_corpus.sh: statement count must be a non-negative integer" >&2; exit 64 ;;
esac

dir=$(dirname -- "$output")
[ -d "$dir" ] || mkdir -p "$dir"

tmp="$output.tmp.$$"
: > "$tmp"

i=0
while [ "$i" -lt "$count" ]; do
  printf 'let binding_%s = %s + %s\n' "$i" "$i" "$((i + 1))" >> "$tmp"
  i=$((i + 1))
done

mv -- "$tmp" "$output"
printf '%s\n' "$output"
