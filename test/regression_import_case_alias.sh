#!/usr/bin/env sh
set -eu

ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"

BUILD_DIR="build/regression-import-case-alias"
rm -rf "$BUILD_DIR"
mkdir -p "$BUILD_DIR"

OK_COLON="zzcase_ok_colon_$$.jyt"
OK_PATH="zzcase_ok_path_$$.jyt"
BAD_COLON="zzcase_bad_colon_$$.jyt"
BAD_PATH="zzcase_bad_path_$$.jyt"
trap 'rm -f "$ROOT/$OK_COLON" "$ROOT/$OK_PATH" "$ROOT/$BAD_COLON" "$ROOT/$BAD_PATH"' EXIT HUP INT TERM

printf "import 'stdlib:Reflection'\nprogram\n  says 1\nend\n" > "$OK_COLON"
printf "import 'stdlib/Reflection.jyt'\nprogram\n  says 1\nend\n" > "$OK_PATH"
printf "import 'stdlib:reflection'\nprogram\n  says 1\nend\n" > "$BAD_COLON"
printf "import 'stdlib/reflection.jyt'\nprogram\n  says 1\nend\n" > "$BAD_PATH"

interpret() {
  ./bin/jayotee "$1" 
}

selfc_emit_hir() {
  ./bin/jayotee tools/jyt_selfc_pipeline.jyt emit-hir "$1" "$2"
}

# Positive: canonical imports are accepted in both lanes and both forms.
[ "$(interpret "$OK_COLON")" = 1 ]
[ "$(interpret "$OK_PATH")" = 1 ]
selfc_emit_hir "$OK_COLON" "$BUILD_DIR/ok_colon.hir" >/dev/null
selfc_emit_hir "$OK_PATH" "$BUILD_DIR/ok_path.hir" >/dev/null

# Negative: a wrong-case import is rejected in both lanes and both forms, naming the offending and the canonical spelling -- these must fire on macOS, where fopen of the wrong-case path would otherwise succeed.
expect_mismatch() {
  fixture="$1"
  message="$2"
  tag="$3"
  if ./bin/jayotee "$fixture" >"$BUILD_DIR/${tag}_c.out" 2>"$BUILD_DIR/${tag}_c.err"; then
    echo "interpreted lane accepted case-aliased import: $fixture" >&2
    exit 1
  fi
  grep -Fq "$message" "$BUILD_DIR/${tag}_c.err"
  if selfc_emit_hir "$fixture" "$BUILD_DIR/${tag}.hir" >"$BUILD_DIR/${tag}_selfc.out" 2>"$BUILD_DIR/${tag}_selfc.err"; then
    echo "self-hosted lane accepted case-aliased import: $fixture" >&2
    exit 1
  fi
  grep -Fq "$message" "$BUILD_DIR/${tag}_selfc.err"
}

expect_mismatch "$BAD_COLON" "module casing mismatch: 'stdlib:reflection' vs canonical 'stdlib:Reflection'" "bad_colon"
expect_mismatch "$BAD_PATH" "module casing mismatch: 'stdlib/reflection.jyt' vs canonical 'stdlib/Reflection.jyt'" "bad_path"

printf '%s\n' 'import case-alias regression ok interpreted=true selfc=true colon_form=true path_form=true'
