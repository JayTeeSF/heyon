#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
. "$ROOT/test/lib/release_parallel.sh"
step() { printf '\n== release-a: %s ==\n' "$*"; }

reuse_verified="${HEY_VERIFIED_BUILD_REUSE:-0}"
defer_full="${HEY_VERIFIED_DEFER_FULL_SUITE:-0}"

if [ "$reuse_verified" = 1 ]; then
  step "reusing verified build"
  for tool in build/jayotee build/jyt-full build/jyt-selfc-pipeline-product build/jyt-toolchain build/jyt-repl; do
    test -x "$tool" || { echo "release-a: RED $tool is missing for HEY_VERIFIED_BUILD_REUSE=1" >&2; exit 1; }
  done
else
  step "make clean"
  make clean
  step "make"
  make -j "${JYT_RELEASE_JOBS:-2}"
fi

step "version, docs, archive, and public command surfaces"
if [ "$reuse_verified" = 1 ]; then
  release_parallel "release-a docs zip help version" <<'CMDS'
make doc-notation-smoke
make version-smoke
make backend-public-surface-smoke
CMDS
else
  release_parallel "release-a docs zip help version" <<'CMDS'
make doc-notation-smoke
make docs-smoke
make version-smoke
make backend-public-surface-smoke
CMDS
  make source-zip-smoke
fi

step "north-star compiler and language contracts"
test/regression_target_matrix.sh
if [ "$reuse_verified" != 1 ]; then
  ./libexec/test --compiler-contract
  ./libexec/test --conformance
  make mir-boxed-dominance-smoke
fi

if [ "$reuse_verified" != 1 ]; then
  step "complete examples HIR/MIR/LLVM world"
  make llvm-mir-example-world
fi

step "LLVM regression gates"
release_parallel_capped "release-a llvm gates" 2 <<'CMDS'
make llvm-build-smoke
make llvm-actor-args-smoke
make llvm-expected-error-smoke
make llvm-compare-smoke
make llvm-build-dir-smoke
make llvm-toolchain-smoke
make selfhost-llvm-emitter-smoke
CMDS
JYT_LLVM_UNSUPPORTED_JOBS="${JYT_LLVM_UNSUPPORTED_JOBS:-${JYT_RELEASE_JOBS:-2}}" make llvm-v205-unsupported-closure
if ./libexec/jyt-toolchain-receipt sidecar build/llvm-v205-closure-receipt.json >/dev/null 2>&1; then
  ./libexec/jyt-zip-source --out build/verification-source.zip >/dev/null &&
    ./bin/jayotee tools/jyt_test_receipt.jyt record llvm_v205_exact_closure build/verification-source.zip build/llvm-v205-closure-receipt.json >/dev/null
fi

step "REPL, bootstrap oracle, and sanitizer gates"
if [ "$reuse_verified" = 1 ]; then
  release_parallel_capped "release-a repl native sanitizer" 3 <<'CMDS'
make repl-specs
make repl-backend-matrix
make native-build-smoke
CMDS
else
  release_parallel_capped "release-a repl native sanitizer" 3 <<'CMDS'
make repl-specs
make repl-backend-matrix
make native-build-smoke
make sanitize-smoke
CMDS
fi

if [ "$reuse_verified" != 1 ]; then
  step "product distribution gate"
  make dist-product-run-smoke
fi

if [ "$defer_full" = 1 ]; then
  step "full native behavioral oracle (deferred to promotion-report)"
else
  step "full native behavioral oracle"
  ./libexec/test --full
fi

printf '\nrelease_a_source_verify ok release_jobs=%s north_star_lanes=2\n' "${JYT_RELEASE_JOBS:-2}"
