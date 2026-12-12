#!/usr/bin/env bash
# Worker resource hooks bound to a shared record (worker_resource: {open: bind(open, spec), ...}) must stay intact
# while many serving workers open, retire and reopen (queue_runner 611a War Room/VSS report). JYT_RC_ASSERT makes
# any captured environment read by a second thread abort, so a shared hook fails deterministically.
set -euo pipefail
root="$(CDPATH='' cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$root"
work="${JYT_WEB_BOUND_RESOURCE_WORK:-$root/build/gate-web-bound-resource}"
pipeline="${JYT_SELFC_BOOTSTRAP_PIPELINE:-$root/build/jyt-selfc-pipeline-product}"
runtime="${HEY_WEB_BOUND_RESOURCE_RUNTIME_OBJECT:-$root/build/jyt_runtime.o}"
asan_runs="${HEY_WEB_BOUND_RESOURCE_ASAN_RUNS:-2}"
rm -rf "$work"; mkdir -p "$work"
export XDG_CACHE_HOME="$work/cache" JYT_HTGZ_KEEP_CACHE_HOME=0 HTGZ_KEEP_CACHE_HOME=0
source libexec/htgz-env.sh
read -r -a tls_libs <<< "$(bin/subcmds/jayotee-openssl-flags libs)"
read -r -a tls_cflags <<< "$(bin/subcmds/jayotee-openssl-flags cflags)"
platform_libs=()
if [ "$(uname -s)" = Linux ]; then platform_libs=(-ldl -lm); fi
cc_bin="${JYT_LLVM_CC:-clang}"
"$pipeline" compile-llvm test/fixtures/web_readiness/bound_resource.jyt "$work/bound_resource.ll"
"$cc_bin" -Wno-override-module -pthread "$work/bound_resource.ll" "$runtime" "${tls_libs[@]}" "${platform_libs[@]}" -o "$work/normal"
"$cc_bin" -O1 -g -std=c11 -pthread -fsanitize=address -fno-omit-frame-pointer "${tls_cflags[@]}" -DHEY_VERSION=\"gate\" \
  -Iruntime -c runtime/jyt_runtime_bundle.c -o "$work/hey_runtime_asan.o"
"$cc_bin" -Wno-override-module -pthread -fsanitize=address "$work/bound_resource.ll" "$work/hey_runtime_asan.o" \
  "${tls_libs[@]}" "${platform_libs[@]}" -o "$work/asan"
bounded() {
  if command -v gtimeout >/dev/null 2>&1; then gtimeout -k 3 180 "$@"
  elif command -v timeout >/dev/null 2>&1; then timeout -k 3 180 "$@"
  else perl -e 'alarm shift; exec @ARGV or die $!' 180 "$@"; fi
}
fail() { cat "$out" >&2 || true; printf 'web bound resource gate failed (%s %s run %s): %s\n' "$variant" "$backend" "$run" "$*" >&2; exit 1; }
trap '' PIPE
for backend in poll auto; do
  for variant in normal asan; do
    runs=1; [ "$variant" = asan ] && runs="$asan_runs"
    for run in $(seq 1 "$runs"); do
      out="$work/$variant.$backend.$run.out"
      status=0
      JYT_RC_ASSERT=1 HEY_WEB_BOUND_RESOURCE_BACKEND="$backend" JYT_WEB_CONN_IDLE_MS=100 JYT_WEB_WATCHDOG_MS=0 \
        ASAN_OPTIONS=detect_leaks=0 bounded "$work/$variant" >"$out" 2>&1 || status=$?
      [ "$status" -eq 0 ] || fail "process exited with status $status"
      grep -Fxq 'bound resource serve drained' "$out" || fail 'serve did not drain every request'
      [ "$(grep -Fxc 'client good 12' "$out" || true)" -eq 16 ] || fail 'a worker lost its bound resource'
    done
  done
done
printf 'web_bound_resource_isolation=native PASS (%s asan runs per backend)\n' "$asan_runs"
