#!/usr/bin/env sh
# Selfhost/LLVM build-lane gate for single quotes deep inside a '''heredoc''': the threshold is purely stack-limit / frame-size, so this gate PINS the stack to the default 8 MB (only ever lowering a soft limit, and printing what it got) or it needs a multi-kilobyte fixture and goes vacuous wherever the limit is raised.
set -eu

ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"

# Pin the stack to the default the defect was reported against.
ulimit -s 8192 2>/dev/null || true
STACK_KB="$(ulimit -s 2>/dev/null || echo unknown)"

SPEC="specs/language/1239_heredoc_deep_single_quote.jyt"
BUILD_DIR="build/regression-heredoc-deep-single-quote"

test -f "$SPEC" || { echo "fixture missing: $SPEC" >&2; exit 1; }

# The fixture must carry a quote past the threshold or this gate is vacuous, and the invariant is on the COLLAPSED heredoc content the line scanner sees rather than raw line length: reassemble each triple-quoted region and require one whose first single quote sits past byte 512.
awk 'BEGIN { T = sprintf("%c%c%c", 39, 39, 39); S = sprintf("%c", 39)
             deep = 0; inh = 0; content = "" }
{
  if (inh == 0) { p = index($0, T); if (p > 0) { inh = 1; content = substr($0, p + 3) } ; next }
  if ($0 == T) { k = index(content, S); if (k > 512) deep++; inh = 0; content = ""; next }
  content = content "\n" $0
}
END { if (deep < 1) {
        print "fixture carries no single quote past byte 512 of collapsed heredoc content" > "/dev/stderr"
        exit 1 } }' "$SPEC"

rm -rf "$BUILD_DIR"
mkdir -p "$BUILD_DIR"
# A missing product compiler is a failure, never a skip.
[ -x "$ROOT/build/jyt-selfc" ] || { echo 'heredoc deep single quote: build/jyt-selfc is missing; run make build/jyt-selfc' >&2; exit 1; }

# Interpreter lane (was always green; pins the expected lengths).
./bin/jayotee test "$SPEC" > "$BUILD_DIR/spec.out" 2>&1
grep -q '^PASS: ' "$BUILD_DIR/spec.out" || {
  echo 'compile-and-run lane did not pass' >&2; cat "$BUILD_DIR/spec.out" >&2; exit 1; }

# THE LANE UNDER TEST: selfhost/LLVM build. This is the one that exited 70.
./bin/jayotee build "$SPEC" -o "$BUILD_DIR/deep" > "$BUILD_DIR/build.log" 2>&1 || {
  echo 'selfc build lane rejected the deep-quote heredoc' >&2
  tail -5 "$BUILD_DIR/build.log" >&2
  exit 1
}

"$BUILD_DIR/deep" > "$BUILD_DIR/native.out" 2>&1

# Lengths: filler + newline + "one 'quoted' word" == N + 18 for N in 420 430 512 1200.
printf '%s\n' 438 448 530 1218 > "$BUILD_DIR/expected.out"
diff -u "$BUILD_DIR/expected.out" "$BUILD_DIR/native.out"

printf '%s\n' "heredoc deep single quote ok stack_kb=$STACK_KB interpreted=true selfc_build=true offsets=420,430,512,1200"
