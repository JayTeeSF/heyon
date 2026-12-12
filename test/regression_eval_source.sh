#!/bin/sh
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
cd "$ROOT"
mkdir -p build

./test/run_repl_spec.sh specs/repl/223_eval_source.in

actual=build/repl-eval-source.actual
./bin/jayotee --quiet < specs/repl/223_eval_source.in > "$actual" 2>&1
! grep -F 'hey error:' "$actual" >/dev/null
! grep -F 'get string-key fast path expects a JSON object' "$actual" >/dev/null
grep -Fx 'hello, Jay' "$actual" >/dev/null
grep -Fx '<eval>' "$actual" >/dev/null
grep -Fx '42' "$actual" >/dev/null

cat > build/repl-eval-capability.in <<'CAPABILITY'
import 'std:Eval'
import 'std:Files'
let dangerous = eval("fn dangerous(path)\n  return Files.read_text(path)\nend")
says dangerous("README.md")
quit
CAPABILITY
./bin/jayotee --quiet < build/repl-eval-capability.in > build/repl-eval-capability.actual 2>&1 || true
grep -F 'eval capability denied: Files.read_text' build/repl-eval-capability.actual >/dev/null
! grep -F '# Hey' build/repl-eval-capability.actual >/dev/null

# stage0 lane retired: stage 0 deleted. The product compiler (`hey build`) is held to the pinned answer `false`.
[ -x build/jyt-selfc ] || { echo 'eval source: build/jyt-selfc is missing; run make build/jyt-selfc' >&2; exit 1; }
./bin/jayotee build test/fixtures/compiler/eval_runtime_unavailable.jyt -o build/eval-unavailable-llvm >/dev/null
./build/eval-unavailable-llvm > build/eval-unavailable-llvm.out
[ "$(cat build/eval-unavailable-llvm.out)" = "false" ]

echo 'eval source regression ok callable=true expression=true metadata=true capability_denied=true compiled_runtime_explicit=false'
