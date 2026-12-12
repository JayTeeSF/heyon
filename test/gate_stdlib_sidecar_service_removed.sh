#!/usr/bin/env sh
# Object exports and the executable protocol are the retired service surface.
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
OUT="$(mktemp -d "$ROOT/build/sidecar-service.XXXXXX")"
nm -g build/jyt_runtime.o > "$OUT/symbols.txt"
if grep -E '[[:space:]]_?hey_llvm_stdlib_json_call$' "$OUT/symbols.txt" >/dev/null; then
  echo 'FAIL: runtime still exports the stdlib interpreter service' >&2
  exit 1
fi
# The product launcher refuses the protocol word (formerly asked of build/heyc; stage 0 deleted).
if bin/jayotee stdlib-sidecar-loop </dev/null > "$OUT/launcher.log" 2>&1; then
  echo 'FAIL: the hey launcher still accepts the stdlib sidecar protocol' >&2
  exit 1
fi
grep -q 'file not found\|not a .jyt source file\|unknown\|unsupported' "$OUT/launcher.log" || {
  cat "$OUT/launcher.log" >&2; exit 1;
}
printf 'stdlib_sidecar_service_removed=PASS evidence=%s\n' "$OUT"
