#!/usr/bin/env sh
# Web longevity thresholds are fractions of the governing memory limit (soft 30 / clear 22 / hard 40 percent), absolute env knobs override; never assert with `| wc -l | grep '^N$'` -- BSD wc pads, so that shape is unsatisfiable on macOS and vacuously true on GNU: use grep -c and a numeric compare.
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
WORK=build/regression-web-relative-thresholds
rm -rf "$WORK"
mkdir -p "$WORK"

FIXTURE=test/fixtures/web_kill_pressure/serve_forever.jyt
HEY=build/jayotee
RUNTIME_BIN="$WORK/serve_forever_probe"

STEP="startup"
step() { STEP="$1"; printf 'step: %s\n' "$1"; }
fail() { printf 'regression_web_relative_thresholds FAILED at [%s]: %s\n' "$STEP" "$1" >&2; exit 1; }
have() { grep -q -- "$2" "$1" || fail "$3"; }
lacks() { if grep -q -- "$2" "$1"; then fail "$3"; fi; }
assert_eq() { # $1=got $2=want $3=why
  [ "$1" = "$2" ] || fail "expected '$2', got '$1' -- $3"
}

[ -x "$HEY" ] || fail "missing $HEY -- run make first"
[ -f "$FIXTURE" ] || fail "missing fixture $FIXTURE"
./bin/jayotee build "$FIXTURE" -o "$RUNTIME_BIN" >/dev/null 2>&1 || fail "could not build $RUNTIME_BIN"
[ -x "$RUNTIME_BIN" ] || fail "missing $RUNTIME_BIN"

# ARMED_LINE is extracted once per case and every threshold assertion reads it specifically, because SHED ENGAGED / SHED CLEARED lines also carry soft= and clear= and would otherwise match by accident.
CASE_STATUS=""
CASE_LOG=""
ARMED_LINE=""

armed_field() { # $1=key -> the integer before MB in the armed line
  printf '%s\n' "$ARMED_LINE" | sed -n "s/.*[^a-z_]$1=\([0-9][0-9]*\)MB.*/\1/p" | head -n 1
}

# The private run cache is not optional: build/jayotee keys its cache on the .jyt source, which never changes, so an ambient warm cache serves a binary linked against a PREVIOUS runtime and every assertion here would then describe a build that no longer exists.
RUN_CACHE="$ROOT/$WORK/run-cache"
rm -rf "$RUN_CACHE"
mkdir -p "$RUN_CACHE"

start_case() { # $1=name; rest = NAME=VALUE env assignments
  _name="$1"; shift
  CASE_LOG="$WORK/$_name.log"
  env JYT_RUN_CACHE_DIR="$RUN_CACHE" JYT_WEB_SELFLOG_MS=200 "$@" "$HEY" "$FIXTURE" > "$CASE_LOG" 2>&1 &
  CASE_PID=$!
}

wait_for_armed() { # $1=log $2=max tenths
  _i=0
  while [ "$_i" -lt "$2" ]; do
    [ -f "$1" ] && grep -q 'web longevity armed' "$1" 2>/dev/null && return 0
    _i=$((_i + 1))
    sleep 0.1
  done
  return 1
}

wait_for_ticks() { # $1=log $2=selflog lines wanted $3=max tenths
  _i=0
  while [ "$_i" -lt "$3" ]; do
    if [ -f "$1" ]; then
      if grep -q 'HARD CEILING' "$1" 2>/dev/null; then return 0; fi
      _n=$(grep -c -- 'web-selflog' "$1" 2>/dev/null || true)
      [ -n "$_n" ] && [ "$_n" -ge "$2" ] 2>/dev/null && return 0
    fi
    _i=$((_i + 1))
    sleep 0.1
  done
  return 1
}

finish_case() { # $1=name
  kill -9 "$CASE_PID" 2>/dev/null || true
  set +e
  wait "$CASE_PID" 2>/dev/null
  CASE_STATUS=$?
  set -e
  have "$CASE_LOG" 'web longevity armed' "$1: the longevity monitor never armed -- every assertion on this log would be vacuous"
  ARMED_LINE=$(grep 'web longevity armed' "$CASE_LOG" | head -n 1)
  [ -n "$ARMED_LINE" ] || fail "$1: could not extract the armed line"
}

# Config-only case: threshold arithmetic is decided entirely at arm time, so stop as soon as the banner is out.
run_config() { # $1=name; rest = env
  _n="$1"
  start_case "$@"
  wait_for_armed "$CASE_LOG" 900 || { kill -9 "$CASE_PID" 2>/dev/null || true; fail "$_n: no armed banner within 90s"; }
  finish_case "$_n"
}

# Behavioural case: ~12 monitor ticks (6 self-log lines at 200 ms), four times the 3-tick confirmation window, so "did not fire" is a real observation and not an artefact of looking too early.
run_case() { # $1=name; rest = env
  _n="$1"
  start_case "$@"
  wait_for_ticks "$CASE_LOG" 6 900 || { kill -9 "$CASE_PID" 2>/dev/null || true; fail "$_n: monitor produced neither 6 self-log lines nor a HARD CEILING within 90s"; }
  finish_case "$_n"
}

# PROOF 1 -- with no injection the three marks are exactly 30/22/40 percent of the limit the runtime reports, recomputed here in shell so any fraction or limit-reading drift fails; the untimed PREWARM below pays the cold compile so the 90s liveness windows never measure it.
step "prewarm: compile the fixture into the fresh run cache (untimed)"
start_case prewarm
wait_for_armed "$CASE_LOG" 9000 || { kill -9 "$CASE_PID" 2>/dev/null || true; fail "prewarm: fixture did not compile and arm within 15m -- a toolchain problem, not a threshold problem"; }
kill -9 "$CASE_PID" 2>/dev/null || true
set +e; wait "$CASE_PID" 2>/dev/null; set -e
step "PROOF: real machine, defaults are exact fractions of the reported governing limit"
run_config real_default
have "$CASE_LOG" 'thresholds=relative-to-limit' "the banner does not report relative thresholds on an un-overridden run"
lacks "$CASE_LOG" 'TEST INJECTION ACTIVE' "an un-injected run must not announce test injection -- the numbers below would be synthetic"
lacks "$CASE_LOG" 'OBSERVE-ONLY' "the governing limit could not be determined on this host; the fraction assertions below would be vacuous"
R_LIMIT=$(armed_field limit)
case "$R_LIMIT" in ''|*[!0-9]*) fail "no limit= field in the armed banner: $ARMED_LINE" ;; esac
[ "$R_LIMIT" -gt 0 ] || fail "banner reported limit=${R_LIMIT}MB; a live machine always has RAM"
have "$CASE_LOG" "limit=${R_LIMIT}MB(machine-total)" "the banner does not label the limit provenance as machine-total on a bare host"
assert_eq "$(armed_field soft)"  "$((R_LIMIT * 30 / 100))" "soft is not 30% of the ${R_LIMIT}MB governing limit"
assert_eq "$(armed_field clear)" "$((R_LIMIT * 22 / 100))" "clear is not 22% of the ${R_LIMIT}MB governing limit"
assert_eq "$(armed_field hard)"  "$((R_LIMIT * 40 / 100))" "hard is not 40% of the ${R_LIMIT}MB governing limit"
printf '  measured on this host: limit=%sMB soft=%sMB clear=%sMB hard=%sMB\n' \
  "$R_LIMIT" "$(armed_field soft)" "$(armed_field clear)" "$(armed_field hard)"

# PROOF 2 -- DEFECT 1, container half: a 2 GB dedicated (cgroup) limit must produce proportionally small marks and a shed that can actually fire.
step "PROOF: a 2048MB dedicated limit yields proportionally small marks"
run_config small_limit JYT_WEB_TEST_LIMIT_MB=2048 JYT_WEB_TEST_LIMIT_DEDICATED=1
have "$CASE_LOG" 'TEST INJECTION ACTIVE -- the governing memory limit is SYNTHETIC' "the synthetic limit was adopted SILENTLY"
have "$CASE_LOG" 'limit=2048MB(cgroup-limit)' "the banner does not report the dedicated cgroup provenance"
assert_eq "$(armed_field soft)"  "1228" "soft is not 60% of a 2048MB cgroup budget"
assert_eq "$(armed_field clear)" "921"  "clear is not 45% of a 2048MB cgroup budget"
assert_eq "$(armed_field hard)"  "1638" "hard is not 80% of a 2048MB cgroup budget"
lacks "$CASE_LOG" 'soft=4096MB' "the container fell back to the absolute 4096MB default -- that is the defect"

step "PROOF: on a 2048MB container the shed ENGAGES at 1300MB kill pressure"
run_case small_shed JYT_WEB_TEST_LIMIT_MB=2048 JYT_WEB_TEST_LIMIT_DEDICATED=1 \
  JYT_WEB_TEST_KP_MB=1300 JYT_WEB_TEST_RSS_MB=1
[ "$CASE_STATUS" = "137" ] || fail "1300MB is below the 1638MB ceiling; the server should have survived, got exit $CASE_STATUS"
have "$CASE_LOG" 'SHED ENGAGED kill_pressure=1300MB >= soft=1228MB' "the shed did not engage on a container-relative soft mark -- a 2 GB container still has no protection"
lacks "$CASE_LOG" 'HARD CEILING' "the ceiling fired below its 1638MB mark"

step "PROOF: on a 2048MB container the hard ceiling FIRES at 1700MB kill pressure"
run_case small_ceiling JYT_WEB_TEST_LIMIT_MB=2048 JYT_WEB_TEST_LIMIT_DEDICATED=1 \
  JYT_WEB_TEST_KP_MB=1700 JYT_WEB_TEST_RSS_MB=1
[ "$CASE_STATUS" = "97" ] || fail "expected self-termination exit 97 at 1700MB against a 1638MB ceiling, got $CASE_STATUS"
have "$CASE_LOG" 'HARD CEILING kill_pressure=1700MB >= hard=1638MB' "the hard-ceiling line does not name the container-relative ceiling it crossed"
have "$CASE_LOG" 'for 3 consecutive samples' "the consecutive-sample confirmation was lost"

step "PROOF (negative control): the SAME 1700MB is invisible to the old absolute defaults"
# The defect reproduced on purpose: under the shipped 4096/6144 absolutes, a 2 GB container at 1700MB of kill pressure (83% of its budget) triggers nothing.
run_case small_absolute JYT_WEB_TEST_LIMIT_MB=2048 JYT_WEB_TEST_LIMIT_DEDICATED=1 \
  JYT_WEB_SHED_SOFT_MB=4096 JYT_WEB_SHED_HARD_MB=6144 \
  JYT_WEB_TEST_KP_MB=1700 JYT_WEB_TEST_RSS_MB=1
[ "$CASE_STATUS" = "137" ] || fail "control case should have survived (that is the point); got exit $CASE_STATUS"
lacks "$CASE_LOG" 'SHED ENGAGED' "the absolute 4096MB soft mark somehow engaged at 1700MB -- the control is broken and PROOF 2 proves nothing by contrast"
lacks "$CASE_LOG" 'HARD CEILING' "the absolute 6144MB ceiling somehow fired at 1700MB -- the control is broken"
have "$CASE_LOG" 'CONFIG SUSPECT -- JYT_WEB_SHED_HARD_MB=6144MB is at or above the governing memory limit 2048MB' "an unreachable absolute ceiling on a 2048MB budget was accepted without comment"

# PROOF 3 -- DEFECT 1, large-host half: 4096MB must be a non-event on a 64 GB box, paired with a positive control proving the run could react at all.
step "PROOF: a 65536MB host does NOT fire at 4096MB of kill pressure"
run_case big_quiet JYT_WEB_TEST_LIMIT_MB=65536 JYT_WEB_TEST_KP_MB=4096 JYT_WEB_TEST_RSS_MB=1
[ "$CASE_STATUS" = "137" ] || fail "4096MB on a 64 GB host must be a non-event; got exit $CASE_STATUS"
have "$CASE_LOG" 'limit=65536MB(machine-total)' "the banner does not report the injected 64 GB machine limit"
assert_eq "$(armed_field soft)"  "19660" "soft is not 30% of a 65536MB machine"
assert_eq "$(armed_field clear)" "14417" "clear is not 22% of a 65536MB machine"
assert_eq "$(armed_field hard)"  "26214" "hard is not 40% of a 65536MB machine"
lacks "$CASE_LOG" 'SHED ENGAGED' "the shed engaged at 4096MB on a 64 GB host -- healthy servers would answer 503 at 6% of the box"
lacks "$CASE_LOG" 'HARD CEILING' "the ceiling fired at 4096MB on a 64 GB host"

step "PROOF (positive control): the same 65536MB host DOES fire at 20000MB"
run_case big_loud JYT_WEB_TEST_LIMIT_MB=65536 JYT_WEB_TEST_KP_MB=20000 JYT_WEB_TEST_RSS_MB=1
[ "$CASE_STATUS" = "137" ] || fail "20000MB is below the 26214MB ceiling; the server should have survived, got exit $CASE_STATUS"
have "$CASE_LOG" 'SHED ENGAGED kill_pressure=20000MB >= soft=19660MB' "the 64 GB run could not react at all -- the quiet result above proves nothing"

# PROOF 4 -- explicit absolute overrides WIN over the relative defaults.
step "PROOF: an explicit soft/hard pair overrides the relative defaults and drives the decision"
run_case override_wins JYT_WEB_TEST_LIMIT_MB=65536 \
  JYT_WEB_SHED_SOFT_MB=4000 JYT_WEB_SHED_HARD_MB=5000 \
  JYT_WEB_TEST_KP_MB=4500 JYT_WEB_TEST_RSS_MB=1
[ "$CASE_STATUS" = "137" ] || fail "4500MB is below the explicit 5000MB ceiling; got exit $CASE_STATUS"
have "$CASE_LOG" 'thresholds=explicit-absolute-override' "the banner does not report that absolute overrides are in force"
assert_eq "$(armed_field soft)" "4000" "the explicit JYT_WEB_SHED_SOFT_MB lost to the relative default"
assert_eq "$(armed_field hard)" "5000" "the explicit JYT_WEB_SHED_HARD_MB lost to the relative default"
# Decisive: the relative default for this limit is soft=19660, which would NOT have engaged at 4500MB, so a shed proves the override reached the monitor and not merely the banner.
have "$CASE_LOG" 'SHED ENGAGED kill_pressure=4500MB >= soft=4000MB' "the override reached the banner but not the monitor's decision"
lacks "$CASE_LOG" 'CONFIG SUSPECT' "a 4000/5000 pair well under a 65536MB limit must not be flagged suspect"

step "PROOF: an explicit soft alone re-derives the exact pre-change 4096/3072/6144 triple"
run_config override_soft_only JYT_WEB_TEST_LIMIT_MB=65536 JYT_WEB_SHED_SOFT_MB=4096
assert_eq "$(armed_field soft)"  "4096" "explicit soft was not honoured"
assert_eq "$(armed_field clear)" "3072" "clear was not re-derived as 3/4 of the explicit soft (the shipped ratio)"
assert_eq "$(armed_field hard)"  "6144" "hard was not re-derived as 3/2 of the explicit soft (the shipped ratio)"

# PROOF 5 -- an override at or above the governing limit provably cannot fire: WARN and HONOUR, never refuse and never coerce.
step "PROOF: an override above the governing limit is reported CONFIG SUSPECT and still honoured"
run_config suspect_high JYT_WEB_TEST_LIMIT_MB=2048 JYT_WEB_TEST_LIMIT_DEDICATED=1 \
  JYT_WEB_SHED_SOFT_MB=6000 JYT_WEB_SHED_HARD_MB=8192
have "$CASE_LOG" 'CONFIG SUSPECT -- JYT_WEB_SHED_HARD_MB=8192MB is at or above the governing memory limit 2048MB (cgroup-limit)' "an unreachable hard ceiling was accepted silently"
have "$CASE_LOG" 'CONFIG SUSPECT -- JYT_WEB_SHED_SOFT_MB=6000MB is at or above the governing memory limit 2048MB (cgroup-limit)' "an unreachable soft mark was accepted silently"
have "$CASE_LOG" 'Honouring it as asked' "the warning does not say the operator's value is still in force"
assert_eq "$(armed_field soft)" "6000" "the suspect override was COERCED; inference must not overrule an explicit configuration"
assert_eq "$(armed_field hard)" "8192" "the suspect override was COERCED; inference must not overrule an explicit configuration"

step "PROOF (negative control): a reachable override on the same limit is NOT flagged"
run_config suspect_ok JYT_WEB_TEST_LIMIT_MB=2048 JYT_WEB_TEST_LIMIT_DEDICATED=1 \
  JYT_WEB_SHED_SOFT_MB=800 JYT_WEB_SHED_HARD_MB=1000
lacks "$CASE_LOG" 'CONFIG SUSPECT' "an 800/1000 pair under a 2048MB budget was flagged suspect -- the check fires on everything and means nothing"
assert_eq "$(armed_field hard)" "1000" "the control case did not take its override, so its silence proves nothing"

# PROOF 6 -- an undeterminable governing limit degrades to OBSERVE-ONLY: it must NOT fall back to the old absolutes and must NOT refuse to start.
step "PROOF: no governing limit => OBSERVE-ONLY, no shed, no ceiling, no silent 4096MB fallback"
run_case observe_only JYT_WEB_TEST_LIMIT_MB=0 JYT_WEB_TEST_KP_MB=90000 JYT_WEB_TEST_RSS_MB=1
[ "$CASE_STATUS" = "137" ] || fail "an unanchored monitor must not self-terminate the process; got exit $CASE_STATUS"
have "$CASE_LOG" 'web longevity OBSERVE-ONLY' "an unanchored ceiling was armed SILENTLY"
have "$CASE_LOG" 'thresholds=OBSERVE-ONLY-no-anchor' "the banner does not carry the machine-readable observe-only state"
have "$CASE_LOG" 'limit=0MB(undetermined)' "the banner does not report that the limit is undetermined"
lacks "$CASE_LOG" 'soft=4096MB' "an undeterminable limit silently fell back to the absolute 4096MB default -- the defect, reintroduced on the one platform we cannot inspect"
lacks "$CASE_LOG" 'SHED ENGAGED' "a threshold with no anchor engaged the shed"
lacks "$CASE_LOG" 'HARD CEILING' "a threshold with no anchor self-terminated the process"
lacks "$CASE_LOG" 'CONFIG OVERRIDE' "observe-only emitted a coercion complaint about a configuration nobody wrote"
# Observation is the half that still works and must be kept.
have "$CASE_LOG" 'web-selflog uptime=' "observe-only dropped the self-log too -- only the threshold comparisons lose their anchor"
have "$CASE_LOG" 'kill_pressure=90000MB kp_ok=1' "observe-only stopped reporting kill pressure"

step "PROOF (positive control): the same 90000MB DOES kill when a limit is known"
run_case observe_control JYT_WEB_TEST_LIMIT_MB=2048 JYT_WEB_TEST_LIMIT_DEDICATED=1 \
  JYT_WEB_TEST_KP_MB=90000 JYT_WEB_TEST_RSS_MB=1
[ "$CASE_STATUS" = "97" ] || fail "90000MB against a 2048MB budget must self-terminate; got $CASE_STATUS -- the observe-only result above proves nothing by contrast"

step "PROOF: an explicit soft ARMS an otherwise unanchored monitor"
run_case observe_armed JYT_WEB_TEST_LIMIT_MB=0 \
  JYT_WEB_SHED_SOFT_MB=4000 JYT_WEB_SHED_HARD_MB=5000 \
  JYT_WEB_TEST_KP_MB=9000 JYT_WEB_TEST_RSS_MB=1
[ "$CASE_STATUS" = "97" ] || fail "an explicit override is a valid anchor and must arm the ceiling; got exit $CASE_STATUS"
lacks "$CASE_LOG" 'OBSERVE-ONLY' "an explicitly configured monitor was still declared unanchored"
have "$CASE_LOG" 'thresholds=explicit-absolute-override' "the banner does not report the explicit anchor"
have "$CASE_LOG" 'HARD CEILING kill_pressure=9000MB >= hard=5000MB' "the explicitly anchored ceiling did not fire"

# PROOF 7 -- DEFECT 2, the banner reports what it PROBED, not what it hopes.
step "PROOF: an unreadable kill-pressure sample is reported at ARM TIME, not discovered later"
run_case kp_unavailable JYT_WEB_TEST_LIMIT_MB=2048 JYT_WEB_TEST_LIMIT_DEDICATED=1 \
  JYT_WEB_TEST_KP_MB=0 JYT_WEB_TEST_RSS_MB=1
have "$CASE_LOG" 'kp=UNAVAILABLE-degraded-to-resident' "the banner still claims kill pressure is in use while the monitor is running a resident-based guard"
lacks "$CASE_LOG" 'kp=available' "the banner reported both states at once"
# Arm-time claim and run-time DEGRADED line must AGREE; the whole defect was that they could not.
have "$CASE_LOG" 'web longevity DEGRADED' "the run-time degrade line is missing, so the arm-time claim cannot be checked against it"
have "$CASE_LOG" 'kp_ok=0' "the self-log does not confirm the degraded state the banner announced"

step "PROOF (positive control): a readable sample is reported as available"
run_case kp_available JYT_WEB_TEST_LIMIT_MB=2048 JYT_WEB_TEST_LIMIT_DEDICATED=1 \
  JYT_WEB_TEST_KP_MB=1 JYT_WEB_TEST_RSS_MB=1
have "$CASE_LOG" 'kp=available' "a readable sample was not reported as available -- the UNAVAILABLE result above could be unconditional"
lacks "$CASE_LOG" 'kp=UNAVAILABLE' "the banner reported both states at once"
lacks "$CASE_LOG" 'web longevity DEGRADED' "a readable sample produced a degrade announcement"
# The un-injected real-machine PROOF 1 run must also report kp=available without any injection.
have "$WORK/real_default.log" 'kp=available' "the real (un-injected) run does not report kp=available, yet the sampler works on this host"

# The __linux__ branch of jyt_memory_governing_limit_bytes is preprocessed away on Darwin, so SPLICE it verbatim out of runtime/jyt_runtime_bundle.c (splicing rather than copying is what stops this harness drifting from the real body), compile under production warning flags, and drive it against synthetic cgroup files; nothing here proves anything about a real Linux kernel.
step "PROOF (spliced): the Linux governing-limit branch type-checks and selects correctly"
LX="$WORK/linux_branch"
mkdir -p "$LX/fake"
{
  printf '#include <stdio.h>\n#include <stdlib.h>\n#include <string.h>\n'
  printf '#include <ctype.h>\n#include <errno.h>\n#include <limits.h>\n'
  # Darwin has no <sys/sysinfo.h>: the stub keeps the SELECTION and the totalram*mem_unit arithmetic under test, not the syscall.
  cat <<'STUB'
#define jyt_test_hook_getenv(name) getenv(name)
struct sysinfo { unsigned long totalram; unsigned long mem_unit; };
static int sysinfo(struct sysinfo *out) { out->totalram = 4000000; out->mem_unit = 4096; return 0; }
STUB
  awk '/^static int jyt_read_unsigned_file\(/{p=1} p{print} p&&/^}$/{exit}' runtime/pal_process_env.c
  # The splice must carry the 446a cgroup-v2 walkup resolver, because jyt_linux_cgroup_limit_bytes now routes through it and the branch otherwise stops type-checking.
  awk '/^static int jyt_linux_cgroup_v2_binding\(/{p=1} p{print} p&&/^}$/{exit}' runtime/pal_process_env.c
  awk '/^static unsigned long long jyt_linux_cgroup_limit_bytes\(/{p=1} p{print} p&&/^}$/{exit}' runtime/pal_process_env.c
  printf 'static unsigned long long gov_linux_body(int *dedicated_out) {\n'
  printf '  int dedicated = 0;\n  unsigned long long limit = 0;\n'
  awk '/^unsigned long long jyt_memory_governing_limit_bytes\(int \*dedicated_out\) \{/{f=1}
       f&&/^#elif defined\(__linux__\)$/{p=1;next}
       p&&/^#endif$/{exit} p' runtime/pal_process_env.c
  printf '  if (dedicated_out) *dedicated_out = dedicated;\n  return limit;\n}\n'
  printf 'int main(void){ int d = -1; unsigned long long v = gov_linux_body(&d); printf("%%llu %%d\\n", v, d); return 0; }\n'
} > "$LX/harness.c"
grep -q 'jyt_linux_cgroup_limit_bytes()' "$LX/harness.c" \
  || fail "splice did not capture the Linux governing-limit branch -- every assertion below would be vacuous"
grep -q 'info.totalram' "$LX/harness.c" \
  || fail "splice did not capture the sysinfo fallback -- the root-cgroup assertion below would be vacuous"
sed -e "s#\"/sys/fs/cgroup/memory.max\"#\"$LX/fake/memory.max\"#" \
    -e "s#\"/sys/fs/cgroup/memory/memory.limit_in_bytes\"#\"$LX/fake/limit_in_bytes\"#" \
    "$LX/harness.c" > "$LX/harness_fake.c"
cc -O3 -DNDEBUG -Wall -Wextra -Werror -std=c11 -o "$LX/harness" "$LX/harness_fake.c" 2> "$LX/cc.log" \
  || fail "the Linux governing-limit branch does not compile warning-clean: $(cat "$LX/cc.log")"

expect_lx() { # $1=expected "bytes dedicated" $2=why
  # env is passed explicitly per call via LX_ENV: a VAR=val prefix on a POSIX sh FUNCTION persists and would silently couple cases.
  _got=$(env $LX_ENV "$LX/harness")
  [ "$_got" = "$1" ] || fail "Linux governing-limit branch returned '$_got', expected '$1' -- $2"
}
# Since 446a the v2 read is the WALKUP resolver (JYT_CGROUP_BASE/JYT_CGROUP_SELF_FILE fixture contract); the old hardcoded-root fake files only reach the v1 fallback.
CG="$LX/fake/cg"
mkdir -p "$CG/system.slice/hey.service/leafscope"
printf '0::/system.slice/hey.service/leafscope\n' > "$LX/fake/selfcgroup"
printf '2147483648\n' > "$CG/system.slice/hey.service/memory.max"
LX_ENV="JYT_CGROUP_BASE=$CG JYT_CGROUP_SELF_FILE=$LX/fake/selfcgroup"
expect_lx "2147483648 1" "a real cgroup memory.max (on an ANCESTOR, via the walkup) must BE the governing limit and must be marked DEDICATED -- the 60/45/80 fractions hang off that flag"
printf 'max\n' > "$CG/system.slice/hey.service/memory.max"
rm -f "$LX/fake/limit_in_bytes"
expect_lx "16384000000 0" "an unlimited ('max') cgroup must fall back to the machine total (4000000 pages * 4096) and be marked SHARED, so the more conservative 30/22/40 fractions apply"
rm -f "$CG/system.slice/hey.service/memory.max" "$LX/fake/selfcgroup"
LX_ENV=""
expect_lx "16384000000 0" "with no cgroup state at all the machine total must still be found"

# PINNED artifact inspection, not behavioural: this is what fails the day the governing-limit function is inlined away, renamed, or quietly repointed at something other than the machine's real size.
step "PIN: the governing-limit function exists in the compiled binary"
nm "$RUNTIME_BIN" > "$WORK/runtime.nm" 2>/dev/null || fail "nm $RUNTIME_BIN produced nothing"
[ -s "$WORK/runtime.nm" ] || fail "empty symbol table -- the pins below would vacuously pass"
grep -q 'jyt_memory_governing_limit_bytes' "$WORK/runtime.nm" \
  || fail "jyt_memory_governing_limit_bytes is not in the symbol table"
# Positive control for the extraction itself.
grep -q 'jyt_memory_kill_pressure_bytes_builtin' "$WORK/runtime.nm" \
  || fail "the symbol table lacks the known-present kill-pressure sampler -- extraction is broken"

if [ "$(uname -s)" = "Darwin" ]; then
  step "PIN: the Darwin body asks the kernel for hw.memsize"
  strings -a "$RUNTIME_BIN" > "$WORK/runtime.strings" 2>/dev/null || fail "strings $RUNTIME_BIN produced nothing"
  [ -s "$WORK/runtime.strings" ] || fail "empty strings output -- the pin below would vacuously pass"
  grep -qx 'hw.memsize' "$WORK/runtime.strings" \
    || fail "the hw.memsize sysctl name is not in the binary -- the Darwin governing-limit body is gone or was repointed"
  step "PIN: the user-facing Memory.rss surface still means RESIDENT"
  # The instruction-level pin (MACH_TASK_BASIC_INFO == 0x14) lives in regression_web_kill_pressure_ceiling.sh; this is the liveness half.
  printf 'program\n  says Memory.rss_bytes()\nend\n' > "$WORK/rss_surface.jyt"
  "$HEY" "$WORK/rss_surface.jyt" > "$WORK/rss_surface.out" 2>&1 \
    || fail "memory_rss_bytes() no longer runs: $(cat "$WORK/rss_surface.out")"
  RSS_VALUE=$(head -n 1 "$WORK/rss_surface.out")
  case "$RSS_VALUE" in ''|*[!0-9]*) fail "memory_rss_bytes() did not print an integer, got: '$RSS_VALUE'" ;; esac
  [ "$RSS_VALUE" -gt 0 ] || fail "memory_rss_bytes() returned $RSS_VALUE; a live resident sample is never 0"
else
  printf 'step: SKIPPED (hw.memsize pin is a Darwin assertion; this host is %s). The behavioural proofs above all ran.\n' "$(uname -s)"
fi

printf 'regression_web_relative_thresholds PASSED\n'
