#!/usr/bin/env sh
set -eu

ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"

PATHS_FILE="${HEY_LLVM_UNSUPPORTED_PATHS:-test/llvm-v205-unsupported.paths}"
OUT_OVERRIDE="${HEY_LLVM_UNSUPPORTED_OUT:-}"
JOBS="${JYT_LLVM_UNSUPPORTED_JOBS:-4}"

# Contracts may invoke this inventory concurrently, so a fixed default output directory would let one run delete another's results: default to an isolated run dir, removed only after success.
ephemeral_out=false
if [ -n "$OUT_OVERRIDE" ]; then
  OUT="$OUT_OVERRIDE"
  rm -rf "$OUT"
  mkdir -p "$OUT"
else
  OUT_BASE="build/llvm-v205-unsupported-closure"
  mkdir -p "$OUT_BASE"
  OUT=$(mktemp -d "$OUT_BASE/run.XXXXXX")
  ephemeral_out=true
fi

if [ ! -f "$PATHS_FILE" ]; then
  echo "llvm unsupported closure: missing path inventory: $PATHS_FILE" >&2
  exit 2
fi

# Every path builds with the product compiler (formerly heyc build; stage 0 is deleted). A missing product compiler
# is a failure, never a skip.
[ -x build/jyt-selfc ] || { echo "llvm unsupported closure: RED build/jyt-selfc is missing (run make build/jyt-selfc)" >&2; exit 1; }
mkdir -p "$OUT/bin" "$OUT/log" "$OUT/result"

index=0
: > "$OUT/index.tsv"
while IFS= read -r path || [ -n "$path" ]; do
  [ -n "$path" ] || continue
  index=$((index + 1))
  printf '%s\t%s\n' "$index" "$path" >> "$OUT/index.tsv"
done < "$PATHS_FILE"

if [ "$index" -ne 59 ]; then
  echo "llvm unsupported closure: expected 59 paths, found $index" >&2
  exit 2
fi

SERIAL_PATH="tools/check_ergonomic_examples.jyt"
awk -F '\t' -v serial="$SERIAL_PATH" '$2 != serial {print}' "$OUT/index.tsv" | xargs -P "$JOBS" -n 2 sh -c '
  out_root="$1"
  number="$2"
  path="$3"
  binary="$out_root/bin/$number"
  log="$out_root/log/$number.log"
  result="$out_root/result/$number.tsv"
  if ./bin/jayotee build "$path" -o "$binary" >"$log" 2>&1; then
    printf "%s\tpass\t%s\n" "$number" "$path" > "$result"
  else
    printf "%s\tfail\t%s\n" "$number" "$path" > "$result"
  fi
' sh "$OUT"

while IFS="$(printf '\t')" read -r number path; do
  [ "$path" = "$SERIAL_PATH" ] || continue
  binary="$OUT/bin/$number"
  log="$OUT/log/$number.log"
  result="$OUT/result/$number.tsv"
  if ./bin/jayotee build "$path" -o "$binary" >"$log" 2>&1; then
    printf '%s\tpass\t%s\n' "$number" "$path" > "$result"
  else
    printf '%s\tfail\t%s\n' "$number" "$path" > "$result"
  fi
done < "$OUT/index.tsv"

cat "$OUT"/result/*.tsv | sort -n > "$OUT/results.tsv"
passed=$(awk -F '\t' '$2 == "pass" {count++} END {print count + 0}' "$OUT/results.tsv")
failed=$(awk -F '\t' '$2 == "fail" {count++} END {print count + 0}' "$OUT/results.tsv")

if [ "$failed" -ne 0 ] || [ "$passed" -ne 59 ]; then
  echo "llvm_v205_unsupported_closure failed passed=$passed failed=$failed total=$index" >&2
  awk -F '\t' '$2 == "fail" {print}' "$OUT/results.tsv" >&2
  while IFS="$(printf '\t')" read -r number status path; do
    [ "$status" = fail ] || continue
    echo "--- $path ---" >&2
    tail -n 20 "$OUT/log/$number.log" >&2 || true
  done < "$OUT/results.tsv"
  exit 1
fi

printf 'llvm_v205_unsupported_closure ok=%s failed=%s total=%s jobs=%s serial_path=%s isolated_out=true\n' "$passed" "$failed" "$index" "$JOBS" "$SERIAL_PATH"

if [ "$ephemeral_out" = true ]; then
  rm -rf "$OUT"
fi
