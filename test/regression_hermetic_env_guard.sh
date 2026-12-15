#!/usr/bin/env sh
# REGRESSION: libexec/hey-hermetic-env.sh must REFUSE a foreign Hey checkout, and must keep passing a clean one.
#
# THE INCIDENT THIS PINS. A shell carrying $HOME/dev/hey-lang on PATH and in HEY_STDLIB_PATH
# compiled a whole slice's measurements against THAT checkout's stdlib. Nothing failed; the runs simply
# measured another compiler. It surfaced only because one error message happened to print a foreign absolute
# path. A guard nobody can prove REJECTS anything is not a guard, so every cell below INJECTS the hazard and
# requires a non-zero exit -- and the clean cell requires that the guard is not simply refusing everything.
set -eu

ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
# The foreign name must differ from this checkout's own folder name: on Linux the SDK itself is
# $HOME/dev/hey-lang, and a path naming this checkout is, correctly, not foreign.
FOREIGN_NAME=hey-lang-foreign-probe
[ "${ROOT##*/}" != "$FOREIGN_NAME" ] || FOREIGN_NAME=hey-lang-foreign-probe-2
FOREIGN="$HOME/dev/$FOREIGN_NAME"
GUARD="$ROOT/libexec/hey-hermetic-env.sh"

fail() { printf 'RED: %s\n' "$*" >&2; exit 1; }
[ -f "$GUARD" ] || fail "missing $GUARD"

# Run the guard in a FRESH shell under a caller-supplied environment; echo its exit status.
# `env -i` is deliberate: each cell states its entire environment, so no cell can pass by accident.
guard_status() {
  # `set +e` around the probe: a REFUSAL is the expected result in most cells, and under `set -e` the
  # non-zero exit would abort this script before the status could be inspected.
  set +e
  env -i HOME="$HOME" TERM=dumb HEY_HERMETIC_QUIET=1 "$@" \
    /bin/sh -c "cd '$ROOT' && . ./libexec/hey-hermetic-env.sh" >/dev/null 2>&1
  _gs=$?
  set -e
  printf '%s' "$_gs"
}

# -- CELL 0 [CLEAN PASSES] -------------------------------------------------------------------------------
# Without this the suite would pass with a guard that rejects unconditionally.
clean="$(guard_status PATH=/usr/bin:/bin)"
[ "$clean" = 0 ] || fail "cell0 the guard REFUSED a clean environment (exit $clean); it would reject everything"
printf 'cell0=PASS[clean] a clean environment is accepted\n'

# -- CELL 1 [FOREIGN HEY_STDLIB_PATH] --------------------------------------------------------------------
s="$(guard_status PATH=/usr/bin:/bin HEY_STDLIB_PATH="$FOREIGN/stdlib")"
[ "$s" != 0 ] || fail "cell1 a foreign HEY_STDLIB_PATH ($FOREIGN/stdlib) was ACCEPTED"
printf 'cell1=PASS[stdlib] a foreign HEY_STDLIB_PATH is refused\n'

# -- CELL 2 [FOREIGN PATH ENTRY IS PURGED, NOT INHERITED] ------------------------------------------------
# PATH is the one hazard the guard REPAIRS rather than refuses, so assert the repair itself: after sourcing,
# no foreign entry may remain. htgz-env.sh alone fails this -- it only outranks the foreign entry.
left="$(env -i HOME="$HOME" TERM=dumb HEY_HERMETIC_QUIET=1 PATH="$FOREIGN/build:$FOREIGN/bin:/usr/bin:/bin" \
  /bin/sh -c "cd '$ROOT' && . ./libexec/hey-hermetic-env.sh >/dev/null 2>&1 && printf '%s' \"\$PATH\"" \
  | tr ':' '\n' | grep -c "$FOREIGN_NAME" || true)"
[ "$left" = 0 ] || fail "cell2 $left foreign PATH entries survived the guard"
printf 'cell2=PASS[path] foreign PATH entries are purged, not merely outranked\n'

# -- CELL 3 [htgz-env.sh OVERRIDES, AND THAT IS ITS PURPOSE] ---------------------------------------------
# ~/.config/hey/env.sh (written by the installer) legitimately points HEY_ROOT/HEY_STDLIB_PATH/
# HEY_COMPILER_BUILD_DIR at the INSTALLED SDK, and .bash_profile's htgz_run() sources libexec/htgz-env.sh
# precisely to make THIS checkout authoritative instead. So htgz-env.sh must keep OVERRIDING silently -- an
# earlier revision of this work made it exit 65 on a foreign variable, which would have broken htgz_run and
# the installed SDK both. What it must ALSO do, and did not, is purge foreign PATH entries.
ov="$(env -i HOME="$HOME" TERM=dumb PATH="$FOREIGN/build:$FOREIGN/bin:/usr/bin:/bin" \
  HEY_ROOT="$FOREIGN" HEY_STDLIB_PATH="$FOREIGN/stdlib" HEY_COMPILER_BUILD_DIR="$FOREIGN/build" \
  /bin/sh -c "cd '$ROOT' && . ./libexec/htgz-env.sh >/dev/null 2>&1; printf '%s|%s|%s' \"\$?\" \"\$HEY_STDLIB_PATH\" \"\$(printf '%s' \"\$PATH\" | tr ':' '\n' | grep -c $FOREIGN_NAME)\"")"
[ "${ov%%|*}" = 0 ] || fail "cell3 htgz-env.sh REFUSED the installed-SDK environment; that breaks htgz_run and the SDK"
case "$ov" in *"|$ROOT/stdlib|"*) ;; *) fail "cell3 htgz-env.sh did not override HEY_STDLIB_PATH to this checkout: $ov" ;; esac
[ "${ov##*|}" = 0 ] || fail "cell3 htgz-env.sh left ${ov##*|} foreign PATH entries; the prepend only outranks them"
printf 'cell3=PASS[override] htgz-env.sh overrides to this checkout and purges foreign PATH entries, as htgz_run needs\n'

# -- CELL 3b [ANOTHER CHECKOUT SOURCING THIS SAME FILE IS UNAFFECTED] ------------------------------------
# libexec/htgz-env.sh is COMMITTED, so the installed SDK gets this file too. A checkout sourcing its OWN copy must
# keep its own PATH and its own stdlib -- the purge is relative to whichever ROOT is sourcing it, never to a
# hard-coded directory.
sim="$(mktemp -d)/hey-lang-simulated-sdk"
mkdir -p "$sim/bin" "$sim/libexec" "$sim/stdlib" "$sim/build"
cp "$ROOT/libexec/htgz-env.sh" "$sim/libexec/htgz-env.sh"
sim_out="$(env -i HOME="$HOME" TERM=dumb PATH="$sim/build:$sim/bin:/usr/bin:/bin" \
  /bin/sh -c "cd '$sim' && . ./libexec/htgz-env.sh >/dev/null 2>&1; printf '%s|%s|%s' \"\$?\" \"\$HEY_STDLIB_PATH\" \"\$(printf '%s' \"\$PATH\" | tr ':' '\n' | grep -c simulated-sdk)\"")"
[ "${sim_out%%|*}" = 0 ] || fail "cell3b another checkout could not source its own htgz-env.sh: $sim_out"
case "$sim_out" in *"|$sim/stdlib|"*) ;; *) fail "cell3b another checkout did not get its OWN stdlib: $sim_out" ;; esac
[ "${sim_out##*|}" = 2 ] || fail "cell3b another checkout lost its own PATH entries: $sim_out"
rm -rf "$(dirname "$sim")"
printf 'cell3b=PASS[sdk-safe] a different checkout sourcing this same file keeps its own stdlib and PATH\n'

# -- CELL 3c [A GATE THAT MUST NOT MEASURE THE WRONG COMPILER STILL REFUSES] -----------------------------
# Refusal is opt-in per entrypoint, via libexec/hey-hermetic-env.sh. Prove a real gate that sources it stops
# BEFORE compiling rather than quietly measuring another checkout -- which is the failure this all came from.
gate_status="$(set +e; env -i HOME="$HOME" TERM=dumb PATH=/usr/bin:/bin HEY_STDLIB_PATH="$FOREIGN/stdlib" \
  /bin/sh -c "cd '$ROOT' && sh test/gate_receiver_form_identity.sh" >/dev/null 2>&1; printf '%s' "$?")"
[ "$gate_status" != 0 ] || fail "cell3c a strict-guarded gate PROCEEDED under a foreign HEY_STDLIB_PATH"
printf 'cell3c=PASS[strict-gate] a gate sourcing the strict guard refuses a foreign environment (exit %s)\n' "$gate_status"

# -- CELL 4 [ARBITRARY FOREIGN HEY_* VARIABLE] -----------------------------------------------------------
# The scan is driven by `env`, not by a hand-kept list, so a variable nobody enumerated is still caught.
s="$(guard_status PATH=/usr/bin:/bin HEY_SELFC_SEED_COMPILER="$FOREIGN/build/hey-toolchain")"
if [ "$s" = 0 ]; then
  # htgz-env.sh unsets this particular one; prove the scan catches a name it does NOT know about.
  s2="$(guard_status PATH=/usr/bin:/bin HEY_SOME_FUTURE_TOOL="$FOREIGN/build/tool")"
  [ "$s2" != 0 ] || fail "cell4 an unenumerated foreign HEY_* variable was ACCEPTED"
  printf 'cell4=PASS[vars] an unenumerated foreign HEY_* variable is refused (the enumerated one is unset by htgz-env.sh)\n'
else
  printf 'cell4=PASS[vars] a foreign HEY_* variable is refused\n'
fi

# -- CELL 5 [GRANDCHILDREN CANNOT INHERIT] ---------------------------------------------------------------
# hey_hermetic_exec builds the child environment from `env -i`, so a foreign variable present in the PARENT
# shell must not reach a grandchild. This is the subprocess half of the guarantee.
seen="$(env -i HOME="$HOME" TERM=dumb HEY_HERMETIC_QUIET=1 PATH=/usr/bin:/bin \
  /bin/sh -c "cd '$ROOT' && . ./libexec/hey-hermetic-env.sh >/dev/null 2>&1 && HEY_FOREIGN_LEAK='$FOREIGN/x' && export HEY_FOREIGN_LEAK && hey_hermetic_exec /bin/sh -c 'env | grep -c $FOREIGN_NAME || true'" || true)"
[ "$seen" = 0 ] || fail "cell5 a grandchild saw $seen foreign reference(s) through hey_hermetic_exec"
printf 'cell5=PASS[subprocess] hey_hermetic_exec grandchildren inherit no foreign reference\n'


# -- CELL 6 [EXECUTABLE BOUNDARY: libexec/hey-hermetic-run] --------------------------------------------------
# The sourced guard is ADVISORY -- it returns a code the caller is trusted to read, and that trust broke for
# real: `. ./libexec/hey-hermetic-env.sh >/dev/null 2>&1` swallowed a RED verdict and two compiler measurements
# were taken against the foreign checkout. libexec/hey-hermetic-run removes the ignorable return code by making
# environment establishment inseparable from running the command: it either execs with a correct environment
# or exits non-zero without exec'ing at all.
child_root="$(env -i HOME="$HOME" TERM=dumb PATH="$FOREIGN/build:/usr/bin:/bin" \
  HEY_ROOT="$FOREIGN" HEY_STDLIB_PATH="$FOREIGN/stdlib" HEY_COMPILER_BUILD_DIR="$FOREIGN/build" \
  "$ROOT/libexec/hey-hermetic-run" -- /bin/sh -c 'printf "%s" "$HEY_ROOT"' 2>/dev/null || true)"
[ "$child_root" = "$ROOT" ] \
  || fail "cell6 the wrapper handed the command HEY_ROOT=$child_root instead of $ROOT"
printf 'cell6=PASS[executable-boundary] a foreign HEY_ROOT cannot reach the command run through hey-hermetic-run\n'

# -- CELL 7 [NO FOREIGN PATH ENTRY SURVIVES THE WRAPPER] -------------------------------------------------
# A foreign build/ on PATH is how another checkout's compiler gets invoked while every variable looks right.
leaks="$(env -i HOME="$HOME" TERM=dumb PATH="$FOREIGN/build:$FOREIGN/bin:/usr/bin:/bin" \
  "$ROOT/libexec/hey-hermetic-run" -- /bin/sh -c "env | grep -c $FOREIGN_NAME || true" 2>/dev/null || true)"
[ "$leaks" = 0 ] || fail "cell7 the command saw $leaks foreign reference(s) through hey-hermetic-run"
printf 'cell7=PASS[executable-boundary] no foreign PATH entry survives into the command environment\n'

# -- CELL 8 [THE WRAPPER REFUSES RATHER THAN EXEC'ING FROM A NON-CHECKOUT] --------------------------------
# The invariants are checked BEFORE exec, so a broken tree fails instead of running something misleading.
tmp_root="$(mktemp -d)"
mkdir -p "$tmp_root/libexec"
cp "$ROOT/libexec/hey-hermetic-run" "$tmp_root/libexec/hey-hermetic-run"
ran="$("$tmp_root/libexec/hey-hermetic-run" -- /bin/sh -c 'printf ITRAN' 2>/dev/null || true)"
rm -rf "$tmp_root"
[ "$ran" != "ITRAN" ] || fail 'cell8 the wrapper exec-d a command from a tree that is not a Hey checkout'
printf 'cell8=PASS[fail-before-exec] the wrapper refuses a non-checkout instead of running the command\n'

printf 'GREEN regression_hermetic_env_guard\n'
