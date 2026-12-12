#!/usr/bin/env sh
# The web longevity monitor must decide on KILL PRESSURE (TASK_VM_INFO phys_footprint, the ledger jetsam charges), never on resident, which excludes compressor-held pages; the JYT_WEB_TEST_KP_MB/JYT_WEB_TEST_RSS_MB injection may only SUBSTITUTE the two sampled values, never move a threshold.
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
WORK=build/regression-web-kill-pressure-ceiling
rm -rf "$WORK"
mkdir -p "$WORK"

FIXTURE=test/fixtures/web_kill_pressure/serve_forever.jyt
HEY=build/jayotee
RUNTIME_BIN="$WORK/serve_forever_probe"

STEP="startup"
step() { STEP="$1"; printf 'step: %s\n' "$1"; }
fail() { printf 'regression_web_kill_pressure_ceiling FAILED at [%s]: %s\n' "$STEP" "$1" >&2; exit 1; }

# Count with `grep -c` and compare NUMERICALLY -- never `wc -l | grep '^N$'`, which BSD wc pads so it can never match.
have() { grep -q -- "$2" "$1" || fail "$3"; }
lacks() { if grep -q -- "$2" "$1"; then fail "$3"; fi; }
count_of() { grep -c -- "$2" "$1" 2>/dev/null || true; }

[ -x "$HEY" ] || fail "missing $HEY -- run make first"
[ -f "$FIXTURE" ] || fail "missing fixture $FIXTURE"
./bin/jayotee build "$FIXTURE" -o "$RUNTIME_BIN" >/dev/null 2>&1 || fail "could not build $RUNTIME_BIN"
[ -x "$RUNTIME_BIN" ] || fail "missing $RUNTIME_BIN"

# PINNED, artifact level: MACH_TASK_BASIC_INFO == 0x14 (count 0xc), TASK_VM_INFO == 0x16 (count 0x5d) are the flavor/count immediates in the compiled bodies; this inspects the instruction stream, so it is a pin, not a proof.
step "artifact pin: sampler task_info flavors"
if [ "$(uname -s)" = "Darwin" ] && [ "$(uname -m)" = "arm64" ]; then
  otool -tV "$RUNTIME_BIN" > "$WORK/runtime.disasm" 2>/dev/null || fail "otool -tV $RUNTIME_BIN produced nothing"
  [ -s "$WORK/runtime.disasm" ] || fail "empty disassembly -- the steps below would vacuously pass"
  # Delimit each body by the NEXT top-level label, never by a named neighbour: emitted layout moves, and the extraction then runs to end-of-binary and raises a false alarm.
  awk '/^_hey_memory_rss_bytes_builtin:/{p=1;print;next} p&&/^_[A-Za-z]/{exit} p' \
    "$WORK/runtime.disasm" > "$WORK/rss.disasm"
  awk '/^_hey_memory_kill_pressure_bytes_builtin:/{p=1;next} p&&/^_[A-Za-z]/{exit} p' \
    "$WORK/runtime.disasm" > "$WORK/kp.disasm"
  [ -s "$WORK/rss.disasm" ] || fail "could not isolate jyt_memory_rss_bytes_builtin in the disassembly"
  [ -s "$WORK/kp.disasm" ] || fail "could not isolate jyt_memory_kill_pressure_bytes_builtin"
  have "$WORK/rss.disasm" 'w1, #0x14' \
    "jyt_memory_rss_bytes_builtin no longer issues MACH_TASK_BASIC_INFO (0x14): the user-facing memory_rss_bytes() surface has been silently redefined"
  lacks "$WORK/rss.disasm" 'w1, #0x16' \
    "jyt_memory_rss_bytes_builtin now issues TASK_VM_INFO (0x16) -- memory_rss_bytes() must keep meaning RESIDENT"
  have "$WORK/kp.disasm" 'w1, #0x16' \
    "jyt_memory_kill_pressure_bytes_builtin no longer issues TASK_VM_INFO (0x16) -- the monitor would be back on a compressor-blind quantity"
  have "$WORK/kp.disasm" 'w8, #0x5d' \
    "jyt_memory_kill_pressure_bytes_builtin no longer asks for TASK_VM_INFO_COUNT (93 == 0x5d)"
  # POSITIVE CONTROL for the pairs above: a silently-empty extraction must not masquerade as a pass.
  have "$WORK/rss.disasm" '_task_info' "isolated rss body contains no task_info call -- extraction is broken, the pins above are vacuous"
  have "$WORK/kp.disasm" '_task_info' "isolated kill-pressure body contains no task_info call -- extraction is broken"

  step "artifact pin: monitor samples the kill-pressure function"
  awk '/^_hey_web_monitor_main:/{p=1;next} p&&/^_[A-Za-z]/{exit} p' "$WORK/runtime.disasm" > "$WORK/monitor.disasm"
  [ -s "$WORK/monitor.disasm" ] || fail "could not isolate jyt_web_monitor_main in the disassembly"
  have "$WORK/monitor.disasm" '_hey_memory_kill_pressure_bytes_builtin' \
    "jyt_web_monitor_main does not call jyt_memory_kill_pressure_bytes_builtin -- the sample site has been repointed back at resident"
  # rss is still sampled, but for the REPORTING field only; the behavioural steps prove it drives no decision.
  have "$WORK/monitor.disasm" '_hey_memory_rss_bytes_builtin' \
    "jyt_web_monitor_main no longer samples resident -- the historical selflog rss= field would be lost"
else
  printf 'step: SKIPPED (artifact pins are Darwin/arm64 instruction-immediate assertions; this host is %s/%s). The behavioural proofs below still run.\n' \
    "$(uname -s)" "$(uname -m)"
fi

# Behavioural proofs: a REAL infinite Web.serve (the only shape that arms the monitor), waited on by log CONDITION not wall clock; exit 97 == the hard ceiling self-terminated, 137 == still running when killed.
CASE_STATUS=""
CASE_LOG=""

wait_for_ticks() { # $1=log $2=selflog lines wanted $3=max tenths of a second
  _i=0
  while [ "$_i" -lt "$3" ]; do
    if [ -f "$1" ]; then
      if grep -q 'HARD CEILING' "$1" 2>/dev/null; then return 0; fi
      _n=$(count_of "$1" 'web-selflog')
      [ -n "$_n" ] && [ "$_n" -ge "$2" ] 2>/dev/null && return 0
    fi
    _i=$((_i + 1))
    sleep 0.1
  done
  return 1
}

# PRIVATE RUN CACHE: the cache key is the .jyt SOURCE, which never changes here, so an ambient cache serves an app linked against a PREVIOUS runtime and a runtime mutation goes uncaught.
RUN_CACHE="$ROOT/$WORK/run-cache"
rm -rf "$RUN_CACHE"
mkdir -p "$RUN_CACHE"

run_case() { # $1=name; remaining args are NAME=VALUE env assignments
  _name="$1"; shift
  CASE_LOG="$WORK/$_name.log"
  env JYT_RUN_CACHE_DIR="$RUN_CACHE" JYT_WEB_SELFLOG_MS=200 "$@" "$HEY" "$FIXTURE" > "$CASE_LOG" 2>&1 &
  _pid=$!
  # 6 self-log lines at 200 ms is ~12 monitor ticks, four times the 3-tick confirmation window, so "did not fire" is a real observation; the 90 s cap covers first-run compilation.
  wait_for_ticks "$CASE_LOG" 6 900 || fail "$_name: monitor produced neither 6 self-log lines nor a HARD CEILING within 90s"
  kill -9 "$_pid" 2>/dev/null || true
  set +e
  wait "$_pid" 2>/dev/null
  CASE_STATUS=$?
  set -e
  have "$CASE_LOG" 'web longevity armed' "$_name: the longevity monitor never armed -- every assertion on this log would be vacuous"
}

# --- PROOF 1: kill pressure over the line fires; resident is irrelevant -----
step "PROOF: hard ceiling fires on kill pressure while resident is tiny"
run_case over_kp JYT_WEB_SHED_SOFT_MB=4000 JYT_WEB_SHED_HARD_MB=5000 \
  JYT_WEB_TEST_KP_MB=9000 JYT_WEB_TEST_RSS_MB=1
[ "$CASE_STATUS" = "97" ] || fail "expected self-termination exit 97, got $CASE_STATUS (kill pressure 9000MB was above the 5000MB ceiling with resident at 1MB)"
have "$CASE_LOG" 'HARD CEILING kill_pressure=9000MB >= hard=5000MB' "hard-ceiling line does not name kill_pressure and the threshold it crossed"
have "$CASE_LOG" 'for 3 consecutive samples' "hard-ceiling line does not report the consecutive-sample confirmation"
have "$CASE_LOG" 'SHED ENGAGED kill_pressure=9000MB >= soft=4000MB' "soft shed did not engage on kill pressure"
have "$CASE_LOG" 'web-runtime FATAL' "no async-signal-safe diagnostic was emitted alongside the self-termination"
# Both quantities must be distinctly labelled AND distinctly valued (1MB resident beside 9000MB kill pressure), so a kill_pressure= that merely echoes rss= fails here.
have "$CASE_LOG" 'web-selflog uptime=' "no self-log line at all"
have "$CASE_LOG" 'rss=1MB' "self-log rss= no longer reports RESIDENT (expected the injected 1MB)"
have "$CASE_LOG" 'kill_pressure=9000MB kp_ok=1' "self-log does not carry a distinctly-valued kill_pressure= field with kp_ok=1"
lacks "$CASE_LOG" 'CONFIG OVERRIDE' "a sane soft/hard pair (4000/5000) must not trigger any threshold coercion"

# --- PROOF 2: NEGATIVE CONTROL -- resident alone cannot fire anything; on the old code a 9000MB resident sample fired both the shed and the ceiling.
step "PROOF (negative control): huge resident with low kill pressure fires nothing"
run_case over_rss JYT_WEB_SHED_SOFT_MB=4000 JYT_WEB_SHED_HARD_MB=5000 \
  JYT_WEB_TEST_KP_MB=1 JYT_WEB_TEST_RSS_MB=9000
[ "$CASE_STATUS" = "137" ] || fail "server should have survived (kill pressure 1MB); it exited with $CASE_STATUS instead of being killed by the harness"
lacks "$CASE_LOG" 'HARD CEILING' "hard ceiling fired on RESIDENT (9000MB) while kill pressure was 1MB -- the monitor is reading the wrong quantity"
lacks "$CASE_LOG" 'SHED ENGAGED' "soft shed engaged on RESIDENT while kill pressure was 1MB"
have "$CASE_LOG" 'rss=9000MB' "self-log lost the resident field (the run that proves resident was sampled and then ignored)"
have "$CASE_LOG" 'kill_pressure=1MB kp_ok=1' "self-log kill_pressure= did not report the low injected value"

# --- PROOF 3: N=3 consecutive samples, both sides of the boundary -----------
step "PROOF: two consecutive over-line samples do NOT fire the ceiling"
run_case streak2 JYT_WEB_SHED_SOFT_MB=4000 JYT_WEB_SHED_HARD_MB=5000 \
  JYT_WEB_TEST_KP_MB=9000 JYT_WEB_TEST_KP_TICKS=2 JYT_WEB_TEST_KP_AFTER_MB=1 JYT_WEB_TEST_RSS_MB=1
[ "$CASE_STATUS" = "137" ] || fail "two consecutive over-line samples must not self-terminate; got exit $CASE_STATUS"
lacks "$CASE_LOG" 'HARD CEILING' "the ceiling fired after only 2 consecutive over-line samples"
have "$CASE_LOG" 'SHED ENGAGED kill_pressure=9000MB' "positive control: the 2 over-line samples must still have been SEEN (the soft shed should have engaged on them)"

step "PROOF: three consecutive over-line samples DO fire the ceiling"
run_case streak3 JYT_WEB_SHED_SOFT_MB=4000 JYT_WEB_SHED_HARD_MB=5000 \
  JYT_WEB_TEST_KP_MB=9000 JYT_WEB_TEST_KP_TICKS=3 JYT_WEB_TEST_KP_AFTER_MB=1 JYT_WEB_TEST_RSS_MB=1
[ "$CASE_STATUS" = "97" ] || fail "three consecutive over-line samples must self-terminate with exit 97; got $CASE_STATUS"
have "$CASE_LOG" 'HARD CEILING kill_pressure=9000MB' "no hard-ceiling line after 3 consecutive over-line samples"

# --- PROOF 4: an unmeasurable sample degrades LOUDLY and cannot kill --------
step "PROOF: unmeasurable kill pressure degrades loudly, keeps the shed, never kills"
run_case degraded JYT_WEB_SHED_SOFT_MB=4000 JYT_WEB_SHED_HARD_MB=5000 \
  JYT_WEB_TEST_KP_MB=0 JYT_WEB_TEST_RSS_MB=9000
[ "$CASE_STATUS" = "137" ] || fail "a blind monitor must not self-terminate the process; got exit $CASE_STATUS"
have "$CASE_LOG" 'web longevity DEGRADED' "an unmeasurable kill-pressure sample was handled SILENTLY -- that is the whole failure mode being fixed"
have "$CASE_LOG" 'falling back to RESIDENT' "the degrade line does not say what it fell back to"
have "$CASE_LOG" 'kp_ok=0' "the self-log does not mark the degraded state machine-readably"
have "$CASE_LOG" 'SHED ENGAGED' "degrading must KEEP the (weaker) resident-based soft shed, not drop all protection"
lacks "$CASE_LOG" 'HARD CEILING' "a blind sample contributed to a termination decision"

# --- PROOF 5: threshold coercion is logged, and names both values -----------
step "PROOF: a coerced JYT_WEB_SHED_HARD_MB is logged with both values"
run_case coerced JYT_WEB_SHED_SOFT_MB=4000 JYT_WEB_SHED_HARD_MB=2048 \
  JYT_WEB_TEST_KP_MB=1 JYT_WEB_TEST_RSS_MB=1
have "$CASE_LOG" 'CONFIG OVERRIDE -- JYT_WEB_SHED_HARD_MB=2048' "an operator's explicit hard ceiling was overridden SILENTLY"
have "$CASE_LOG" 'soft mark 4000MB' "the override line does not name the soft value it lost to"
have "$CASE_LOG" 'using hard=4512MB' "the override line does not name the value actually in force"
have "$CASE_LOG" 'hard=4512MB (workers=' "the armed line does not report the coerced ceiling"

# The __linux__ branch is preprocessed away on Darwin, so SPLICE it verbatim out of runtime/jyt_runtime_bundle.c (splicing, not copying, is what stops this harness drifting from the real body) and drive it against synthetic /proc and cgroup files; this proves nothing about a real Linux kernel.
step "PROOF (spliced): the Linux branch type-checks and computes the right quantity"
LX="$WORK/linux_branch"
mkdir -p "$LX/fake"
{
  printf '#include <stdio.h>\n#include <stdlib.h>\n#include <string.h>\n'
  printf '#include <ctype.h>\n#include <errno.h>\n#include <limits.h>\n'
  cat <<'PRELUDE'
#define jyt_test_hook_getenv(name) getenv(name)
static long jyt_bytes_to_long(unsigned long long value) {
  return value > (unsigned long long)LONG_MAX ? LONG_MAX : (long)value;
}
PRELUDE
  # The two Linux-guarded helpers the branch calls, spliced from the same file.
  awk '/^static int jyt_read_unsigned_file\(/{p=1} p{print} p&&/^}$/{exit}' runtime/pal_process_env.c
  # The cgroup reads route through the walkup resolver family, so the splice must carry BOTH functions or the branch stops type-checking.
  awk '/^static int jyt_linux_cgroup_v2_binding\(/{p=1} p{print} p&&/^}$/{exit}' runtime/pal_process_env.c
  awk '/^static unsigned long long jyt_linux_cgroup_limit_bytes\(/{p=1} p{print} p&&/^}$/{exit}' runtime/pal_process_env.c
  awk '/^static unsigned long long jyt_linux_cgroup_current_bytes\(/{p=1} p{print} p&&/^}$/{exit}' runtime/pal_process_env.c
  printf 'static long kp_linux_body(void) {\n'
  awk '/^long jyt_memory_kill_pressure_bytes_builtin\(void\) \{/{f=1}
       f&&/^#elif defined\(__linux__\)$/{p=1;next}
       p&&/^#else$/{exit} p' runtime/pal_process_env.c
  printf '}\nint main(void){ printf("%%ld\\n", kp_linux_body()); return 0; }\n'
} > "$LX/harness.c"
grep -q 'VmSwap' "$LX/harness.c" || fail "splice did not capture the Linux branch (no VmSwap in the harness) -- every assertion below would be vacuous"
grep -q 'jyt_linux_cgroup_limit_bytes' "$LX/harness.c" || fail "splice did not capture the cgroup helper"
# Redirect the three absolute paths at the copy, not at the original.
sed -e "s#\"/proc/self/status\"#\"$LX/fake/status\"#" \
    -e "s#\"/sys/fs/cgroup/memory.max\"#\"$LX/fake/memory.max\"#" \
    -e "s#\"/sys/fs/cgroup/memory/memory.limit_in_bytes\"#\"$LX/fake/limit_in_bytes\"#" \
    -e "s#\"/sys/fs/cgroup/memory.current\"#\"$LX/fake/memory.current\"#" \
    -e "s#\"/sys/fs/cgroup/memory/memory.usage_in_bytes\"#\"$LX/fake/usage_in_bytes\"#" \
    "$LX/harness.c" > "$LX/harness_fake.c"
cc -O3 -DNDEBUG -Wall -Wextra -Werror -std=c11 -o "$LX/harness" "$LX/harness_fake.c" 2> "$LX/cc.log" \
  || fail "the Linux branch does not compile warning-clean: $(cat "$LX/cc.log")"

expect_lx() { # $1=expected bytes $2=why
  # LX_ENV drives the walkup fixture per call: a VAR=x prefix on a sh FUNCTION would persist and couple the cases.
  _got=$(env $LX_ENV "$LX/harness")
  [ "$_got" = "$1" ] || fail "Linux branch returned $_got, expected $1 -- $2"
}
# HERMETICITY: the /proc-branch cases must pin the walkup resolver to a no-limit fixture, or inside any memory-limited cgroup the resolver correctly reads the real ledger and these assertions accuse innocent runtime code.
CGNL="$LX/fake/cg_nolimit"
mkdir -p "$CGNL"
printf '0::/\n' > "$LX/fake/selfcgroup_nolimit"
LX_ENV="JYT_CGROUP_BASE=$CGNL JYT_CGROUP_SELF_FILE=$LX/fake/selfcgroup_nolimit"
# no cgroup limit -> /proc/self/status, VmRSS + VmSwap SUMMED.
rm -f "$LX/fake/memory.max" "$LX/fake/limit_in_bytes" "$LX/fake/memory.current"
printf 'Name:\they\nVmPeak:\t 1000 kB\nVmRSS:\t 720000 kB\nVmSwap:\t 2800000 kB\n' > "$LX/fake/status"
expect_lx 3604480000 "VmRSS(720000 kB) + VmSwap(2800000 kB) must be SUMMED; VmRSS alone would be 737280000, a 4.9x under-report and exactly the blindness being fixed"
# swapless kernel: VmSwap absent is the whole truth, not half of it.
printf 'Name:\they\nVmRSS:\t 720000 kB\n' > "$LX/fake/status"
expect_lx 737280000 "a kernel without VmSwap must report VmRSS, not 0"
# unparseable: report "cannot measure", never a partial sum that reads healthy.
printf 'Name:\they\nVmSwap:\t 2800000 kB\n' > "$LX/fake/status"
expect_lx 0 "a missing VmRSS must be reported as 0 (cannot measure), never as a partial sum"
# real cgroup limit: memory.current wins and /proc is ignored; both limit and current come from the walkup resolver's binding dir via JYT_CGROUP_BASE/JYT_CGROUP_SELF_FILE.
printf 'Name:\they\nVmRSS:\t 720000 kB\nVmSwap:\t 2800000 kB\n' > "$LX/fake/status"
CGKP="$LX/fake/cg"
mkdir -p "$CGKP/hey.slice/leaf"
printf '0::/hey.slice/leaf\n' > "$LX/fake/selfcgroup"
printf '4294967296\n' > "$CGKP/hey.slice/memory.max"
printf '3221225472\n' > "$CGKP/hey.slice/memory.current"
LX_ENV="JYT_CGROUP_BASE=$CGKP JYT_CGROUP_SELF_FILE=$LX/fake/selfcgroup"
expect_lx 3221225472 "under a real cgroup limit, memory.current is the ledger the OOM killer charges and must win over /proc/self/status"
# root cgroup (memory.max == "max"): must NOT adopt the whole machine's charge.
printf 'max\n' > "$CGKP/hey.slice/memory.max"
expect_lx 3604480000 "an unlimited (root) cgroup must fall back to /proc: memory.current there is the whole machine and would be a catastrophically wrong per-process ceiling"
LX_ENV=""

# --- PINNED, not proven: this only shows memory_rss_bytes() is live; that it means RESIDENT is carried by the 0x14 artifact pin above, not by this step.
step "PIN: memory_rss_bytes() still returns a positive resident figure"
printf 'program\n  says Memory.rss_bytes()\nend\n' > "$WORK/rss_surface.jyt"
"$HEY" "$WORK/rss_surface.jyt" > "$WORK/rss_surface.out" 2>&1 || fail "memory_rss_bytes() no longer runs: $(cat "$WORK/rss_surface.out")"
RSS_VALUE=$(head -n 1 "$WORK/rss_surface.out")
case "$RSS_VALUE" in
  ''|*[!0-9]*) fail "memory_rss_bytes() did not print an integer, got: '$RSS_VALUE'" ;;
esac
[ "$RSS_VALUE" -gt 0 ] || fail "memory_rss_bytes() returned $RSS_VALUE; a live resident sample is never 0"
printf 'memory_rss_bytes()=%s bytes\n' "$RSS_VALUE"

printf 'regression_web_kill_pressure_ceiling PASSED\n'
