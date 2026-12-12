#!/bin/sh
# `import 'stdlib:X'` names the toolchain's stdlib, wherever the compile runs. A program importing stdlib:Text is
# built from a directory that holds a decoy stdlib/Text.jyt whose Text.upper answers 'DECOY'; the program must
# print the real Text.upper's answer. Found when a compile run from another checkout used that checkout's Text.jyt
# (stdlib/HeyParser.jyt
# hey_parser_stdlib_import_value tried the cwd-relative stdlib/X.jyt first).
#   Control: the same program built from a directory without a stdlib/ folder prints the real answer.
# Usage: sh test/gate_stdlib_import_root.sh   (needs make all)
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
for v in $(env | sed -n 's/^\(HEY_[A-Za-z0-9_]*\)=.*/\1/p'); do unset "$v"; done
WORK=$(mktemp -d "${TMPDIR:-/tmp}/gate-stdlib-root.XXXXXX")
trap 'rm -rf "$WORK"' EXIT
fail() { echo "gate_stdlib_import_root: FAIL: $*" >&2; exit 1; }
build() { # build DIR SOURCE OUTPUT LOG: compile from DIR
  (cd "$1" && env JYT_ROOT="$ROOT" JYT_STDLIB_PATH="$ROOT/stdlib" JYT_COMPILER_BUILD_DIR="$ROOT/build" \
    HEY_SELFC_SEED_COMPILER="$ROOT/build/jyt-toolchain" HEY_SELFC_RESOLVER="$ROOT/build/jyt-resolve" JYT_CACHE_HOME="$WORK/cache-$(basename "$1")" \
    "$ROOT/build/jyt-selfc" "$2" -o "$3") > "$4" 2>&1
}
program="import 'stdlib:Text'

program
  says Text.upper('real')
end
"
mkdir -p "$WORK/plain" "$WORK/decoy/stdlib"
printf '%s' "$program" > "$WORK/plain/main.jyt"
printf '%s' "$program" > "$WORK/decoy/main.jyt"
cat > "$WORK/decoy/stdlib/Text.jyt" <<'HEY'
module Text
  fn upper(value)
    return 'DECOY'
  end
end
HEY

build "$WORK/plain" main.jyt "$WORK/plain/main" "$WORK/plain.log" || { cat "$WORK/plain.log" >&2; fail 'the control program did not build'; }
[ "$("$WORK/plain/main")" = 'REAL' ] || fail "control: printed $("$WORK/plain/main")"
echo "ok   control: built where no stdlib/ folder exists, Text.upper is the toolchain's (REAL)"

build "$WORK/decoy" main.jyt "$WORK/decoy/main" "$WORK/decoy.log" || { cat "$WORK/decoy.log" >&2; fail 'the program did not build beside a decoy stdlib/'; }
got=$("$WORK/decoy/main")
[ "$got" = 'REAL' ] || fail "built beside a decoy stdlib/Text.jyt, the program printed $got: stdlib:Text resolved to the cwd's folder"
echo "ok   built beside a decoy stdlib/Text.jyt, stdlib:Text is still the toolchain's (REAL)"
echo "gate_stdlib_import_root: PASS"
