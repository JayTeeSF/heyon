#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
VENDOR="$ROOT/stdlib/Vendor.jyt"

fail() {
  printf 'FAIL: %s\n' "$*" >&2
  exit 1
}

[ -f "$VENDOR" ] || fail "missing $VENDOR"
grep -F -- '--jobs N' "$VENDOR" >/dev/null || fail "help omits --jobs"
grep -F "Cli.flag(args, 'jobs'" "$VENDOR" >/dev/null || fail "plan omits jobs"
grep -F 'vendor parallelism requested=' "$VENDOR" >/dev/null || fail "container command omits parallelism receipt"
grep -F -- '-j"$jobs" --output-sync=target' "$VENDOR" >/dev/null || fail "Make does not receive calculated jobs"
grep -F 'if test "$jobs" -gt "$available_jobs"' "$VENDOR" >/dev/null || fail "requested jobs are not capped"
grep -F "Env.default('JYT_VENDOR_JOBS', 'auto')" "$VENDOR" >/dev/null || fail "JYT_VENDOR_JOBS fallback missing"

source_file="$(mktemp "${TMPDIR:-/tmp}/hey-vendor-jobs.XXXXXX.jyt")"
out_file="$(mktemp "${TMPDIR:-/tmp}/hey-vendor-jobs.XXXXXX.out")"
lane_dir="$(mktemp -d "${TMPDIR:-/tmp}/hey-vendor-jobs-lane.XXXXXX")"
cleanup() {
  rm -f "$source_file" "$out_file"
  rm -rf "$lane_dir"
}
trap cleanup EXIT INT TERM

cat > "$source_file" <<'HEY'
import 'stdlib:Vendor'

program
  let planned = Vendor.plan(['--repo', 'build/app', '--target', 'linux-x64', '--jobs', '12'])
  says planned.ok
  says planned.value.jobs
  let command = Vendor.container_command(planned.value)
  says find(command, 'available_jobs=') >= 0
  says find(command, '-j"$jobs" --output-sync=target') >= 0
  says find(command, 'if test "$jobs" -gt "$available_jobs"') >= 0
end
HEY

# --check the file; a missing interpreter is now a failure, never a skip (stage 0 deleted). RED: any other output.
[ -x "$ROOT/build/jayotee" ] || { printf 'build/jayotee is missing (run make build/jayotee)\n' >&2; exit 1; }
JYT_STDLIB_PATH="$ROOT/stdlib" "$ROOT/build/jayotee" "$source_file" > "$out_file"
expected=$'true\n12\ntrue\ntrue\ntrue'
actual="$(cat "$out_file")"
if [ "$actual" != "$expected" ]; then
  printf 'unexpected vendor jobs output\nexpected:\n%s\nactual:\n%s\n' "$expected" "$actual" >&2
  exit 1
fi

printf 'PASS Linux vendoring calculates and caps parallel Make jobs.\n'
