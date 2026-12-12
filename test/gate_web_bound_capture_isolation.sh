#!/usr/bin/env bash
# A record bound into stacked routes must stay intact while concurrent handler workers call them,
# and the finite serve must drain and the process exit cleanly (queue_runner 611a finite-drain SIGSEGV). JYT_RC_ASSERT
# aborts as soon as a second thread reads a captured environment, so a light load fails deterministically.
set -euo pipefail
root="$(CDPATH='' cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$root"
work="${JYT_WEB_BOUND_CAPTURE_WORK:-$root/build/gate-web-bound-capture}"
pipeline="${JYT_SELFC_BOOTSTRAP_PIPELINE:-$root/build/jyt-selfc-pipeline-product}"
runtime="${HEY_WEB_BOUND_CAPTURE_RUNTIME_OBJECT:-$root/build/jyt_runtime.o}"
runs="${HEY_WEB_BOUND_CAPTURE_RUNS:-3}"
rm -rf "$work"; mkdir -p "$work"
export XDG_CACHE_HOME="$work/cache" JYT_HTGZ_KEEP_CACHE_HOME=0 HTGZ_KEEP_CACHE_HOME=0
source libexec/htgz-env.sh
tls_flags=$(bin/subcmds/jayotee-openssl-flags libs)
tls_inc=$(bin/subcmds/jayotee-openssl-flags cflags)
read -r -a tls_libs <<< "$tls_flags"
read -r -a tls_cflags <<< "$tls_inc"
platform_libs=()
if [ "$(uname -s)" = Linux ]; then platform_libs=(-ldl -lm); fi
cc_bin="${JYT_LLVM_CC:-clang}"

"$pipeline" compile-llvm test/fixtures/web_readiness/bound_capture.jyt "$work/bound_capture.ll"
"$cc_bin" -Wno-override-module -pthread "$work/bound_capture.ll" "$runtime" \
  "${tls_libs[@]}" "${platform_libs[@]}" -o "$work/normal"
# The sanitizer runtime turns a shared capture's lost refcount update into a deterministic report.
"$cc_bin" -O1 -g -DNDEBUG -std=c11 -pthread -fsanitize=address -fno-omit-frame-pointer \
  "${tls_cflags[@]}" -DHEY_VERSION=\"gate\" -Iruntime -c runtime/jyt_runtime_bundle.c -o "$work/hey_runtime_asan.o"
"$cc_bin" -Wno-override-module -pthread -fsanitize=address "$work/bound_capture.ll" "$work/hey_runtime_asan.o" \
  "${tls_libs[@]}" "${platform_libs[@]}" -o "$work/asan"

bounded() {
  if command -v gtimeout >/dev/null 2>&1; then gtimeout -k 3 60 "$@"
  elif command -v timeout >/dev/null 2>&1; then timeout -k 3 60 "$@"
  else perl -e 'alarm shift; exec @ARGV or die $!' 60 "$@"; fi
}
fail() {
  cat "$out" "$err" >&2 || true
  printf 'web bound capture gate failed (%s run %s): %s\n' "$variant" "$run" "$*" >&2
  exit 1
}
for variant in normal asan; do
  for run in $(seq 1 "$runs"); do
    out="$work/$variant.$run.out"; err="$work/$variant.$run.err"
    status=0
    JYT_RC_ASSERT=1 JYT_WEB_WATCHDOG_MS=0 ASAN_OPTIONS=detect_leaks=0:abort_on_error=0 \
      bounded "$work/$variant" >"$out" 2>"$err" || status=$?
    [ "$status" -eq 0 ] || fail "process exited with status $status"
    [ "$(grep -Fxc 'bound capture serve drained' "$out" || true)" -eq 1 ] || fail 'serve did not drain every request'
    [ "$(grep -Fxc 'client good 80' "$out" || true)" -eq 4 ] || fail 'a bound handler returned a wrong response'
    [ ! -s "$err" ] || fail 'unexpected runtime diagnostics'
  done
done
printf 'web_bound_capture_isolation=native PASS (%s runs per runtime)\n' "$runs"
