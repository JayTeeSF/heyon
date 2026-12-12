#!/usr/bin/env bash
# Two checkouts of one commit at different paths build byte-identical C tools and compute the same build-cache keys.
#
# Every cached stage is keyed on its producers' bytes and on source-graph hashes. When either depended on the
# checkout's location, a release re-run from a fresh directory (606a R6) missed every cache entry and rebuilt the
# self-compile from scratch. The gate copies this commit's tracked files to two directories at different depths,
# builds build/jayotee in each (the C-built product tool over the same runtime and compiler-node objects; the
# gate built build/heyc before stage 0 was deleted), compares the bytes, and asks each copy's build cache for the
# key of a stage keyed on a source graph and on that producer. The graph walk is each copy's own pipeline source,
# interpreted by this checkout's hey (REPRO_GATE_TOOLS=<build dir> to use another build).
# RED: differing bytes, or differing keys, fail.
#
# Usage: test/gate_reproducible_checkouts.sh   (REPRO_GATE_TOOLS=<build dir>; default build/)
set -u
for v in $(env | sed -n 's/^\(HEY_[A-Z0-9_]*\)=.*/\1/p'); do unset "$v"; done
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
B="$(cd "${REPRO_GATE_TOOLS:-$ROOT/build}" && pwd)"
fail() { echo "reproducible-checkouts gate: FAIL: $*" >&2; exit 1; }
[ -x "$B/hey" ] || fail "missing $B/hey (run make build/jayotee)"
work="$(mktemp -d "${TMPDIR:-/tmp}/reproducible_checkouts.XXXXXX")" || exit 2
work="$(cd "$work" && pwd -P)"
trap 'rm -rf "$work"' EXIT
copies="$work/a $work/b/deeper/path"
for copy in $copies; do
  mkdir -p "$copy"
  (cd "$ROOT" && git ls-files -z | tar --null -T - -cf - ) | tar -xf - -C "$copy" || fail "could not copy the tree to $copy"
  (cd "$copy" && make -j4 build/jayotee > "$copy.make.log" 2>&1) || { tail -20 "$copy.make.log" >&2; fail "build/jayotee did not build in $copy"; }
done
set -- $copies
cmp -s "$1/build/jayotee" "$2/build/jayotee" || fail "build/jayotee differs between $1 and $2 ($(cmp "$1/build/jayotee" "$2/build/jayotee" | head -1))"
echo "hey identical: $(shasum -a 256 "$1/build/jayotee" | cut -c1-16)"
key_in() {
  local copy="$1"
  cat > "$copy.graph" <<WRAP
#!/usr/bin/env bash
cd "$copy" && exec env HEY_SELFC_RESOLVER="$B/hey-resolve" "$B/hey-selfc-pipeline-product" "\$@"
WRAP
  chmod +x "$copy.graph"
  (cd "$copy" && env JYT_BUILD_CACHE_GRAPH_TOOL="$copy.graph" JYT_BUILD_CACHE="$copy.cache" \
    "$B/hey-bootstrap" cache key --name hey-resolve --output build/jyt-resolve \
      --source tools/jyt_resolve_program.jyt --producer build/jayotee -- \
      env JYT_ROOT="$copy" JYT_STDLIB_PATH="$copy/stdlib" bin/jayotee build --keep-ir tools/jyt_resolve_program.jyt -o build/jyt-resolve)
}
k1="$(key_in "$1")" || fail "no cache key in $1"
k2="$(key_in "$2")" || fail "no cache key in $2"
echo "key a: $k1"
echo "key b: $k2"
[ -n "$k1" ] && [ "$k1" = "$k2" ] || fail "the two checkouts compute different cache keys"
echo "reproducible_checkouts=PASS"
