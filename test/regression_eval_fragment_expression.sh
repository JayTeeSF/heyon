#!/usr/bin/env sh
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
cd "$ROOT"
# A missing product compiler is a failure (never a skip, never an implicit build).
[ -x build/jyt-selfc ] || { echo 'eval fragment: build/jyt-selfc is missing; run make build/jyt-selfc' >&2; exit 1; }
out=build/regression-eval-fragment-expression
rm -rf "$out"; mkdir -p "$out"
./bin/jayotee build test/fixtures/compiler/eval_fragment_expression.jyt -o "$out/app" >/dev/null
# Precompiled applications have no source evaluator: Eval.expression fails closed.
if "$out/app" >"$out/closed.log" 2>&1; then
  echo 'eval was available in a precompiled application' >&2; exit 1
fi
grep -F 'source evaluation is available only in interactive hey' "$out/closed.log" >/dev/null
printf '%s\n' 'eval fragment expression regression ok fail_closed=preserved backend=llvm'
