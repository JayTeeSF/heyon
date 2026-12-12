#!/bin/sh
# The typed IR query tool (tools/hey_ir_query.jyt) on the compiled route: `hey FILE ARGS` compiles it through the
# product pipeline (once; the launcher's compile cache answers afterwards) and runs the native program. Every gate
# asks through this file, so the route has one owner; hey is frozen and runs no tool for a gate.
# The caller's HEY_* variables are dropped: the tool belongs to this checkout and its build, whatever tree, cache
# or scratch build directory the gate points the compiler under test at.
#   test/support/jyt_ir_query.sh (summary DUMP | records DUMP [--function NAME] [--kind KIND] | verify DUMP | mutate DUMP SPEC OUT)
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
for v in $(env | sed -n 's/^\(HEY_[A-Za-z0-9_]*\)=.*/\1/p'); do unset "$v"; done
exec "$ROOT/bin/jayotee" "$ROOT/tools/hey_ir_query.jyt" "$@"
