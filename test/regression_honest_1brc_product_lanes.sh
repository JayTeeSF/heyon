#!/usr/bin/env sh
# The 1BRC programs are ordinary Hey: each compiles through the product pipeline (HIR, MIR, LLVM) and prints
# the challenge's answer. This checks results only; speed is measured and published, never gated here.
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
OUT=build/regression-honest-1brc-product-lanes
COMPILER_CACHE="${JYT_COMPILER_BUILD_DIR:-$ROOT/build/selfhost-compiler-cache}"
rm -rf "$OUT"
mkdir -p "$OUT" "$COMPILER_CACHE"
# A missing product compiler is a failure, never a skip.
[ -x "$ROOT/build/jyt-selfc-pipeline-product" ] || [ -x "$ROOT/build/jyt-selfc-pipeline" ] || { echo 'honest 1brc: build/jyt-selfc-pipeline-product is missing; run make build/jyt-selfc-pipeline-product' >&2; exit 1; }

cat > "$OUT/single.expected" <<'OUT'
implementation	workers	rows	stations	runtime_ms
hey-single	1	5	3	0
Alpha=3.0/4.0/5.0,Zed=1.0/1.5/2.0,Åbo=-2.0/-2.0/-2.0
OUT
cat > "$OUT/actors.expected" <<'OUT'
implementation	workers	rows	stations	runtime_ms
hey-actors	2	5	3	0
Alpha=3.0/4.0/5.0,Zed=1.0/1.5/2.0,Åbo=-2.0/-2.0/-2.0
OUT

for app in single actors; do
  JYT_COMPILER_BUILD_DIR="$COMPILER_CACHE" \
  ./bin/jayotee build \
    "examples/one_brc_$app.jyt" \
    -o "$OUT/$app" >/dev/null
  "$OUT/$app" >"$OUT/$app.out"
  cmp "$OUT/$app.expected" "$OUT/$app.out"
done

# The scale harness runs both programs on a sample and requires every worker count to print the same answer.
printf 'Zed;1.0\nÅbo;-2.0\nAlpha;3.0\nZed;2.0\nAlpha;5.0\n' > "$OUT/sample.txt"
# The harness is built with the product compiler (`hey build`; it was a stage-0 build before stage 0 was deleted).
./bin/jayotee build examples/one_brc_scale.jyt -o "$OUT/scale" >/dev/null
"$OUT/scale" "$OUT/sample.txt" "$OUT/scale.tsv" 2 "$OUT/single" "$OUT/actors" 60000 5 >"$OUT/scale.out"
awk -F '\t' 'NR > 1 && $6 != "ok" { bad = 1 } END { exit bad }' "$OUT/scale.tsv"
test "$(awk 'END { print NR }' "$OUT/scale.tsv")" -eq 3

# Retired benchmark-shaped surfaces stay gone: a shared 1BRC library, its module names, and the runtime and
# compiler entry points that were keyed on it.
old_runtime_prefix='hey_one''_brc_'
old_llvm_prefix='hey_llvm_one''_brc_'
retired_table='byte_''table'
retired_module='stdlib:''tables'
retired_library='lib/one''_brc'
retired_facade='OneBrc'
# --exclude-dir=agents is deliberate: the append-only agent ledger names the retired surface as history; the ban still covers every product surface.
for retired in "$old_runtime_prefix" "$old_llvm_prefix" "$retired_table" "$retired_module" "$retired_library" "$retired_facade"; do
  if grep -R -n -F --exclude-dir=agents "$retired" runtime stdlib examples tools specs bin Makefile >/dev/null 2>&1; then
    echo "retired 1BRC surface remains: $retired" >&2
    exit 1
  fi
done
printf 'honest 1brc product lanes regression ok apps=2 scale_parity=true\n'
