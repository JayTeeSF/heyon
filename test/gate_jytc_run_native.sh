#!/usr/bin/env bash
# `hey app.jyt` (the product compiled launcher) compiles and runs natively.
#   1. `hey FILE` leaves a compiled program in the run cache and prints the program's output.
#   2. Arguments after FILE reach the compiled program.
# History: this gate was written for stage 0's `heyc FILE`; its cell 4 (a lone heyc with no `hey` launcher
# beside it refuses) tested runtime/heyc.c and is deleted with stage 0.
set -euo pipefail
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
for v in $(env | sed -n 's/^\(HEY_[A-Za-z0-9_]*\)=.*/\1/p'); do unset "$v"; done
B="${BUILD_DIR:-$ROOT/build}"
WORK="$B/gate-hey-run-native"
rm -rf "$WORK"; mkdir -p "$WORK"
fail() { printf 'hey-run-native: FAIL %s\n' "$1" >&2; exit 1; }
[ -x "$B/hey" ] && [ -x "$B/hey-selfc" ] || fail "build/jayotee and build/jyt-selfc are required; run make all"
export JYT_ROOT="$ROOT" JYT_STDLIB_PATH="$ROOT/stdlib" JYT_COMPILER_BUILD_DIR="$B"
cat > "$WORK/args.jyt" <<'HEY'
import 'stdlib:Cli'
program
  let a = Cli.args()
  says 'args ' + to_s(len(a))
  for x in a
    says x
  end
end
HEY

# CELL 1
JYT_RUN_CACHE_DIR="$WORK/cache" "$ROOT/bin/jayotee" examples/hello.jyt > "$WORK/run.out" 2> "$WORK/run.err" \
  || { cat "$WORK/run.err" >&2; fail 'cell1 hey FILE failed'; }
[ "$(cat "$WORK/run.out")" = 'Hello, world' ] || fail "cell1 unexpected output: $(cat "$WORK/run.out")"
compiled=$(find "$WORK/cache" -type f -name program -perm -u+x 2>/dev/null | wc -l | tr -d ' ')
[ "$compiled" -ge 1 ] || fail 'cell1 hey FILE left no compiled program in the run cache (it interpreted)'

# CELL 2
JYT_RUN_CACHE_DIR="$WORK/cache" "$ROOT/bin/jayotee" "$WORK/args.jyt" one 'two words' > "$WORK/args.out" 2> "$WORK/args.err" \
  || { cat "$WORK/args.err" >&2; fail 'cell2 hey FILE with arguments failed'; }
printf 'args 2\none\ntwo words\n' | cmp -s - "$WORK/args.out" || fail "cell2 arguments did not reach the program: $(cat "$WORK/args.out")"

echo 'hey-run-native: PASS (hey FILE compiles natively and passes later arguments to the program)'
