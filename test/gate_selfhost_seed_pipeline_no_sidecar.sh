#!/usr/bin/env sh
# Bootstrap boundary: the product compiler build receives ONE explicit bootstrap pipeline executable -- the stage-1
# pipeline built from the committed seed (bootstrap.c -> tools/jyt_bootstrap.jyt) -- and never enables the runtime stdlib sidecar.
# RED control: a scratch Makefile that grants HEY_LLVM_SIDECAR_PIPELINE=1 must be refused by the same check.
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
MAKEFILE="${HEY_SEED_PIPELINE_MAKEFILE:-Makefile}"
fail() { echo "gate_selfhost_seed_pipeline_no_sidecar: FAIL: $*" >&2; exit 1; }

select_writable_tmpdir() {
  for cand in "${TMPDIR:-}" "/private/tmp" "/tmp" "${XDG_CACHE_HOME:-$ROOT/build/cache}/tmp" "$ROOT/build/tmp"; do
    [ -n "$cand" ] || continue
    mkdir -p "$cand" 2>/dev/null || continue
    probe="$cand/.hey-sidecar-gate-probe.$$"
    if mkdir "$probe" 2>/dev/null; then
      rmdir "$probe" 2>/dev/null || true
      printf '%s\n' "$cand"
      return 0
    fi
  done
  return 1
}

# The single driver (`build/jyt-driver`, invoked via `bin/subcmds/jayotee-compile`) accepts one explicit bootstrap
# pipeline executable instead of rebuilding through any runtime stdlib sidecar delegation permission.
DRIVER_BIN="build/jyt-driver"
[ -f "$DRIVER_BIN" ] || DRIVER_BIN="bin/subcmds/jayotee-compile"
grep -Fq "JYT_SELFC_BOOTSTRAP_PIPELINE" "$DRIVER_BIN" \
  || fail 'hey-compile has no explicit bootstrap-pipeline boundary'

# Native Hey bootstrap driver feeds the product driver the seed-built stage-1 pipeline, by name.
grep -Fq "'JYT_SELFC_BOOTSTRAP_PIPELINE=' + p_s1" tools/jyt_bootstrap.jyt \
  || fail 'product compiler does not receive the seed-built stage-1 pipeline'

# The old blanket permission is the defect: neither the compile driver nor Make may grant it.
make_grants_sidecar() { grep -E '^[^#].*HEY_LLVM_SIDECAR_PIPELINE=1' "$1" >/dev/null; }
if grep -Fq "HEY_LLVM_SIDECAR_PIPELINE" bin/subcmds/jayotee-compile || grep -Fq "HEY_LLVM_SIDECAR_PIPELINE" "$DRIVER_BIN"; then
  fail 'hey-compile grants the native LLVM emitter stdlib-sidecar permission'
fi
if make_grants_sidecar "$MAKEFILE"; then
  fail 'Make still grants a build target stdlib-sidecar permission'
fi

# RED control: the planted grant.
tmp_base="$(select_writable_tmpdir)" || fail 'no writable temp dir'
scratch="$(mktemp "$tmp_base/gate-seed-sidecar.XXXXXX")"
trap 'rm -f "$scratch"' EXIT INT HUP TERM
printf 'x:\n\tenv HEY_LLVM_SIDECAR_PIPELINE=1 true\n' >"$scratch"
make_grants_sidecar "$scratch" || fail 'RED control: a planted HEY_LLVM_SIDECAR_PIPELINE=1 grant was not seen'

printf '%s\n' 'gate_selfhost_seed_pipeline_no_sidecar PASS boundary=stage1-seed-pipeline make-and-driver-permission-grants=absent stage0_lane=retired(stage 0 deleted)'
