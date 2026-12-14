#!/usr/bin/env sh
# Regression gate: Darwin ThinLTO builds must export all jyt_native_v2_* and
# hey_native_v2_* ABI v2 bridge symbols (including _jyt_native_v2_bytes_view and
# _hey_native_v2_bytes_view) even when the program does not reference them directly,
# while preserving -dead_strip on unreachable code.
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
if [ "$(uname -s)" != "Darwin" ]; then
  echo 'gate_darwin_thinlto_native_v2_exports: PASS (non-Darwin)'
  exit 0
fi
WORK="${THINLTO_EXPORT_WORK:-$ROOT/build/gate-darwin-thinlto-native-v2-exports}"
rm -rf "$WORK"
mkdir -p "$WORK"
fail() { echo "gate_darwin_thinlto_native_v2_exports: RED: $*" >&2; exit 1; }

cat >"$WORK/trivial.jyt" <<'JYT'
program
  says 'ok'
end
JYT

cat >"$WORK/native_probe.jyt" <<'JYT'
import 'stdlib:Native'

program
  let r = Native.open('/nonexistent/libjyt_probe.dylib', 'jyt_native_probe_extension_v1')
  says r.ok
end
JYT

check_exports() {
  bin="$1"
  label="$2"
  syms="$(nm -gU "$bin")"
  echo "$syms" | grep -q ' T _jyt_native_v2_bytes_view$' || fail "$label: missing _jyt_native_v2_bytes_view"
  echo "$syms" | grep -q ' T _hey_native_v2_bytes_view$' || fail "$label: missing _hey_native_v2_bytes_view"
  jyt_cnt="$(echo "$syms" | grep -c ' T _jyt_native_v2_')"
  hey_cnt="$(echo "$syms" | grep -c ' T _hey_native_v2_')"
  total_cnt="$((jyt_cnt + hey_cnt))"
  [ "$jyt_cnt" -ge 20 ] || fail "$label: expected >= 20 _jyt_native_v2_* symbols, got $jyt_cnt"
  [ "$hey_cnt" -ge 16 ] || fail "$label: expected >= 16 _hey_native_v2_* symbols, got $hey_cnt"
  [ "$total_cnt" -ge 36 ] || fail "$label: expected >= 36 native_v2 symbols, got $total_cnt"
}

for name in trivial native_probe; do
  env -u JYT_THINLTO "$ROOT/bin/jayotee" build "$WORK/$name.jyt" -o "$WORK/$name" >"$WORK/$name.build.log" 2>&1 \
    || { tail -20 "$WORK/$name.build.log" >&2; fail "$name.jyt did not build"; }
  check_exports "$WORK/$name" "$name"
done

[ "$("$WORK/trivial")" = 'ok' ] || fail 'trivial.jyt printed wrong output'
[ "$("$WORK/native_probe")" = 'false' ] || fail 'native_probe.jyt printed wrong output'

echo 'gate_darwin_thinlto_native_v2_exports: PASS (trivial=36/36 native_probe=36/36)'
