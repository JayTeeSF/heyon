#!/usr/bin/env sh
set -eu

ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
. "$ROOT/libexec/htgz-env.sh"
ROOT="$HTGZ_ROOT"

OUT='build/selfc-warn-boxed-concat'
LOG="$OUT.log"
ERR="$OUT.err"
rm -rf "$OUT" "$OUT.work" "$OUT.ll" "$LOG" "$ERR" "$OUT.stdout" "$OUT.stderr"
mkdir -p "$OUT.work"

SOURCE=test/fixtures/compiler/llvm_warn_boxed_concat.jyt
PIPELINE="${PIPELINE:-$ROOT/build/jyt-selfc-pipeline-product}"
if ! "$PIPELINE" resolve-source "$SOURCE" "$OUT.work/1.admitted.json" >"$LOG" 2>"$ERR" ||
   ! "$PIPELINE" emit-hir "$OUT.work/1.admitted.json" "$OUT.work/2.hir.json" >>"$LOG" 2>>"$ERR" ||
   ! "$PIPELINE" lower-mir "$OUT.work/2.hir.json" "$OUT.work/3.mir.json" >>"$LOG" 2>>"$ERR" ||
   ! "$PIPELINE" plan-mir "$OUT.work/3.mir.json" "$OUT.work/5.physical.mir.json" >>"$LOG" 2>>"$ERR" ||
   ! "$PIPELINE" own-mir "$OUT.work/5.physical.mir.json" "$OUT.work/6.owned.mir.json" >>"$LOG" 2>>"$ERR" ||
   ! "$PIPELINE" verify-mir "$OUT.work/6.owned.mir.json" "$OUT.work/7.verified.mir.json" >>"$LOG" 2>>"$ERR" ||
   ! "$PIPELINE" emit-llvm "$OUT.work/7.verified.mir.json" "$OUT.ll" >>"$LOG" 2>>"$ERR" ||
   ! "$ROOT/bin/jayotee" link-ll "$OUT.ll" -o "$OUT" >>"$LOG" 2>>"$ERR"; then
  printf '%s\n' 'FAIL: JytMirLlvm could not build the boxed-warning fixture' >&2
  cat "$LOG" "$ERR" >&2
  exit 1
fi

failed=0
grep -x 'llvm_input=hey-llvm-text runtime_object=linked' "$LOG" >/dev/null || failed=1
test -x "$OUT" || failed=1
if [ "$failed" -eq 0 ]; then
  "$OUT" >"$OUT.stdout" 2>"$OUT.stderr" || failed=1
fi
if [ "$failed" -eq 0 ]; then
  grep -x 'warn-concat-ok' "$OUT.stdout" >/dev/null || failed=1
  grep -x 'hey-selfc-fingerprint: term=tokenizer hash=green path=stdlib/JytTokens.jyt' "$OUT.stderr" >/dev/null || failed=1
fi

if [ "$failed" -ne 0 ]; then
  printf '%s\n' 'FAIL: boxed concatenated warning did not remain on the JytMirLlvm path' >&2
  printf '%s\n' '--- fixture build stdout ---' >&2
  cat "$LOG" >&2
  printf '%s\n' '--- fixture build stderr ---' >&2
  cat "$ERR" >&2
  printf '%s\n' '--- app stdout ---' >&2
  cat "$OUT.stdout" 2>/dev/null >&2 || true
  printf '%s\n' '--- app stderr ---' >&2
  cat "$OUT.stderr" 2>/dev/null >&2 || true
  exit 1
fi

printf '%s\n' 'PASS: JytMirLlvm lowers boxed concatenated warnings without fallback'
