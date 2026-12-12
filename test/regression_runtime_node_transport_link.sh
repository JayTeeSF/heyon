#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
OUT=build/regression-runtime-node-transport-link
rm -rf "$OUT"
mkdir -p "$OUT"
cat > "$OUT/plain.jyt" <<'HEY'
import 'stdlib:Text'
program
  says Text.pad_left('7', 3, '0')
end
HEY
# Built by the product (`hey build --keep-ir`, then the toolchain's own `hey link-ll` of that IR, whose link line
# names pure `runtime_object=linked` with zero `compiler_nodes` object).
for tool in build/jyt-selfc build/jyt-toolchain; do
  [ -e "$tool" ] || { echo "runtime_node_transport_link: $tool is missing (run make $tool)" >&2; exit 1; }
done
./bin/jayotee build --keep-ir "$OUT/plain.jyt" -o "$OUT/plain" > "$OUT/build.log" 2>&1
./bin/jayotee link-ll "$OUT/plain.ll" -o "$OUT/plain-relinked" > "$OUT/link.log" 2>&1
grep -x 'llvm_input=hey-llvm-text runtime_object=linked' "$OUT/link.log" >/dev/null
! grep -F 'compiler_nodes' "$OUT/link.log" >/dev/null
for app in plain plain-relinked; do
  actual="$(JYT_ROOT="$ROOT" JYT_STDLIB_PATH="$ROOT/stdlib" "$OUT/$app")"
  [ "$actual" = '007' ]
done
printf '%s\n' 'PASS: runtime-linked applications link purely against runtime_object=linked'
