#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"

# Every example must route through the Hey-owned textual emitter: the receipt must say `selfhost_consumer=hey-llvm-text` and any Stage-0 `direct-mir` fallback is a contract failure; the builds are independent so they fan out, after one warm build that materializes the shared bootstrap the workers must not race to create.
out="build/hey-llvm-receipts"

# Worker mode: build one example and record its route verdict.
if [ "${1:-}" = "--one" ]; then
  src="$2"
  name=$(basename "$src" .jyt)
  log="$out/$name.build.log"
  if grep -q '^  expect error ' "$src" 2>/dev/null; then
    if ! ./bin/subcmds/jayotee-selfc --receipt "$src" -o "$out/$name" >"$log" 2>&1; then
      printf 'COVERED\n' > "$out/$name.verdict"
      exit 0
    fi
  fi
  if ! ./bin/subcmds/jayotee-selfc --receipt "$src" -o "$out/$name" >"$log" 2>&1; then
    printf 'FAILBUILD\n' > "$out/$name.verdict"
    exit 0
  fi
  if grep -qx 'selfhost_consumer=hey-llvm-text' "$log"; then
    printf 'COVERED\n' > "$out/$name.verdict"
  else
    printf 'FALLBACK\n' > "$out/$name.verdict"
  fi
  exit 0
fi

mkdir -p "$out"
rm -f "$out"/*.verdict
JOBS="${HEY_RECEIPTS_JOBS:-8}"

# Warm the shared bootstrap exactly once BEFORE the fan-out, or concurrent workers race to build it.
warm=$(ls examples/*.jyt | head -1)
if ! ./bin/subcmds/jayotee-selfc --receipt "$warm" -o "$out/_warm" >"$out/_warm.log" 2>&1; then
  echo "receipt warm build failed: $warm" >&2
  tail -3 "$out/_warm.log" >&2
  exit 1
fi

ls examples/*.jyt | xargs -P "$JOBS" -n 1 sh "$0" --one

total=0
covered=0
fallbacks=""
failed=""
for src in examples/*.jyt; do
  name=$(basename "$src" .jyt)
  total=$((total + 1))
  verdict=$(cat "$out/$name.verdict" 2>/dev/null || printf 'MISSING')
  case "$verdict" in
    COVERED) covered=$((covered + 1)) ;;
    FALLBACK) fallbacks="$fallbacks $name" ;;
    *) failed="$failed $name" ;;
  esac
done
if [ -n "$failed" ]; then
  echo "receipt build failed:$failed" >&2
  for name in $failed; do
    [ -f "$out/$name.build.log" ] && { echo "--- $name ---" >&2; tail -3 "$out/$name.build.log" >&2; }
  done
  exit 1
fi
if [ -n "$fallbacks" ]; then
  echo "examples fell back off the Hey emitter:$fallbacks" >&2
  exit 1
fi
# A monotone FLOOR, never a pinned `-ne N` (which broke on every corpus addition): growth is silent, shrink is loud, and it is checked against a SECOND producer -- the per-example receipts this run just wrote -- so the check cannot agree with itself.
CORPUS_FLOOR=106
if [ "$total" -lt "$CORPUS_FLOOR" ]; then
  echo "corpus SHRANK below the floor: floor $CORPUS_FLOOR, saw $total" >&2
  exit 1
fi
if [ "$covered" -ne "$total" ]; then
  echo "corpus/receipt count mismatch: $total examples on disk, $covered receipts produced" >&2
  exit 1
fi
printf 'hey llvm receipts ok examples=%s consumer=hey-llvm-text fallbacks=0\n' "$covered"
