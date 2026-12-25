#!/usr/bin/env bash
# Every example program under examples/*.hey answers IDENTICALLY (stdout and exit code) on the interpreter, the stage0
# lane and the Hey LLVM lane, the Hey LLVM binary under env -i -- and the interpreter
# is first held to the example's own `spec` block, so a stale example is red too. The Maintainer's order: the one-true
# compiler must never discover a bug in the stdlib OR in any example Hey code. Same engine and expectations
# convention as test/gate_stdlib_three_lanes.sh; the measured state lives in test/fixtures/examples_lanes/expectations.tsv.
# Usage: test/gate_examples_three_lanes.sh [example_stem ...]
root="$(cd "$(dirname "$0")/.." && pwd)"
HEY_LANES_DIR=examples HEY_LANES_NOARGS=1 HEY_LANES_EXPECTATIONS=test/fixtures/examples_lanes/expectations.tsv HEY_LANES_LABEL=examples-three-lanes \
  exec "$root/test/gate_stdlib_three_lanes.sh" "$@"
