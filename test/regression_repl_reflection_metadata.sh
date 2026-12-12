#!/bin/sh
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
cd "$ROOT"
mkdir -p build
make -s build/jyt-repl >/dev/null 2>&1
actual=build/repl-reflection-dynamic-metadata.actual
./test/run_repl_spec.sh specs/repl/222_reflection_dynamic_metadata.in
./bin/jayotee --quiet < specs/repl/222_reflection_dynamic_metadata.in > "$actual" 2>&1
! grep -F 'get string-key fast path expects a JSON object' "$actual" >/dev/null
! grep -F 'hey error:' "$actual" >/dev/null
grep -Fx '<repl>' "$actual" >/dev/null
grep -Fx '3' "$actual" >/dev/null
grep -Fx './test/fixtures/repl/reflection_imported.jyt' "$actual" >/dev/null
grep -Fx 'null' "$actual" >/dev/null
echo 'REPL reflection metadata regression ok dynamic_source=true imported_location=true missing_metadata_nil=true internal_json_errors=false'
