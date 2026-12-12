#!/usr/bin/env sh
# hey-cache gc must reach the cache-shaped children of $JYT_COMPILER_BUILD_DIR and NOTHING else (the toolchain lives there too), and must skip units whose publish lock is held.
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
cd "$ROOT"

OUT=$(mktemp -d)
trap 'rm -rf "$OUT"' EXIT HUP INT TERM

BUILD="$OUT/build"
CACHE="$OUT/cache"
mkdir -p "$BUILD" "$CACHE/run" "$CACHE/parser" \
  "$CACHE/source-index" "$CACHE/runtime-objects"

# Toolchain files that must NEVER be collected.
: > "$BUILD/hey"
: > "$BUILD/hey"
: > "$BUILD/hey-selfc"
: > "$BUILD/hey-selfc-pipeline-product"
: > "$BUILD/hey_runtime.o"

# Cache-shaped children that must be collected.
mkdir -p "$BUILD/parser-cache-aaaaaaaaaaaaaaaa"
: > "$BUILD/parser-cache-aaaaaaaaaaaaaaaa/unit.json"
mkdir -p "$BUILD/parser-cache-bbbbbbbbbbbbbbbb"
: > "$BUILD/parser-cache-bbbbbbbbbbbbbbbb/unit.json"
: > "$BUILD/hey-selfc-pipeline-llvm-0.0.0a-deadbeefdeadbeef"

# Deliberate stranded-tmp fixture: interrupted publish temporaries left behind when no lock covers their owning artifact.
: > "$BUILD/hey-selfc-pipeline-llvm-0.0.0a-cafebabecafebabe.tmp.0123456789abcdef0123.ll"
: > "$BUILD/hey-selfc-pipeline-llvm-0.0.0a-cafebabecafebabe.tmp.0123456789abcdef0123.reflection.json"

run_cache() {
  env JYT_CACHE_HOME="$CACHE" \
      JYT_PARSER_CACHE_DIR="$CACHE/parser" \
      JYT_RUN_CACHE_DIR="$CACHE/run" \
      JYT_SOURCE_INDEX_CACHE_DIR="$CACHE/source-index" \
      JYT_RUNTIME_OBJECT_CACHE_DIR="$CACHE/runtime-objects" \
      JYT_COMPILER_BUILD_DIR="$BUILD" \
      ./bin/subcmds/jayotee-cache "$@"
}

# 1. `path` names the covered directories, so the coverage is discoverable and not silent.
run_cache path > "$OUT/paths.out"
grep -F "compiler_build_dir=$BUILD" "$OUT/paths.out" >/dev/null
! grep -F "compiler_ir_cache=" "$OUT/paths.out" >/dev/null

# 2. A HELD lock protects its unit from `gc --all`; this shell owns it, so the liveness probe must report it live.
mkdir "$BUILD/parser-cache-aaaaaaaaaaaaaaaa.lock"
printf '%s\n' "$$" > "$BUILD/parser-cache-aaaaaaaaaaaaaaaa.lock/owner.pid"

# 3. A lock whose owner is gone must be reaped, not honoured forever.
sh -c 'exit 0' &
dead_pid=$!
wait "$dead_pid" || true
mkdir "$BUILD/parser-cache-bbbbbbbbbbbbbbbb.lock"
printf '%s\n' "$dead_pid" > "$BUILD/parser-cache-bbbbbbbbbbbbbbbb.lock/owner.pid"

run_cache gc --all > "$OUT/gc.out" 2>&1

# In-use unit and its live lock survive.
test -d "$BUILD/parser-cache-aaaaaaaaaaaaaaaa"
test -d "$BUILD/parser-cache-aaaaaaaaaaaaaaaa.lock"
grep -F "skipped_in_use=$BUILD/parser-cache-aaaaaaaaaaaaaaaa" "$OUT/gc.out" >/dev/null
grep -F 'skipped_in_use=1' "$OUT/gc.out" >/dev/null

# Stale-locked unit and its dead lock are both collected.
test ! -e "$BUILD/parser-cache-bbbbbbbbbbbbbbbb"
test ! -e "$BUILD/parser-cache-bbbbbbbbbbbbbbbb.lock"

# Reusable emitters and stranded temporaries go.
test ! -e "$BUILD/hey-selfc-pipeline-llvm-0.0.0a-deadbeefdeadbeef"
test ! -e "$BUILD/hey-selfc-pipeline-llvm-0.0.0a-cafebabecafebabe.tmp.0123456789abcdef0123.ll"
test ! -e "$BUILD/hey-selfc-pipeline-llvm-0.0.0a-cafebabecafebabe.tmp.0123456789abcdef0123.reflection.json"

# 4. The toolchain survives -- without this the step above would pass for a gc that deleted the whole build directory.
test -f "$BUILD/hey"
test -f "$BUILD/hey"
test -f "$BUILD/hey-selfc"
test -f "$BUILD/hey-selfc-pipeline-product"
test -f "$BUILD/hey_runtime.o"

# 5. `--dry-run` reports without removing.
: > "$BUILD/hey-selfc-pipeline-llvm-0.0.0a-0f0f0f0f0f0f0f0f"
run_cache gc --all --dry-run > "$OUT/dry.out" 2>&1
grep -F "would_remove=$BUILD/hey-selfc-pipeline-llvm-0.0.0a-0f0f0f0f0f0f0f0f" "$OUT/dry.out" >/dev/null
test -f "$BUILD/hey-selfc-pipeline-llvm-0.0.0a-0f0f0f0f0f0f0f0f"

echo 'hey_cache_compiler_build_dir_ok=true'
