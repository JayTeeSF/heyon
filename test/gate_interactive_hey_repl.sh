#!/usr/bin/env sh
# Interactive Hey is started with `hey` (no arguments) or `hey -i` / `hey --interactive [FILE.hey [ARGS...]]`.
# `bin/hirb` and `build/hirb` are retired; `hey repl` points users to `hey` / `hey -i` and exits 2.
set -eu
for v in $(env | sed -n 's/^\(HEY_[A-Z0-9_]*\)=.*/\1/p'); do unset "$v"; done
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
WORK="$(mktemp -d "${TMPDIR:-/tmp}/hey-interactive.XXXXXX")"
trap 'rm -rf "$WORK"' EXIT
fail() { echo "gate_interactive_hey_repl: FAIL $*" >&2; exit 1; }

[ -x "$ROOT/bin/heyon" ] || fail 'bin/heyon is missing'
[ -x "$ROOT/build/hey-repl" ] || fail 'build/hey-repl is missing'
[ ! -e "$ROOT/bin/hirb" ] || fail 'bin/hirb still exists; hirb is retired'
[ ! -e "$ROOT/build/hirb" ] || fail 'build/hirb still exists; hirb is retired'
[ ! -e "$ROOT/bin/heyon-repl" ] || fail 'bin/heyon-repl still exists; interactive mode is hey / hey -i'
[ ! -e "$ROOT/tools/hey_repl_session.hey" ] || fail 'tools/hey_repl_session.hey still exists; the REPL has one implementation'

# 1. `hey` with no arguments starts interactive Hey (banner + expression evaluation).
printf '1 + 2\n' | "$ROOT/bin/heyon" > "$WORK/noarg.out" 2> "$WORK/noarg.err" || fail "hey (no args) exited $?: $(head -3 "$WORK/noarg.err")"
grep -q 'Hey REPL' "$WORK/noarg.out" || fail "hey (no args) omitted REPL banner: $(head -5 "$WORK/noarg.out")"
grep -q '3' "$WORK/noarg.out" || fail "hey (no args) did not print 3: $(head -5 "$WORK/noarg.out")"
[ ! -s "$WORK/noarg.err" ] || fail "hey (no args) wrote to stderr: $(head -3 "$WORK/noarg.err")"

# 2. `hey --quiet`, `hey -i --quiet`, and `hey --interactive --quiet` evaluate cleanly.
for mode in '--quiet' '-i --quiet' '--interactive --quiet'; do
  # shellcheck disable=SC2086
  printf '20 + 22\n' | "$ROOT/bin/heyon" $mode > "$WORK/quiet.out" 2> "$WORK/quiet.err" || fail "hey $mode exited $?"
  grep -qx '42' "$WORK/quiet.out" || fail "hey $mode did not print 42: $(cat "$WORK/quiet.out")"
  [ ! -s "$WORK/quiet.err" ] || fail "hey $mode wrote to stderr: $(head -3 "$WORK/quiet.err")"
done

# 3. `hey -i subdir/example.hey arg1 arg2` executes example.hey (with relative imports, program block, Cli.args(),
#    functions, modules, actors, and top-level let bindings) AND remains interactive with all definitions available!
mkdir -p "$WORK/subdir"
cat > "$WORK/subdir/helper.hey" <<'HEY'
module Helper
  fn scale(n)
    return n * 10
  end
end
HEY

cat > "$WORK/subdir/example.hey" <<'HEY'
import 'stdlib:Cli'
import 'stdlib:Text'
import './helper.hey'

fn greet(name)
  return 'Hello, ' + name + '!'
end

module CounterMath
  fn bump(x)
    return Helper.scale(x) + 1
  end
end

actor EchoBox
  receive msg
  says 'actor:' + msg
  exit
end

program
  let cli_joined = Text.join(Cli.args(), ',')
  let seeded = CounterMath.bump(4)
  says 'preload:' + cli_joined + ':' + to_s(seeded)
end
HEY

cat > "$WORK/session.in" <<'HEY'
says greet('Hey')
says CounterMath.bump(7)
says seeded + 9
let box = spawn EchoBox()
send box, 'live'
join box
quit
HEY

"$ROOT/bin/heyon" -i --quiet "$WORK/subdir/example.hey" alpha beta < "$WORK/session.in" > "$WORK/preload.out" 2> "$WORK/preload.err" \
  || fail "hey -i example.hey exited $?: $(cat "$WORK/preload.err")"
[ ! -s "$WORK/preload.err" ] || fail "hey -i example.hey wrote to stderr: $(cat "$WORK/preload.err")"

cat > "$WORK/preload.expected" <<'EXPECTED'
preload:alpha,beta:41
Hello, Hey!
71
50
actor:live
EXPECTED
diff -u "$WORK/preload.expected" "$WORK/preload.out" || fail 'hey -i example.hey output mismatch'

# Also verify `--interactive` long spelling with bare top-level script (no `program ... end` wrapper).
cat > "$WORK/bare.hey" <<'HEY'
fn triple(x)
  return x * 3
end
let base = triple(5)
says 'bare=' + to_s(base)
HEY
printf 'triple(base)\n' | "$ROOT/bin/heyon" --interactive --quiet "$WORK/bare.hey" > "$WORK/bare.out" 2> "$WORK/bare.err" \
  || fail "hey --interactive bare.hey exited $?: $(cat "$WORK/bare.err")"
printf 'bare=15\n45\n' > "$WORK/bare.expected"
diff -u "$WORK/bare.expected" "$WORK/bare.out" || fail 'hey --interactive bare.hey output mismatch'

# 4. Negative controls: missing preload file exits 2, compile error in preload file exits 2, `hey repl` exits 2.
if "$ROOT/bin/heyon" -i "$WORK/does_not_exist.hey" > "$WORK/missing.out" 2>&1; then
  fail 'hey -i missing.hey succeeded; expected exit 2'
fi
grep -q 'file not found' "$WORK/missing.out" || fail "missing file diagnostic absent: $(cat "$WORK/missing.out")"

printf 'fn broken(\n' > "$WORK/broken.hey"
if "$ROOT/bin/heyon" -i "$WORK/broken.hey" > "$WORK/broken.out" 2>&1; then
  fail 'hey -i broken.hey succeeded; expected nonzero exit'
fi

if "$ROOT/bin/heyon" repl > "$WORK/repl.out" 2>&1; then
  fail 'hey repl succeeded; it must point to hey / hey -i and fail'
fi
grep -q "hey -i" "$WORK/repl.out" || fail "hey repl does not name hey -i: $(head -2 "$WORK/repl.out")"

echo 'gate_interactive_hey_repl: PASS'
