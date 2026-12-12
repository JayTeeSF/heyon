#!/usr/bin/env bash
# `list + list` concatenates lists across both compiled MIR targets (LLVM and C); a list plus a known non-list value
# is refused at compile time instead of being stringified (Maintainer decision 2026-11-20).
set -euo pipefail
root="$(CDPATH='' cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$root"
work="${HEY_LIST_PLUS_WORK:-$root/build/gate-list-plus}"
pipeline="${JYT_SELFC_BOOTSTRAP_PIPELINE:-$root/build/jyt-selfc-pipeline-product}"
runtime="${HEY_LIST_PLUS_RUNTIME_OBJECT:-$root/build/jyt_runtime.o}"
fixtures=test/fixtures/list_plus
rm -rf "$work"; mkdir -p "$work"
export XDG_CACHE_HOME="$work/cache" JYT_HTGZ_KEEP_CACHE_HOME=0 HTGZ_KEEP_CACHE_HOME=0
source libexec/htgz-env.sh
read -r -a tls_libs <<< "$(bin/subcmds/jayotee-openssl-flags libs)"
platform_libs=()
if [ "$(uname -s)" = Linux ]; then platform_libs=(-ldl -lm); fi
fail() { printf 'list plus gate failed: %s\n' "$*" >&2; exit 1; }

"$pipeline" compile-llvm "$fixtures/concat.jyt" "$work/concat.ll" || fail 'concat fixture did not compile to LLVM'
"${JYT_LLVM_CC:-clang}" -Wno-override-module -pthread "$work/concat.ll" "$runtime" \
  "${tls_libs[@]}" "${platform_libs[@]}" -o "$work/concat"
JYT_RC_ASSERT=1 "$work/concat" >"$work/compiled.out" 2>"$work/compiled.err" || { cat "$work/compiled.err" >&2; fail 'LLVM lane exited nonzero'; }
diff -u "$fixtures/concat.expected" "$work/compiled.out" >&2 || fail 'LLVM lane output differs'
[ ! -s "$work/compiled.err" ] || { cat "$work/compiled.err" >&2; fail 'LLVM lane wrote diagnostics'; }

"$pipeline" compile-c "$fixtures/concat.jyt" "$work/concat.c" || fail 'concat fixture did not compile to C'
"${HEY_CC:-cc}" -std=c11 -pthread "$work/concat.c" "$runtime" \
  "${tls_libs[@]}" "${platform_libs[@]}" -o "$work/concat-c"
JYT_RC_ASSERT=1 "$work/concat-c" >"$work/c.out" 2>"$work/c.err" || { cat "$work/c.err" >&2; fail 'C lane exited nonzero'; }
diff -u "$fixtures/concat.expected" "$work/c.out" >&2 || fail 'C lane output differs'
[ ! -s "$work/c.err" ] || { cat "$work/c.err" >&2; fail 'C lane wrote diagnostics'; }

if "$pipeline" compile-llvm "$fixtures/refuse.jyt" "$work/refuse.ll" >"$work/refuse.out" 2>&1; then
  fail 'list + Int compiled instead of being refused'
fi
grep -q 'list' "$work/refuse.out" || { cat "$work/refuse.out" >&2; fail 'refusal does not name the list operand'; }
printf 'list_plus_concatenates=llvm+c PASS\n'
