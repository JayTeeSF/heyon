#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
. "$ROOT/test/lib/a2a_symbol.sh"
OUT=build/regression-self-tail-call-llvm
rm -rf "$OUT"
mkdir -p "$OUT"
# Built by the product (`hey build`; formerly heyc build, stage 0 deleted); --receipt names the sidecar directory
# the link plan is read from and --keep-ir leaves app.ll. RED: an answer other than 500000500000.
[ -x build/jyt-selfc ] || { echo 'self_tail_call_llvm: build/jyt-selfc is missing (run make build/jyt-selfc)' >&2; exit 1; }
./bin/jayotee build --receipt --keep-ir test/fixtures/compiler/self_tail_call_llvm.jyt -o "$OUT/app" >"$OUT/build.out" 2>"$OUT/build.err"
"$OUT/app" >"$OUT/stdout" 2>"$OUT/stderr"
printf '500000500000\n' >"$OUT/expected"
cmp "$OUT/expected" "$OUT/stdout"
test ! -s "$OUT/stderr"
# A2a: `sum_down` is defined at the symbol its IDENTITY names, not at `jyt_fn_` + its spelling. The self-tail
# assertion is about the CALL SHAPE (musttail), so it resolves the symbol from the compilation's own link plan
# rather than assuming one -- hard-coding the old spelling here would go green again on a name-keyed regression.
./build/jyt-selfc test/fixtures/compiler/self_tail_call_llvm.jyt --emit-hir -o "$OUT/program.hir" >/dev/null
./build/jyt-selfc test/fixtures/compiler/self_tail_call_llvm.jyt --emit-mir -o "$OUT/program.mir" >/dev/null
SUM_DOWN_PAT="$(ruby -rjson -e '
  hir = JSON.parse(File.read(ARGV[0]))
  doc = JSON.parse(File.read(ARGV[1]))
  name = ARGV[2]
  targets = doc["targets"] || []
  orig = targets.find { |t| (t["export_name"] || t["name"]) == name }
  orig_id = orig && orig["target"]
  if orig_id.nil?
    ht = (hir["targets"] || []).find { |t| (t["export_name"] || t["name"]) == name }
    orig_id = { "unit" => ht.dig("target", "unit_id"), "id" => ht.dig("target", "function_id") } if ht
  end
  abort("missing target #{name}") unless orig_id
  syms = []
  syms << orig["symbol"] if orig && orig["symbol"]
  (doc["functions"] || []).each do |f|
    if f["worker_of"] == orig_id || f["target"] == orig_id
      wt = targets.find { |t| t["target"] == f["target"] }
      syms << wt["symbol"] if wt && wt["symbol"]
    end
  end
  syms.uniq!
  abort("missing MIR symbols for #{name}") if syms.empty?
  puts syms.join("|")
' "$OUT/program.hir" "$OUT/program.mir" sum_down)"
grep -E "musttail call (i64|ptr) @(${SUM_DOWN_PAT})\(" "$OUT/app.ll" >/dev/null
grep -F '"format":"hey-mir-artifact"' "$OUT/program.mir" >/dev/null
! grep -F 'native-C compatibility' "$OUT/build.err" >/dev/null 2>&1
printf 'self tail call MIR elimination regression ok\n'
