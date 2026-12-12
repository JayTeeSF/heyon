#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
OUT=build/regression-live-network-io
rm -rf "$OUT"
mkdir -p "$OUT"
for host in native-c llvm; do
  ./bin/subcmds/jayotee-selfc \
    specs/language/931_live_tcp_udp_select_handles.jyt \
    -o "$OUT/$host-app" >"$OUT/$host-build.log"
  timeout 30 "$OUT/$host-app" >"$OUT/$host.out"
done
cmp "$OUT/native-c.out" "$OUT/llvm.out"
test "$(grep -c '^true$' "$OUT/native-c.out")" -eq 6
printf 'live TCP UDP select product lanes regression ok\n'
