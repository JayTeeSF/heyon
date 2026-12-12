#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"

if grep -n 'INADDR_LOOPBACK' runtime/*.c runtime/*.h >/tmp/hey_inaddr_loopback_grep.$$ 2>/dev/null; then
  cat /tmp/hey_inaddr_loopback_grep.$$ >&2
  rm -f /tmp/hey_inaddr_loopback_grep.$$
  echo "regression: runtime/*.c must not depend on INADDR_LOOPBACK; it is hidden by strict feature macros on some macOS SDKs" >&2
  exit 1
fi
rm -f /tmp/hey_inaddr_loopback_grep.$$

# Keep every command under a named phase: `set -eu` plus `>/dev/null` otherwise fails with no output identifying which lane broke.
phase() { printf 'native-runtime-portability: %s\n' "$1" >&2; }

# The needle must stay 'completed=1': jobs_worker_pool.jyt declares an exact `expect stdout` with no room for any other line.
phase 'jobs worker pool, interpreted lane'
./bin/jayotee examples/jobs_worker_pool.jyt | grep 'completed=1' >/dev/null
phase 'jobs worker pool, compiled lane'
./bin/jayotee build examples/jobs_worker_pool.jyt -o build/regression-jobs-porcelain >/dev/null
./build/regression-jobs-porcelain | grep 'completed=1' >/dev/null
phase 'evented io c10k, compiled lane'
./bin/jayotee build examples/evented_io_c10k.jyt -o build/regression-evented-c10k >/dev/null
./build/regression-evented-c10k | grep 'true' >/dev/null
printf 'regression native runtime portability ok\n'
