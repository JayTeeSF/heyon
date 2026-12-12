#!/usr/bin/env bash
set -euo pipefail

ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
HEY="$ROOT/bin/jayotee"
FAST="$ROOT/build/jayotee"
FULL="$ROOT/build/jyt-full"

[ -x "$FAST" ] || { echo "missing native dispatcher: $FAST" >&2; exit 1; }
[ -x "$FULL" ] || { echo "missing full Hey launcher: $FULL" >&2; exit 1; }

WORK="$(mktemp -d "${TMPDIR:-/tmp}/hey-native-cache-dispatch.XXXXXX")"
trap 'rm -rf "$WORK"' EXIT INT TERM

cat > "$WORK/value.jyt" <<'HEY'
module NativeDispatchValue
  fn current()
    return 'one'
  end
end
HEY

cat > "$WORK/app.jyt" <<'HEY'
#!/usr/bin/env hey
import './value.jyt'
program
  says NativeDispatchValue.current()
end
HEY
chmod 0755 "$WORK/app.jyt"

CACHE="$WORK/cache"
FOREIGN_ROOT="$WORK/foreign-root"
mkdir -p "$FOREIGN_ROOT"
# JYT_ROOT is pointed at a foreign checkout on purpose: the native binary must still pick its adjacent command tree.
export JYT_ROOT="$FOREIGN_ROOT"
export JYT_STDLIB_PATH="$FOREIGN_ROOT/stdlib"
export JYT_COMPILER_BUILD_DIR="$FOREIGN_ROOT/build"
export JYT_CACHE_HOME="$CACHE"
export JYT_PARSER_CACHE_DIR="$CACHE/parser"
export JYT_RUN_CACHE_DIR="$CACHE/run"
export JYT_SOURCE_INDEX_CACHE_DIR="$CACHE/source-index"
export JYT_RUNTIME_OBJECT_CACHE_DIR="$CACHE/runtime-objects"
export JYT_COMPILER_BUILD_DIR="$ROOT/build"

JYT_RUN_TRACE=1 "$HEY" "$WORK/app.jyt" >"$WORK/cold.out" 2>"$WORK/cold.err"
grep -F -x 'one' "$WORK/cold.out" >/dev/null
grep -F 'hey-run: cache=miss key=' "$WORK/cold.err" >/dev/null
grep -F 'hey-run: cache=published backend=llvm' "$WORK/cold.err" >/dev/null

cat > "$WORK/plain.jyt" <<'HEY'
program
  says 'plain-source-ok'
end
HEY
(
  cd "$WORK"
  JYT_CACHE_HOME="$WORK/plain-cache" "$FAST" "$WORK/plain.jyt" >"$WORK/plain.out" 2>"$WORK/plain.err"
)
grep -F -x 'plain-source-ok' "$WORK/plain.out" >/dev/null

cat > "$WORK/forbidden-full" <<EOF_FALLBACK
#!/usr/bin/env sh
printf '%s\n' invoked > '$WORK/full-invoked'
exit 73
EOF_FALLBACK
chmod 0755 "$WORK/forbidden-full"

# JYT_RUN_FULL is compiled into the fast launcher only under JYT_RUNTIME_TEST_HOOKS=1
# (excluded from shipping bin/jayotee). Compile a disposable hook-enabled fast launcher
# alongside the checkout binary to verify warm skip and dependency-miss fallback.
VERSION="$("$ROOT/bin/subcmds/jayotee-version" current)"
HOOKS_BIN="$WORK/hey-hooks"
"${CC:-cc}" -O2 -std=c11 -pthread -DHEY_RUNTIME_TEST_HOOKS=1 "-DHEY_VERSION=\"$VERSION\"" \
  -I"$ROOT/runtime" "$ROOT/runtime/jyt_run_fast.c" "$ROOT/runtime/jyt_cli_driver.c" -o "$HOOKS_BIN"

JYT_ROOT="$ROOT" JYT_STDLIB_PATH="$ROOT/stdlib" JYT_RUN_TRACE=1 JYT_RUN_FULL="$WORK/forbidden-full" \
  "$HOOKS_BIN" "$WORK/app.jyt" >"$WORK/warm.out" 2>"$WORK/warm.err"
grep -F -x 'one' "$WORK/warm.out" >/dev/null
grep -F 'hey-run: index=hit key=' "$WORK/warm.err" >/dev/null
grep -F 'hey-run: cache=hit backend=llvm key=' "$WORK/warm.err" >/dev/null
[ ! -e "$WORK/full-invoked" ] || { echo 'warm cache hit booted the full Hey launcher' >&2; exit 1; }

cat >> "$WORK/value.jyt" <<'HEY'
# dependency metadata changes must invalidate the native fast path
HEY
set +e
JYT_ROOT="$ROOT" JYT_STDLIB_PATH="$ROOT/stdlib" JYT_RUN_TRACE=1 JYT_RUN_FULL="$WORK/forbidden-full" \
  "$HOOKS_BIN" "$WORK/app.jyt" >"$WORK/changed.out" 2>"$WORK/changed.err"
changed_status=$?
set -e
[ "$changed_status" -eq 73 ] || {
  echo "changed dependency did not fall back to the full launcher (status=$changed_status)" >&2
  cat "$WORK/changed.err" >&2
  exit 1
}
[ -f "$WORK/full-invoked" ] || { echo 'dependency invalidation did not invoke the full launcher' >&2; exit 1; }

fast_bytes=$(wc -c < "$FAST" | tr -d ' ')
full_bytes=$(wc -c < "$FULL" | tr -d ' ')
[ "$fast_bytes" -lt "$full_bytes" ] || {
  echo "native dispatcher is not smaller than full launcher: fast=$fast_bytes full=$full_bytes" >&2
  exit 1
}

printf '%s\n' "native Hey cache dispatch regression ok warm_exec_direct=true full_launcher_skipped=true dependency_invalidates=true adjacent_root=true plain_source=true root_export=true fast_bytes=$fast_bytes full_bytes=$full_bytes"
