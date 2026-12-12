#!/usr/bin/env sh
# Coverage for the publish-lock fix, NOT a path-normalization patch (tools/jyt_run.jyt is deliberately unchanged): both spellings at both depths must give identical NON-EMPTY output, so exit status alone is not an assertion here.
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
cd "$ROOT"

OUT=$(mktemp -d)
trap 'rm -rf "$OUT"' EXIT HUP INT TERM

PROJECT="$OUT/project"
mkdir -p "$PROJECT/probes"
TOKEN="launcher-matrix-$$"
cat > "$PROJECT/probes/probe.jyt" <<EOF
program
  says '$TOKEN'
end
EOF

CACHE="$OUT/cache"
mkdir -p "$CACHE/run" "$CACHE/parser" "$CACHE/source-index" "$CACHE/runtime-objects"

run_hey() {
  workdir=$1
  spelling=$2
  label=$3
  ( cd "$workdir" && env \
      JYT_ROOT="$ROOT" \
      JYT_STDLIB_PATH="$ROOT/stdlib" \
      JYT_COMPILER_BUILD_DIR="$ROOT/build" \
      JYT_CACHE_HOME="$CACHE" \
      JYT_RUN_CACHE_DIR="$CACHE/run" \
      JYT_PARSER_CACHE_DIR="$CACHE/parser" \
      JYT_SOURCE_INDEX_CACHE_DIR="$CACHE/source-index" \
      JYT_RUNTIME_OBJECT_CACHE_DIR="$CACHE/runtime-objects" \
      "$ROOT/bin/jayotee" "$spelling" ) > "$OUT/$label.out" 2> "$OUT/$label.err" && status=0 || status=$?
  if [ "$status" -ne 0 ]; then
    echo "launcher failed: $label (exit $status)" >&2
    cat "$OUT/$label.err" >&2
    exit 1
  fi
  # A silent exit 0 IS the defect, so check non-emptiness before content.
  if [ ! -s "$OUT/$label.out" ]; then
    echo "launcher produced NO OUTPUT: $label" >&2
    exit 1
  fi
  if [ "$(cat "$OUT/$label.out")" != "$TOKEN" ]; then
    echo "launcher produced wrong output: $label" >&2
    cat "$OUT/$label.out" >&2
    exit 1
  fi
}

# All four spelling x depth cells run TWICE: pass 1 is the cold cache, pass 2 the cached replay, which is where a poisoned artifact surfaces.
pass=0
while [ "$pass" -lt 2 ]; do
  pass=$((pass + 1))
  run_hey "$PROJECT" "probes/probe.jyt"           "root-bare-$pass"
  run_hey "$PROJECT" "./probes/probe.jyt"         "root-dot-$pass"
  run_hey "$OUT"     "project/probes/probe.jyt"   "up-bare-$pass"
  run_hey "$OUT"     "./project/probes/probe.jyt" "up-dot-$pass"
done

# All four cells must be byte-identical to each other.
cmp "$OUT/root-bare-1.out" "$OUT/root-dot-1.out"
cmp "$OUT/root-bare-1.out" "$OUT/up-bare-1.out"
cmp "$OUT/root-bare-1.out" "$OUT/up-dot-1.out"
cmp "$OUT/root-bare-1.out" "$OUT/root-bare-2.out"
cmp "$OUT/root-bare-1.out" "$OUT/root-dot-2.out"
cmp "$OUT/root-bare-1.out" "$OUT/up-bare-2.out"
cmp "$OUT/root-bare-1.out" "$OUT/up-dot-2.out"

# A library-kind unit must fail loudly rather than publish a run-cache entry; the before/after unit count is what proves nothing was minted.
cat > "$PROJECT/probes/library.jyt" <<'EOF'
fn helper(value)
  return value
end
EOF
before=$(find "$CACHE/run" -mindepth 1 -maxdepth 1 -type d | wc -l | tr -d ' ')
if ( cd "$PROJECT" && env \
      JYT_ROOT="$ROOT" \
      JYT_STDLIB_PATH="$ROOT/stdlib" \
      JYT_COMPILER_BUILD_DIR="$ROOT/build" \
      JYT_CACHE_HOME="$CACHE" \
      JYT_RUN_CACHE_DIR="$CACHE/run" \
      JYT_PARSER_CACHE_DIR="$CACHE/parser" \
      JYT_SOURCE_INDEX_CACHE_DIR="$CACHE/source-index" \
      JYT_RUNTIME_OBJECT_CACHE_DIR="$CACHE/runtime-objects" \
      "$ROOT/bin/jayotee" ./probes/library.jyt ) > "$OUT/library.out" 2> "$OUT/library.err"; then
  echo "a library-kind source ran as a silent no-op instead of failing" >&2
  exit 1
fi
grep -F 'unit library' "$OUT/library.err" >/dev/null
after=$(find "$CACHE/run" -mindepth 1 -maxdepth 1 -type d | wc -l | tr -d ' ')
if [ "$after" -gt "$((before + 1))" ]; then
  echo "failed compile minted more than its own staging unit: $before -> $after" >&2
  exit 1
fi
find "$CACHE/run" -mindepth 2 -maxdepth 2 -name program -type f | while IFS= read -r app
do
  test -x "$app"
done

echo 'launcher_spelling_matrix_ok=true'
