#!/usr/bin/env sh
# Boxed locals must be allocated where they dominate sibling LLVM branches (actor bodies branch from actor.recv
# into actor.body); examples/jobs_worker_pool.jyt exercises that shape and must answer its pinned output.
# The native-c compiler host (the stage-0 pipeline), its MIR byte comparison with the llvm host and the `heyc
# build-mir` consumer are gone: stage0 lane retired: stage 0 deleted. The product `bin/jayotee build` answers instead.
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
OUT="build/regression-mir-boxed-branch-dominance"
rm -rf "$OUT"
mkdir -p "$OUT"
./bin/jayotee build examples/jobs_worker_pool.jyt -o "$OUT/jobs-llvm" >/dev/null
"$OUT/jobs-llvm" > "$OUT/jobs-llvm.out"
grep -x 'build/thumbs/cover.jpg' "$OUT/jobs-llvm.out" >/dev/null
grep -x 'completed=1' "$OUT/jobs-llvm.out" >/dev/null
printf 'mir boxed branch dominance regression ok built_by=bin/hey-build stage0=retired\n'
