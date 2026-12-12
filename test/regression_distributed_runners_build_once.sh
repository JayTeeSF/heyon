#!/usr/bin/env sh
# The distributed example runners teach the user path: `hey build` the example once, then start the
# binary in each role (server/client, worker/coordinator). They never drive the internal heyc driver,
# never need HEYC or JYT_STDLIB_PATH, and never compile once per process.
set -eu
REPO_ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$REPO_ROOT"

RC=0
red() { printf 'regression_distributed_runners_build_once: RED: %s\n' "$*" >&2; RC=1; }

for f in examples/distributed/run_*.sh examples/distributed/verify_all.sh; do
  name=$(basename "$f")
  if grep -nE '(^|[^a-z_])heyc([^a-z_]|$)|HEYC|JYT_STDLIB_PATH|htgz-env' "$f" >/dev/null; then
    red "$name still drives heyc or needs HEYC/JYT_STDLIB_PATH: $(grep -nE '(^|[^a-z_])heyc([^a-z_]|$)|HEYC|JYT_STDLIB_PATH|htgz-env' "$f" | head -1)"
  fi
done

for f in examples/distributed/run_demo.sh examples/distributed/run_mandelbrot.sh examples/distributed/run_wordcount.sh; do
  name=$(basename "$f")
  [ "$(grep -cE '"\$HEY" build ' "$f")" -eq 1 ] || red "$name must build its example exactly once with \"\$HEY\" build"
  grep -qE '"\$BIN" ' "$f" || red "$name must start the built binary (\"\$BIN\") in each role"
done

[ "$RC" -eq 0 ] || exit 1
printf 'distributed runners build once ok\n'
