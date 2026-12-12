#!/usr/bin/env bash
# Every public stdlib module answers IDENTICALLY on the interpreter and the Hey LLVM product lane (`bin/jayotee build`);
# the Hey LLVM binary also runs with NO toolchain reachable (env -i), which is what a
# shipped binary gets. One fixture per module under test/fixtures/stdlib_lanes/<Module>.jyt calls every public member
# and prints; argv[0] is a fresh scratch directory for the lane. A module that needs a peer process ships
# <Module>.server.jyt (built with `bin/jayotee build`, started with a port before every lane run).
# not by exit 0, and the product lane is compared byte for byte (stdout and exit code) against it.
#
# test/fixtures/stdlib_lanes/expectations.tsv records the MEASURED state per module (green | red-llvm, with the
# reason). The retired spellings red-stage0 and red-both are refused as STALE, never read as either state.
# A module that gets worse than its expectation FAILS; a module that gets better prints PROMOTE and fails too, so the
# expectation is flipped on purpose (task stdlib-every-member-lowers-on-the-ordinary-lane:
# the red count may only fall). The compile-and-run lane is the reference: a fixture that fails there is a broken fixture.
#
# Usage: test/gate_stdlib_three_lanes.sh [Module ...]      (default: every fixture)
#        HEY_STDLIB_LANES_KEEP=1 keeps the work directory and prints its path.
#        HEY_STDLIB_LANES_PORT=<n> pins the peer-server port; unset picks a FREE one per run, because
#        several worktrees run this gate concurrently and a fixed port made one lane's server answer
#        another lane's fixture.
#        HEY_LANES_DIR=<dir> HEY_LANES_EXPECTATIONS=<tsv> HEY_LANES_LABEL=<name> point the same gate at another
#        corpus of programs (test/gate_examples_three_lanes.sh does this for examples/*.jyt). A program that carries
#        a `spec` block is first held to it on the interpreter (`hey test`), so the reference lane is itself
#        checked against the documented expectation before the compiled lane is compared to it.
set -uo pipefail
root="$(cd "$(dirname "$0")/.." && pwd)"
cd "$root"
. ./libexec/htgz-env.sh
# A missing product tool is a FAIL, never a skipped lane.
for tool in bin/jayotee; do
  [ -x "$tool" ] || { echo "${HEY_LANES_LABEL:-stdlib-three-lanes}: FAIL: $tool is missing (run make)" >&2; exit 1; }
done
fixtures="${HEY_LANES_DIR:-test/fixtures/stdlib_lanes}"
expectations="${HEY_LANES_EXPECTATIONS:-$fixtures/expectations.tsv}"
label="${HEY_LANES_LABEL:-stdlib-three-lanes}"
limit="${HEY_LANES_TIMEOUT:-120}"   # seconds per lane run and per build; a hang is a red cell, not a stuck sweep
# HEY_LANES_NOARGS=1: run every lane with NO program arguments, the way `hey test` runs a spec block (examples read
# their own argv; the stdlib fixtures take the scratch dir and port as argv[0] and argv[1]).
lane_args() { [ "${HEY_LANES_NOARGS:-0}" = 1 ] || printf '%s %s' "$1" "$port"; }
work="$(mktemp -d)"
# THE PORT MUST BE UNIQUE PER RUN. It was the fixed 3093, and several worktrees run this gate at once
# on one box: one lane's server then answered -- or refused -- another lane's fixture, and the red was
# reported against expectations.tsv instead of against the collision. Three lanes hit that.
port="${HEY_STDLIB_LANES_PORT:-}"
if [ -z "$port" ]; then
  port=$(( 20000 + ($$ % 20000) ))
  while lsof -nP -iTCP:"$port" -sTCP:LISTEN >/dev/null 2>&1; do
    port=$(( port + 1 ))
    [ "$port" -lt 60000 ] || { echo "$label: no free TCP port between 20000 and 60000" >&2; exit 1; }
  done
fi
srv=""
cleanup() {
  [ -n "$srv" ] && { kill "$srv" 2>/dev/null || true; wait "$srv" 2>/dev/null || true; }
  if [ "${HEY_STDLIB_LANES_KEEP:-0}" = 1 ]; then echo "$label: work dir kept at $work"; else rm -rf "$work"; fi
}
trap cleanup EXIT

if [ $# -gt 0 ]; then modules="$*"; else modules="$(ls "$fixtures"/*.jyt | grep -v '\.server\.hey$' | xargs -n1 basename | sed 's/\.hey$//')"; fi

expected_of() { awk -F'\t' -v m="$1" '$1==m {print $2; found=1} END {if (!found) print "unlisted"}' "$expectations"; }
first_refusal() { # the FIRST diagnostic line of a build log, which is the one that names the unsupported construct
  grep -m1 -E 'unsupported|cannot lower|refus|error|unknown|fail|abort' "$1" | cut -c1-220
}

serve() { # <Module>: start the module's server fixture if it has one
  local bin="$work/$1-server"
  [ -x "$bin" ] || return 0
  "$bin" "$port" >"$work/$1-server.log" 2>&1 &
  srv=$!
  # A DEAD server must fail immediately, not after fifteen seconds of polling a port that some other
  # process may be holding: the liveness check is what tells "never bound" apart from "someone else's".
  for _ in $(seq 1 60); do
    lsof -nP -iTCP:"$port" -sTCP:LISTEN >/dev/null 2>&1 && return 0
    kill -0 "$srv" 2>/dev/null || break
    sleep 0.25
  done
  echo "$label: $1: server never listened on port $port: $(tail -3 "$work/$1-server.log")" >&2
  return 1
}
stop() { [ -n "$srv" ] || return 0; kill "$srv" 2>/dev/null || true; wait "$srv" 2>/dev/null || true; srv=""; }

status=0
rows=""
# Keep delimiters separate from diagnostic data: LLVM % names and literal backslashes are not printf syntax.
add_row() {
  local row
  printf -v row '%s\t%s\t%s\t%s\t%s\t%s\n' "$@"
  rows="$rows$row"
}
promote=0
red=0
for module in $modules; do
  fx="$fixtures/$module.jyt"
  [ -f "$fx" ] || { add_row "$module" "unlisted" "SKIPPED" "-" "NO-FIXTURE" "no fixture at $fx"; status=1; continue; }
  expected="$(expected_of "$module")"
  case "$expected" in
    red-stage0|red-both) add_row "$module" "$expected" "STALE" "-" "STALE" "expectation names the retired stage0 lane (stage0 lane retired: stage 0 deleted); re-measure and write green or red-llvm"; status=1; continue ;;
  esac
  llvm=green; why=""
  if [ -f "$fixtures/$module.server.jyt" ]; then
    timeout "$((limit * 2))" ./bin/jayotee build "$fixtures/$module.server.jyt" -o "$work/$module-server" >"$work/$module-server-build.log" 2>&1 \
      || { add_row "$module" "$expected" "SKIPPED" "-" "SERVER" "server fixture failed to build: $(first_refusal "$work/$module-server-build.log" | cut -c1-160)"; status=1; continue; }
    lsof -nP -iTCP:"$port" -sTCP:LISTEN >/dev/null 2>&1 && { echo "$label: port $port already in use (set HEY_STDLIB_LANES_PORT)" >&2; exit 1; }
  fi
  # 0. a program with a `spec` block is held to it on the interpreter first: the reference lane must match the doc
  if grep -q '^spec ' "$fx"; then
    if ! timeout "$limit" ./bin/jayotee test "$fx" >"$work/$module-spec.out" 2>&1; then
      add_row "$module" "$expected" "SPEC-FAIL" "-" "-" "interpreter fails its own spec block: $(tail -1 "$work/$module-spec.out" | cut -c1-160)"; status=1; continue
    fi
  fi
  # 1. reference lane (compile-and-run by default; interactive hey session for session-only modules like Eval)
  mkdir -p "$work/$module-interp.d"
  serve "$module" || { add_row "$module" "$expected" "SKIPPED" "-" "SERVER" "server fixture never listened on port $port (compile-and-run lane)"; status=1; continue; }
  if grep -q '^# hey-reference-lane: interactive$' "$fx"; then
    timeout "$limit" ./bin/jayotee -i --quiet "$fx" $(lane_args "$work/$module-interp.d") </dev/null >"$work/$module-interp.out" 2>"$work/$module-interp.err"; rc=$?
  else
    timeout "$limit" ./bin/jayotee "$fx" $(lane_args "$work/$module-interp.d") >"$work/$module-interp.out" 2>"$work/$module-interp.err"; rc=$?
  fi
  stop
  interp_rc=$rc
  if [ $rc -ne 0 ] && ! grep -q '^  expect exit\|^  expect error' "$fx"; then
    echo "$label: $module: FIXTURE BROKEN: the compile-and-run lane exited $rc: $(tail -3 "$work/$module-interp.err")" >&2
    add_row "$module" "$expected" "BROKEN" "-" "-" "fixture exits $rc on the interpreter"; status=1; continue
  fi
  lines="$(wc -l <"$work/$module-interp.out" | tr -d ' ')"
  # 2. Hey LLVM product lane (bin/jayotee build), binary under env -i
  if timeout "$((limit * 2))" ./bin/jayotee build --keep-ir "$fx" -o "$work/$module-llvm" >"$work/$module-llvm-build.log" 2>&1; then
    if grep -q 'call ptr @hey_llvm_stdlib_json_call' "$work/$module-llvm.ll"; then llvm=red; why="${why:+$why; }llvm emits the retired stdlib dispatch symbol"
    else
      mkdir -p "$work/$module-llvm.d"; serve "$module" || { add_row "$module" "$expected" "SKIPPED" "$lines" "SERVER" "server fixture never listened on port $port (llvm lane)"; status=1; continue; }
      timeout "$limit" env -i "$work/$module-llvm" $(lane_args "$work/$module-llvm.d") >"$work/$module-llvm.out" 2>"$work/$module-llvm.err"; rc=$?; stop
      if [ $rc -ne $interp_rc ]; then llvm=red; why="${why:+$why; }llvm run (env -i) exited $rc (interpreter $interp_rc): $(tail -1 "$work/$module-llvm.err" | cut -c1-160)"
      elif ! cmp -s "$work/$module-interp.out" "$work/$module-llvm.out"; then llvm=red; why="${why:+$why; }llvm differs: $(diff "$work/$module-interp.out" "$work/$module-llvm.out" | grep -m1 '^[<>]' | cut -c1-160)"; fi
    fi
  else llvm=red; why="${why:+$why; }llvm build: $(first_refusal "$work/$module-llvm-build.log")"; fi  # the emitter stops at the FIRST refusal: one per round trip
  if [ $llvm = green ]; then actual=green; else actual=red-llvm; fi
  [ $actual = green ] || red=$((red+1))
  verdict=ok
  if [ "$expected" = unlisted ]; then verdict="UNLISTED"; status=1
  elif [ "$actual" = "$expected" ]; then verdict=ok
  elif [ "$actual" = green ]; then verdict=PROMOTE; promote=$((promote+1)); status=1
  else verdict=REGRESSION; status=1; fi
  add_row "$module" "$expected" "$actual" "$lines" "$verdict" "$why"
done

printf 'module\texpected\tactual\tlines\tverdict\twhy\n'
printf '%s' "$rows"
total="$(printf '%s' "$rows" | grep -c .)"
# SKIPPED is counted and NAMED. A harness failure that drops its row reads as an expectations defect,
# which is the wrong thing to go fix: the summary said FAIL while every printed row said ok.
skipped="$(printf '%s' "$rows" | awk -F '\t' '$3 == "SKIPPED" {n++} END {print n+0}')"
if [ $status -eq 0 ]; then
  echo "$label: stage0 lane retired: stage 0 deleted"
  echo "$label: PASS ($total modules measured, $red red as expected; every green module byte-identical on the interpreter and Hey LLVM under env -i)"
elif [ "$skipped" -gt 0 ] && [ "$promote" -eq 0 ]; then
  echo "$label: stage0 lane retired: stage 0 deleted" >&2
  echo "$label: FAIL ($total modules, $skipped SKIPPED by the HARNESS on port $port, $red red; a SKIPPED row is not an expectations defect -- read its why column before touching expectations.tsv)" >&2
else
  echo "$label: stage0 lane retired: stage 0 deleted" >&2
  echo "$label: FAIL ($total modules measured, $red red, $promote to PROMOTE, $skipped skipped; see the verdict column -- flip expectations.tsv on purpose, never silently)" >&2
fi
exit $status
