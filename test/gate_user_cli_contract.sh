#!/usr/bin/env bash
# What a user sees from `hey FILE ARGS...`, `hey build` and a failing compile.
#   1. Everything after FILE belongs to the program, as in Ruby and Go, including words the driver uses as modes:
#      `hey FILE --test` hands `--test` to the program. The driver's modes go before FILE (`hey test FILE`,
#      `hey test FILE`, `hey check FILE`).
#   2. User-facing builds and runs print no compiler-internal lines. The compiler's machine receipt (the
#      `selfhost_*` key=value lines) is printed only for a build that asks for it with `--receipt`.
# Cell 1 runs real programs through `hey FILE ARGS`. Cell 2 checks `hey build`'s contract with the compiler using a
# stand-in compiler in a farm of the product's wrapper scripts. Cell 3 runs the real toolchain end to end. (Cells 1
# and 2 were asked of stage 0, `heyc FILE ARGS` and `heyc build`; stage 0 deleted.)
set -euo pipefail
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
for v in $(env | sed -n 's/^\(HEY_[A-Z0-9_]*\)=.*/\1/p'); do unset "$v"; done
WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT
failed=0
fail() { echo "gate_user_cli_contract: FAIL $*" >&2; failed=1; }
ok() { echo "ok   $*"; }

# 1. hey FILE ARGS: every argument after FILE reaches the program, including the driver's own mode words.
cat > "$WORK/args.jyt" <<'HEY'
import 'stdlib:Cli'

program
  for arg in Cli.args()
    says arg
  end
end
HEY
printf 'program\n  says "x"\nend\n' > "$WORK/prog.jyt"
for args in "--top=5 sample" "-n 3" "--run" "--test" "--check" "x" "--verbose -- a"; do
  # shellcheck disable=SC2086
  if bin/jayotee "$WORK/args.jyt" $args > "$WORK/run.out" 2>&1; then :; fi
  # shellcheck disable=SC2086
  expected="$(printf '%s\n' $args)"
  if [ "$(cat "$WORK/run.out")" = "$expected" ]; then
    ok "hey FILE $args: the program gets the arguments after FILE"
  else
    fail "hey FILE $args: the program printed: $(tr '\n' ' ' < "$WORK/run.out")"
  fi
done

# 2. hey build prints no compiler-internal lines unless --receipt is requested. A stand-in 8-stage pipeline
#    records its arguments at a farm's bin/jayotee-selfc-pipeline beside a copy of the product's
#    bin/subcmds/jayotee-compile (no environment variable selects another compiler).
mkdir -p "$WORK/farm/bin/subcmds" "$WORK/farm/lib/hey/runtime" "$WORK/farm/stdlib" "$WORK/farm/build"
cp stdlib/Version.jyt "$WORK/farm/stdlib/Version.jyt"
cp build/jyt_runtime.o "$WORK/farm/lib/hey/runtime/hey_runtime.o"
cp build/jyt-driver "$WORK/farm/build/jyt-driver"
cp bin/subcmds/jayotee-compile "$WORK/farm/bin/subcmds/"
cat > "$WORK/farm/bin/jayotee-selfc-pipeline" <<'SH'
#!/bin/sh
printf '%s\n' "$@" > "$(dirname "$0")/pipeline.args"
printf 'define i32 @main() {\n  ret i32 0\n}\n' > "$3"
SH
chmod +x "$WORK/farm/bin/jayotee-selfc-pipeline"
ARGS="$WORK/farm/bin/pipeline.args"
rm -f "$ARGS" "$WORK/prog.bin" "$WORK/prog.bin.build-cache.json"
"$WORK/farm/bin/subcmds/jayotee-compile" build "$WORK/prog.jyt" -o "$WORK/prog.bin" > "$WORK/farm.plain.out" 2>&1 || true
if [ -f "$ARGS" ] && grep -qx -- 'compile-llvm' "$ARGS" && [ ! -s "$WORK/farm.plain.out" ] && [ ! -e "$WORK/prog.bin.build-cache.json" ]; then
  ok "hey build stays quiet and invokes the 8-stage pipeline"
else
  fail "hey build farm plain run: out=$(tr '\n' ' ' < "$WORK/farm.plain.out" 2>/dev/null) args=$(tr '\n' ' ' < "$ARGS" 2>/dev/null)"
fi
rm -f "$ARGS" "$WORK/prog.bin" "$WORK/prog.bin.build-cache.json"
"$WORK/farm/bin/subcmds/jayotee-compile" build --receipt "$WORK/prog.jyt" -o "$WORK/prog.bin" > "$WORK/farm.rec.out" 2>&1 || true
if [ -f "$ARGS" ] && grep -qx -- 'selfhost_build_outcome=ok' "$WORK/farm.rec.out" && [ -f "$WORK/prog.bin.build-cache.json" ]; then
  ok "hey build --receipt prints the machine receipt"
else
  fail "hey build --receipt: $(tr '\n' ' ' < "$WORK/farm.rec.out" 2>/dev/null)"
fi

# 3. End to end with the real toolchain: a build, a failing build and a run print no compiler-internal line, and
#    `hey FILE --flag=value ARG` reaches the program.
printf 'program\n  says nope(1)\nend\n' > "$WORK/bad.jyt"
bin/jayotee build "$WORK/prog.jyt" -o "$WORK/real.bin" > "$WORK/build.out" 2>&1 || fail "hey build of a valid program: $(cat "$WORK/build.out")"
bin/jayotee build "$WORK/bad.jyt" -o "$WORK/bad.bin" > "$WORK/bad.out" 2>&1 && fail "hey build of an invalid program succeeded"
bin/jayotee "$WORK/bad.jyt" > "$WORK/badrun.out" 2>&1 && fail "hey FILE of an invalid program succeeded"
bin/jayotee "$WORK/prog.jyt" > "$WORK/run.out" 2>&1 || fail "hey FILE: $(cat "$WORK/run.out")"
for f in build.out bad.out badrun.out run.out; do
  if grep -q 'selfhost_' "$WORK/$f"; then fail "$f shows compiler-internal lines: $(grep -m3 selfhost_ "$WORK/$f" | tr '\n' ' ')"
  else ok "$f has no compiler-internal line"; fi
done
[ "$(cat "$WORK/run.out")" = x ] && ok "hey FILE prints only the program's output" || fail "hey FILE output: $(cat "$WORK/run.out")"
# `hey build` leaves only the executable in the output folder; the reflection metadata is linked into it.
mkdir -p "$WORK/out"
cat > "$WORK/reflect.jyt" <<'HEY'
import 'stdlib:Reflection'

fn helper(a, b)
  return a + b
end

program
  let info = Reflection.function(helper)
  says info.source_location.line
end
HEY
bin/jayotee build "$WORK/reflect.jyt" -o "$WORK/out/reflect" > "$WORK/reflect.build" 2>&1 || fail "hey build of a reflection program: $(cat "$WORK/reflect.build")"
if [ "$(ls "$WORK/out")" = reflect ]; then ok "hey build leaves only the executable next to it"
else fail "hey build left side files: $(ls "$WORK/out" | tr '\n' ' ')"; fi
[ "$("$WORK/out/reflect" 2>&1)" = 3 ] && ok "a built program answers Reflection from its own executable" \
  || fail "built program reflection: $("$WORK/out/reflect" 2>&1 | head -2)"
if [ "$(bin/jayotee "$WORK/args.jyt" --top=5 sample 2>&1)" = "$(printf -- '--top=5\nsample')" ]; then ok "hey FILE --top=5 sample reaches the program"
else fail "hey FILE --top=5 sample: $(bin/jayotee "$WORK/args.jyt" --top=5 sample 2>&1 | head -3)"; fi
if [ "$(bin/jayotee "$WORK/args.jyt" --test 2>&1)" = "--test" ]; then ok "hey FILE --test hands --test to the program"
else fail "hey FILE --test: $(bin/jayotee "$WORK/args.jyt" --test 2>&1 | head -3)"; fi
printf 'spec "says hello"\n  expect stdout "hello\\n"\nend\n\nprogram\n  says "hello"\nend\n' > "$WORK/hello_spec.jyt"
bin/jayotee test "$WORK/hello_spec.jyt" > "$WORK/spec.out" 2>&1 && ok "hey test FILE runs FILE's spec" || fail "hey test FILE: $(tail -3 "$WORK/spec.out")"
bin/jayotee check "$WORK/prog.jyt" > "$WORK/check.out" 2>&1 && ok "hey check FILE checks FILE" || fail "hey check FILE: $(tail -3 "$WORK/check.out")"
bin/jayotee build --receipt "$WORK/prog.jyt" -o "$WORK/receipt.bin" > "$WORK/receipt.out" 2>&1 || true
grep -qx 'selfhost_build_outcome=ok' "$WORK/receipt.out" && ok "hey build --receipt prints the receipt" \
  || fail "hey build --receipt printed no receipt: $(tail -3 "$WORK/receipt.out")"

if [ "$failed" -ne 0 ]; then echo "gate_user_cli_contract: FAIL" >&2; exit 1; fi
echo "gate_user_cli_contract: PASS"
