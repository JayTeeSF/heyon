#!/usr/bin/env sh
# Darwin/Guard Malloc arm: never run a guarded binary through SIP-restricted `/usr/bin/time` (dyld strips DYLD_* and the child runs unguarded), so this gate reads EXIT CODES and STDOUT only and never memory; every cell also checks the computed answer because a premature free landing in valid memory is a WRONG ANSWER at rc=0.
set -eu

REPO_ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$REPO_ROOT"
. ./libexec/htgz-env.sh
JYT_NO_RUNTIME_OBJECT_CACHE=1; export JYT_NO_RUNTIME_OBJECT_CACHE

# The product (bin/jayotee build) builds every fixture (formerly build/heyc; stage 0 deleted).
HEY="$REPO_ROOT/bin/jayotee"
BUILD_DIR="${BUILD_DIR:-$REPO_ROOT/build/gate-value-boundary-sanitiser}"
GMALLOC=/usr/lib/libgmalloc.dylib
ITERS=20000

fail() { printf 'RED: %s\n' "$*" >&2; exit 1; }

if [ "$(uname -s)" != Darwin ]; then
  printf '%s\n' 'NOT MEASURED ON THIS PLATFORM -- this is an unmeasured platform, NOT a measured defect.' >&2
  printf '%s\n' 'This is the DARWIN sanitiser arm and it asserts Guard Malloc, which does not exist here.' >&2
  printf '%s\n' 'The Linux arm is ASan/LSan over a sanitiser-instrumented runtime build and is owed by the' >&2
  printf '%s\n' '`linux` seat. Do not record this exit as evidence of a leak, a double free, or a repair.' >&2
  exit 1
fi
if [ ! -r "$GMALLOC" ]; then fail "the instrument is missing: $GMALLOC is not readable"; fi
[ -x "$REPO_ROOT/build/jyt-selfc" ] || fail "build/jyt-selfc is missing (run make)"
rm -rf "$BUILD_DIR"; mkdir -p "$BUILD_DIR"

# RC is SET, not returned: `$?` after `if ! cmd` is the inverted status and would report a fault as rc=0, the one answer this gate must never produce.
RC=0
guarded() { # guarded <exe> <stdout-file> <stderr-file>; sets RC
  RC=0
  DYLD_INSERT_LIBRARIES="$GMALLOC" MALLOC_STRICT_SIZE=1 "$1" >"$2" 2>"$3" || RC=$?
}

# CELL 0 [INSTRUMENT LIVE -- USE AFTER FREE] -- prove the UAF READ specifically (plain malloc lets it through silently); if it does not fault, REFUSE rather than report anything about the compiler.
cat > "$BUILD_DIR/uaf.c" <<'EOF'
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
int main(void) {
  volatile long *p = malloc(32);
  memset((void *)p, 0x41, 32);
  free((void *)p);
  printf("read back %lx\n", p[0]);   /* use-after-free READ */
  return 0;
}
EOF
if ! cc -O0 -o "$BUILD_DIR/uaf" "$BUILD_DIR/uaf.c" 2>"$BUILD_DIR/uaf.cc.log"; then
  fail "cell0 could not build the instrument probe: $(tail -1 "$BUILD_DIR/uaf.cc.log")"
fi
if ! "$BUILD_DIR/uaf" >"$BUILD_DIR/uaf.plain.out" 2>&1; then
  fail 'cell0 the UAF probe faulted WITHOUT the instrument -- it is not the silent shape this cell needs'
fi
guarded "$BUILD_DIR/uaf" "$BUILD_DIR/uaf.g.out" "$BUILD_DIR/uaf.g.err"
if [ "$RC" -eq 0 ]; then
  printf 'cell0 THE INSTRUMENT IS NOT ENGAGED. A use-after-free READ ran to completion at rc=0\n' >&2
  printf 'cell0 under DYLD_INSERT_LIBRARIES=%s MALLOC_STRICT_SIZE=1.\n' "$GMALLOC" >&2
  printf 'cell0 REFUSING to report on the compiler: every result below would be vacuous.\n' >&2
  fail 'cell0 Guard Malloc did not fault on a use-after-free read'
fi
printf 'cell0=PASS[instrument] use-after-free READ: rc=0 and silent unguarded, rc=%s guarded\n' "$RC"

# CELL 1 [INSTRUMENT LIVE -- DOUBLE FREE] -- the other direction a bad ownership fix fails in, proved separately.
cat > "$BUILD_DIR/dbl.c" <<'EOF'
#include <stdlib.h>
int main(void) {
  void *p = malloc(32);
  free(p);
  free(p);            /* double free */
  return 0;
}
EOF
if ! cc -O0 -o "$BUILD_DIR/dbl" "$BUILD_DIR/dbl.c" 2>"$BUILD_DIR/dbl.cc.log"; then
  fail "cell1 could not build the double-free probe: $(tail -1 "$BUILD_DIR/dbl.cc.log")"
fi
guarded "$BUILD_DIR/dbl" "$BUILD_DIR/dbl.g.out" "$BUILD_DIR/dbl.g.err"
if [ "$RC" -eq 0 ]; then
  fail 'cell1 Guard Malloc did not fault on a DOUBLE FREE -- the instrument is not engaged'
fi
printf 'cell1=PASS[instrument] double free faults under the instrument, rc=%s\n' "$RC"

# CELL 2 [A RESTRICTED WRAPPER DISABLES THE INSTRUMENT] -- asserted three ways (flag, rc=0, absent banner); if a future macOS stops stripping DYLD_*, this cell fails and it is not a compiler result either way.
if ! ls -lO /usr/bin/time 2>/dev/null | grep -q restricted; then
  fail 'cell2 /usr/bin/time is no longer flagged restricted -- re-derive the stripping claim before trusting any wrapped measurement'
fi
if ! DYLD_INSERT_LIBRARIES="$GMALLOC" MALLOC_STRICT_SIZE=1 \
     /usr/bin/time -l "$BUILD_DIR/uaf" >"$BUILD_DIR/uaf.w.out" 2>"$BUILD_DIR/uaf.w.err"; then
  fail 'cell2 the UAF probe faulted THROUGH /usr/bin/time -- the stripping behaviour changed; re-derive it'
fi
if grep -q GuardMalloc "$BUILD_DIR/uaf.w.err"; then
  fail 'cell2 the instrument banner appeared THROUGH the restricted wrapper -- the stripping behaviour changed'
fi
printf '%s\n' 'cell2=PASS[wrapper-trap] the same UAF exits 0 with no banner through SIP-restricted /usr/bin/time: never measure a sanitiser run through it'

# Keep these fixtures identical in shape to value_boundary_box_leak's cells (same decls, same call expression) so both arms measure the SAME boundaries; only the iteration count differs, because double-free/UAF are per-call faults.
emit() { # emit <name> <decls> <call-expr>
  cat > "$BUILD_DIR/$1.jyt" <<EOF
$2
program
  let i = 0
  let n = 0
  let s = 'ABCDEFGH'
  let v = 42
  let xs = [1, 2]
  while i < $ITERS
    set n = n + $3
    set i = i + 1
  end
  says n
end
EOF
  if ! "$HEY" build "$BUILD_DIR/$1.jyt" -o "$BUILD_DIR/$1" >"$BUILD_DIR/$1.build.log" 2>&1; then
    fail "$1 did not build: $(tail -1 "$BUILD_DIR/$1.build.log")"
  fi
}

# CELL 3 [THE INSTRUMENT IS LIVE INSIDE A HEY-COMPILED BINARY] -- interposition is per-process, so the C probe proves nothing here; the banner in this fixture's own stderr is the direct evidence.
emit strArg 'fn hs(x)
  return 7
end' 'hs(s)'
guarded "$BUILD_DIR/strArg" "$BUILD_DIR/strArg.g.out" "$BUILD_DIR/strArg.g.err"
if [ "$RC" -ne 0 ]; then
  fail "cell3 the strArg fixture faulted under the instrument at rc=$RC -- see $BUILD_DIR/strArg.g.err"
fi
if ! grep -q GuardMalloc "$BUILD_DIR/strArg.g.err"; then
  printf 'cell3 NO INSTRUMENT BANNER in a Hey-compiled binary run.\n' >&2
  printf 'cell3 The C probe faulted, so the library works -- but it did not load into THIS image,\n' >&2
  printf 'cell3 so nothing below tests a guarded process. REFUSING.\n' >&2
  fail 'cell3 Guard Malloc did not load into a heyc-built binary'
fi
printf '%s\n' 'cell3=PASS[reaches-hey] the instrument loads into a heyc-built binary, proved by its own banner'

# CELL 4 [THE REGISTERED SHAPES ARE CLEAN UNDER THE INSTRUMENT] -- these still LEAK today; what is asserted is that they do not ALSO free too much, and `aliased` is the sharp one (a caller-side release rule that fails to exclude it is a double free).
shape() { # shape <name> <per-iter> <decls> <call-expr>
  _n="$1"; _want=$(( $2 * ITERS ))
  [ -f "$BUILD_DIR/$_n" ] || emit "$_n" "$3" "$4"
  guarded "$BUILD_DIR/$_n" "$BUILD_DIR/$_n.g.out" "$BUILD_DIR/$_n.g.err"
  if [ "$RC" -ne 0 ]; then
    printf 'cell4 %s FAULTED under the instrument, rc=%s\n' "$_n" "$RC" >&2
    tail -3 "$BUILD_DIR/$_n.g.err" >&2
    fail "cell4 $_n frees too much: this is a double free or use-after-free, which is worse than the leak"
  fi
  _got="$(cat "$BUILD_DIR/$_n.g.out")"
  if [ "$_got" != "$_want" ]; then
    fail "cell4 $_n exited 0 under the instrument but answered $_got, wanted $_want -- a premature free landing in still-valid memory gives a WRONG ANSWER at rc=0"
  fi
  printf 'cell4_%-9s rc=0 answer=%s  clean under the instrument\n' "$_n" "$_got"
}

shape strArg   7 'fn hs(x)
  return 7
end' 'hs(s)'
shape intArg   7 'fn hi(y)
  if y == nil
    return 0
  end
  return 7
end' 'hi(v)'
shape nilBox   1 'fn nb(b)
  if b == nil
    return 0
  end
  return 1
end' 'nb(xs)'
shape boxedRet 1 'fn br(b)
  return b[0]
end' 'br(xs)'
shape i64Ret   1 'fn r1(b)
  let q = b[0]
  return 1
end' 'r1(xs)'
shape aliased  1 'fn al(b)
  if b == nil
    return 0
  end
  return 1
end' 'al(xs)'
printf '%s\n' 'cell4=PASS[baseline] all four registered leak shapes, the callee-local control and the aliased site are free of double-free and use-after-free'

# CELL 5 [FALSIFICATION] -- inject a premature release into a heap-boxed fixture's LLVM IR (release COUNT unchanged, only the LIFETIME wrong) so the tracked tree is never mutated; must exit non-zero if no injection site is found.
cat > "$BUILD_DIR/premature_src.jyt" <<EOF
fn al(b)
  return b[0]
end
program
  let i = 0
  let n = 0
  let xs = push([1], 2)
  while i < $ITERS
    set n = n + al(xs)
    set i = i + 1
  end
  says n
end
EOF

if ! "$REPO_ROOT/build/jyt-selfc-pipeline-product" compile-llvm "$BUILD_DIR/premature_src.jyt" "$BUILD_DIR/premature.ll" \
     >"$BUILD_DIR/premature.build.log" 2>&1; then
  printf 'cell5 could not compile premature_src.jyt: %s\n' "$(tail -2 "$BUILD_DIR/premature.build.log")" >&2
  fail 'cell5 compile-llvm failed'
fi

ruby -e '
  ll = File.read(ARGV[0])
  pushes = ll.scan(/^(\s*(%[A-Za-z0-9_.]+)\s*=\s*call ptr @jyt_llvm_array_push_i64_owned\([^\n]*\))$/m)
  abort("premature-release: NO PUSH SITE") if pushes.empty?
  full_ln, reg = pushes.last
  rel_rx = /^\s*call void @jyt_llvm_release_value_ptr\(ptr #{Regexp.escape(reg)}\)\s*\n/
  abort("premature-release: NO RELEASE SITE FOR #{reg}") unless ll.sub!(rel_rx, "")
  ll.sub!(full_ln, "#{full_ln}\n  call void @jyt_llvm_release_value_ptr(ptr #{reg})")
  File.write(ARGV[0], ll)
' "$BUILD_DIR/premature.ll" >>"$BUILD_DIR/premature.build.log" 2>&1 \
  || fail "cell5 could not inject premature release: $(tail -2 "$BUILD_DIR/premature.build.log")"

if ! "$HEY" link-ll "$BUILD_DIR/premature.ll" -o "$BUILD_DIR/premature" \
     >>"$BUILD_DIR/premature.build.log" 2>&1; then
  printf 'cell5 could not link injected IR: %s\n' "$(tail -2 "$BUILD_DIR/premature.build.log")" >&2
  fail 'cell5 the injected-defect link failed'
fi

# The plain runs are OBSERVED AND REPORTED, never asserted: this binary is UB and measurably non-deterministic (rc=0 ten of ten, correct answer twice), and demanding the correct answer here once made the gate itself flaky.
PLAIN_SILENT=0; PLAIN_ANSWERS=''
for _i in 1 2 3; do
  if "$BUILD_DIR/premature" >"$BUILD_DIR/premature.plain.$_i.out" 2>/dev/null; then
    PLAIN_SILENT=$(( PLAIN_SILENT + 1 ))
    PLAIN_ANSWERS="$PLAIN_ANSWERS $(cat "$BUILD_DIR/premature.plain.$_i.out")"
  else
    PLAIN_ANSWERS="$PLAIN_ANSWERS rc$?"
  fi
done

# THE ASSERTION. Everything above is observation; this is the falsification.
guarded "$BUILD_DIR/premature" "$BUILD_DIR/premature.g.out" "$BUILD_DIR/premature.g.err"
if [ "$RC" -eq 0 ]; then
  printf 'cell5 THE ARM DOES NOT CATCH A PREMATURE RELEASE.\n' >&2
  printf 'cell5 A box released at its store and read by %s subsequent calls ran clean under the\n' "$ITERS" >&2
  printf 'cell5 instrument, so cell4 passing means nothing and this gate cannot refuse a bad fix.\n' >&2
  fail 'cell5 use-after-free of a boxed call operand went undetected'
fi
printf 'cell5=PASS[falsification] premature release: guarded rc=%s CAUGHT; unguarded %s/3 runs exited 0, answers{%s } -- UB, so the answer is not asserted\n' \
  "$RC" "$PLAIN_SILENT" "$PLAIN_ANSWERS"
if [ "$PLAIN_SILENT" -eq 0 ]; then
  printf 'cell5 NOTE: no plain run exited 0 this time. The defect happened to be visible without the\n' >&2
  printf 'cell5 instrument on this machine today; that is luck, not coverage, and does not weaken the\n' >&2
  printf 'cell5 result above. It is reported rather than failed because UB is not required to hide.\n' >&2
fi

printf '%s\n' 'PASS: the Darwin sanitiser arm is LIVE (faults on a UAF read and on a double free,'
