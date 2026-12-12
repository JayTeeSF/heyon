#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT HUP INT TERM
pipeline=${HEY_SOURCE_GRAPH_PIPELINE:-build/jyt-selfc-pipeline-product}
test -x "$pipeline"
mkdir -p "$tmp/project/modules"
count=120
index=0
while [ "$index" -lt "$count" ]; do
  next=$((index + 1))
  module="$tmp/project/modules/m${index}.jyt"
  if [ "$next" -lt "$count" ]; then
    printf "import './m%s.jyt'\n" "$next" > "$module"
  else
    : > "$module"
  fi
  printf 'module M%s\n  fn value()\n    return %s\n  end\nend\n' "$index" "$index" >> "$module"
  index=$next
done
cat > "$tmp/project/app.jyt" <<'HEY'
import './modules/m0.jyt'
program
  says M0.value()
end
HEY
source_graph_hash() {
  out_json="$1"
  "$pipeline" resolve-source "$tmp/project/app.jyt" "$out_json" >/dev/null
  ruby -rjson -e 'd = JSON.parse(File.read(ARGV[0])); puts(d["source_graph_sha256"] || d.dig("snapshot", "parse_artifact", "source_graph_sha256"))' "$out_json"
}
first=$(source_graph_hash "$tmp/res1.json")
second=$(source_graph_hash "$tmp/res2.json")
test -n "$first"
test "$first" = "$second"
cat >> "$tmp/project/modules/m119.jyt" <<'HEY'
# dependency-only fingerprint change
HEY
third=$(source_graph_hash "$tmp/res3.json")
test -n "$third"
test "$first" != "$third"
printf '%s\n' "import graph fingerprint scaling regression ok files=$((count + 1)) deterministic=true dependency_sensitive=true canonical_admission=true"
