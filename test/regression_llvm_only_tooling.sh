#!/usr/bin/env sh
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
cd "$ROOT"
# A missing product tool is a failure, never a skip and never an implicit build.
for tool in build/hey build/hey-selfc; do
  [ -x "$tool" ] || { echo "llvm-only tooling: RED $tool is missing (run make $tool)" >&2; exit 1; }
done
! grep -F "'build', '--backend', 'native-c'" tools/hey_zip_source.hey >/dev/null
! grep -F "'build', '--backend', 'native-c'" specs/language/707_script_audit_tooling.hey >/dev/null
! grep -F '/usr/bin/time' bin/subcmds/hey-script-startup-benchmark tools/benchmark_script_startup.hey >/dev/null
./bin/hey build tools/hey_script_audit.hey -o build/regression-llvm-only-script-audit >/dev/null
out=build/regression-llvm-only-tooling
receipt=build/regression-llvm-only-tooling.receipt
rm -f "$receipt"
./libexec/perf script-startup --iterations 5 --out "$out" >"$receipt"
grep -F 'compiler_started_on_warm=false backend=llvm' "$receipt" >/dev/null
grep -F "$(printf 'backend\tllvm')" "$out/summary.tsv" >/dev/null
printf 'llvm-only tooling regression ok source_zip_checker=llvm script_audit=llvm startup_clock=hey backend=llvm compiler_started_on_warm=false\n'
