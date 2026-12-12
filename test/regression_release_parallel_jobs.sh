#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
. "$ROOT/test/lib/release_parallel.sh"
JYT_RELEASE_JOBS=2
export JYT_RELEASE_JOBS
rm -rf build/release-parallel-regression
mkdir -p build/release-parallel-regression
release_parallel "release-parallel-regression" <<'CMDS'
printf one > build/release-parallel-regression/one.txt
grep -F 'JYT_RELEASE_JOBS' test/lib/release_parallel.sh > build/release-parallel-regression/two.txt
CMDS
grep -x 'one' build/release-parallel-regression/one.txt >/dev/null
grep -F 'JYT_RELEASE_JOBS' build/release-parallel-regression/two.txt >/dev/null
grep -F ') &' test/lib/release_parallel.sh >/dev/null
grep -F 'wait "$pid"' test/lib/release_parallel.sh >/dev/null
./libexec/perf --help | grep 'backend-world-jobs' >/dev/null
./bin/subcmds/jayotee-backend-world-jobs --version | grep "^$(./bin/subcmds/jayotee-version current)$" >/dev/null
printf 'release parallel jobs regression ok\n'
