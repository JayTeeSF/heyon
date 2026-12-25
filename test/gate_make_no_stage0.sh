#!/usr/bin/env sh
# make all and make test never build or require stage 0 (Maintainer ruling 2026-11-06: stage 0 is deleted in this
# release and is already outside the build and the gates). The stage-0 rules ($(BUILD_DIR)/heyc, hey-selfc-stage0,
# hey-selfc-pipeline-stage0) stop make with an error when HEY_NO_STAGE0 is set and their recipe is expanded; a
# dry run with every target out of date (-n -B) expands the recipe of every target in the closure, so make's own
# dependency graph answers by its exit status. RED control: a closure that names build/heyc fails.
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
fail() { echo "gate_make_no_stage0: RED: $*" >&2; exit 1; }
for goal in all test; do
  if ! env -u MAKEFLAGS -u MFLAGS make -s -n -B HEY_NO_STAGE0=1 "$goal" >/dev/null 2>"${TMPDIR:-/tmp}/gate-make-no-stage0.$$"; then
    cat "${TMPDIR:-/tmp}/gate-make-no-stage0.$$" >&2; rm -f "${TMPDIR:-/tmp}/gate-make-no-stage0.$$"
    fail "make $goal requires stage 0"
  fi
done
rm -f "${TMPDIR:-/tmp}/gate-make-no-stage0.$$"
# RED control: the guard itself fires when stage 0 is asked for.
if env -u MAKEFLAGS -u MFLAGS make -s -n -B HEY_NO_STAGE0=1 build/heyc >/dev/null 2>&1; then
  fail 'the stage-0 guard did not fire for build/heyc'
fi
echo 'gate_make_no_stage0: PASS'
