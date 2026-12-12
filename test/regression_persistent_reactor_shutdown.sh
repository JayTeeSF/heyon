#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
OUT=build/regression-persistent-reactor-shutdown
rm -rf "$OUT"
mkdir -p "$OUT"

show_failure() {
  status=$?
  if [ "$status" -ne 0 ]; then
    printf 'persistent reactor regression failed status=%s soft_fd_limit=%s\n' "$status" "$(ulimit -n)" >&2
    for path in "$OUT"/*.out "$OUT"/*.err
    do
      [ -f "$path" ] || continue
      printf '%s\n' "--- $path ---" >&2
      cat "$path" >&2 || true
    done
  fi
  exit "$status"
}
trap show_failure EXIT HUP INT TERM

# A readiness request owns duplicated watched and cancellation descriptors, and macOS starts shells with a conservative soft limit, so raise the soft limit toward the hard limit before choosing the bounded stress size.
soft_limit="$(ulimit -n)"
hard_limit="$(ulimit -Hn)"
target_limit=8192
case "$hard_limit" in
  unlimited) ;;
  *[!0-9]*) target_limit="$soft_limit" ;;
  *)
    if [ "$hard_limit" -lt "$target_limit" ]; then target_limit="$hard_limit"; fi
    ;;
esac
if [ "$soft_limit" -lt "$target_limit" ]; then
  ulimit -n "$target_limit" 2>/dev/null || true
fi
soft_limit="$(ulimit -n)"
case "$soft_limit" in
  *[!0-9]*) printf 'reactor regression requires a numeric descriptor limit\n' >&2; exit 1 ;;
esac

# Six descriptors per concurrent request is a conservative upper bound; keep a small reserve for the compiler/runtime and round to a multiple of three so the ready/cancel/timeout classes stay exactly balanced.
if [ "$soft_limit" -le 96 ]; then
  printf 'reactor regression requires at least 97 open descriptors; found %s\n' "$soft_limit" >&2
  exit 1
fi
max_concurrent=$(( (soft_limit - 64) / 6 ))
max_concurrent=$(( (max_concurrent / 3) * 3 ))
if [ "$max_concurrent" -lt 12 ]; then
  printf 'reactor regression descriptor budget is too small: %s\n' "$max_concurrent" >&2
  exit 1
fi
stress_total="${HEY_REACTOR_STRESS_TOTAL:-1200}"
shutdown_total="${HEY_REACTOR_SHUTDOWN_TOTAL:-80}"
if [ "$stress_total" -gt "$max_concurrent" ]; then stress_total="$max_concurrent"; fi
if [ "$shutdown_total" -gt "$max_concurrent" ]; then shutdown_total="$max_concurrent"; fi
stress_total=$(( (stress_total / 3) * 3 ))
if [ "$stress_total" -lt 12 ]; then stress_total=12; fi
if [ "$shutdown_total" -lt 1 ]; then shutdown_total=1; fi
printf 'soft_fd_limit=%s stress_total=%s shutdown_total=%s\n' \
  "$soft_limit" "$stress_total" "$shutdown_total" >"$OUT/limits.txt"

sed "s/let total = 1200/let total = $stress_total/" \
  test/fixtures/compiler/reactor_thousand_waits_app.jyt >"$OUT/reactor_thousand_waits_app.jyt"
sed "s/let total = 80/let total = $shutdown_total/" \
  test/fixtures/compiler/reactor_shutdown_app.jyt >"$OUT/reactor_shutdown_app.jyt"
./bin/jayotee build "$OUT/reactor_thousand_waits_app.jyt" -o "$OUT/thousand" >/dev/null
./bin/jayotee build "$OUT/reactor_shutdown_app.jyt" -o "$OUT/shutdown" >/dev/null

JYT_REACTOR_STATS=1 "$OUT/thousand" >"$OUT/thousand.out" 2>"$OUT/thousand.err"
each=$(( stress_total / 3 ))
printf '%s\n%s\n%s\n' "$each" "$each" "$each" >"$OUT/thousand.expected"
cmp "$OUT/thousand.expected" "$OUT/thousand.out"

JYT_REACTOR_STATS=1 "$OUT/shutdown" >"$OUT/shutdown.out" 2>"$OUT/shutdown.err"
printf '%s\n' "$shutdown_total" >"$OUT/shutdown.expected"
cmp "$OUT/shutdown.expected" "$OUT/shutdown.out"

./bin/jayotee tools/check_reactor_stats.jyt \
  "$OUT/thousand.err" "$stress_total" "$OUT/shutdown.err" "$shutdown_total"
printf 'persistent reactor registration and shutdown regression ok waits=%s soft_fd_limit=%s\n' \
  "$(( stress_total + shutdown_total ))" "$soft_limit"
trap - EXIT HUP INT TERM
