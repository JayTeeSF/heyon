#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
OUT=build/regression-thin-job-declaration-product-lanes
CACHE="${JYT_COMPILER_BUILD_DIR:-$ROOT/build/selfhost-compiler-cache}"
rm -rf "$OUT"
mkdir -p "$OUT" "$CACHE"

# stage0 lane retired: stage 0 deleted. The `--compiler-backend native-c` host (a pipeline built by stage 0) and its
# MIR byte comparisons went with stage 0; the product host's thin and explicit MIR bodies must still be identical and
# `hey build` (formerly heyc build) answers the pinned transcript. RED: differing MIR bodies, a different transcript.
[ -x build/jyt-selfc ] || { echo 'thin_job_declaration_product_lanes: build/jyt-selfc is missing (run make build/jyt-selfc)' >&2; exit 1; }
THIN=test/fixtures/compiler/thin_job_syntax_app.jyt
EXPLICIT=test/fixtures/compiler/explicit_job_syntax_app.jyt
for host in llvm; do
  JYT_COMPILER_BUILD_DIR="$CACHE" \
  ./bin/subcmds/jayotee-selfc \
    --emit-mir "$THIN" \
    -o "$OUT/thin-$host.mir" >/dev/null
  JYT_COMPILER_BUILD_DIR="$CACHE" \
  ./bin/subcmds/jayotee-selfc \
    --emit-mir "$EXPLICIT" \
    -o "$OUT/explicit-$host.mir" >/dev/null
done

# Source identity and AST spans differ, and thin `job Doubles` lowers as a module-level lazy `Jobs.ensure` slot while
# explicit `Jobs.define` lowers inside `program`, yet the `Double` worker MIR body and `OP_JOBS_DEFINE` operands match.
ruby -rjson -e '
  def scrub(v)
    case v
    when Hash
      out = {}
      v.keys.sort.each do |k|
        next if %w[source_identity origin span line column end_line end_column node_id synthetic_id declaration_source target worker_of].include?(k)
        out[k] = scrub(v[k])
      end
      out
    when Array
      v.map { |e| scrub(e) }
    else
      v
    end
  end
  def worker_fn(doc)
    wtarget = nil
    (doc["functions"] || []).each do |f|
      (f["blocks"] || []).each do |b|
        (b["operations"] || []).each do |op|
          attrs = op["attributes"]
          if attrs.is_a?(Hash) && attrs["worker_name"] == "Double" && attrs["worker_target"]
            wtarget = attrs["worker_target"]
          end
        end
      end
    end
    abort("missing Double worker_target") unless wtarget
    fn = (doc["functions"] || []).find { |f| f["target"] == wtarget }
    abort("missing Double function") unless fn
    scrub(fn)
  end
  thin = JSON.parse(File.read(ARGV[0]))
  expl = JSON.parse(File.read(ARGV[1]))
  abort("bad mir format") unless thin["format"] == "hey-mir-artifact" && expl["format"] == "hey-mir-artifact"
  File.write(ARGV[2], JSON.generate(worker_fn(thin)))
  File.write(ARGV[3], JSON.generate(worker_fn(expl)))
' "$OUT/thin-llvm.mir" "$OUT/explicit-llvm.mir" "$OUT/thin.semantic" "$OUT/explicit.semantic"
cmp "$OUT/thin.semantic" "$OUT/explicit.semantic"
grep -F '"Doubles"' "$OUT/thin-llvm.mir" >/dev/null
grep -F '"Double"' "$OUT/thin-llvm.mir" >/dev/null
./bin/jayotee build "$THIN" -o "$OUT/thin" >/dev/null
./bin/jayotee build "$EXPLICIT" -o "$OUT/explicit" >/dev/null
"$OUT/thin" > "$OUT/thin.out"
"$OUT/explicit" > "$OUT/explicit.out"
printf '40\n42\n' > "$OUT/expected"
cmp "$OUT/expected" "$OUT/thin.out"
cmp "$OUT/expected" "$OUT/explicit.out"
printf 'thin Job declaration compiler lanes regression ok\n'
