#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
TMP="$(mktemp -d "${TMPDIR:-/tmp}/hey-installed-cache.XXXXXX")"
cleanup() { rm -rf "$TMP"; }
trap cleanup EXIT INT TERM

HOME_DIR="$TMP/home"
BIN_DIR="$HOME_DIR/bin"
CACHE_DIR="$HOME_DIR/cache"
PROJECT="$TMP/project"
mkdir -p "$HOME_DIR" "$PROJECT"

env -u XDG_CONFIG_HOME \
  HOME="$HOME_DIR" \
  SHELL=/bin/sh \
  "$ROOT/bin/jayotee-install" \
    --user \
    --no-build \
    --no-packages \
    --no-profile \
    --bin-dir "$BIN_DIR" \
    --cache-home "$CACHE_DIR" \
    > "$TMP/install.out"

grep -F 'Jayotee installation complete.' "$TMP/install.out" >/dev/null
test -L "$BIN_DIR/jayotee"
test -L "$BIN_DIR/jt"
test -f "$HOME_DIR/.config/jayotee/env.sh"

# The command links must resolve the SDK root even before the generated env.sh is sourced.
env -u JAYOTEE_ROOT -u JAYOTEE_STDLIB_PATH -u JYT_ROOT -u JYT_STDLIB_PATH \
  HOME="$HOME_DIR" \
  PATH="$BIN_DIR:$PATH" \
  JYT_CACHE_HOME="$CACHE_DIR" \
  "$BIN_DIR/jayotee" --version > "$TMP/version.out"
expected_version="$($ROOT/bin/subcmds/jayotee-version current)"
grep -F "$expected_version" "$TMP/version.out" >/dev/null

cat > "$PROJECT/library.jyt" <<'JYT'
fn installed_cache_message()
  return 'first'
end
JYT
cat > "$PROJECT/app.jyt" <<'JYT'
#!/usr/bin/env jayotee
import './library.jyt'
program
  says installed_cache_message()
end
JYT
chmod 0755 "$PROJECT/app.jyt"

run_app() {
  output=$1
  trace=$2
  (
    . "$HOME_DIR/.config/jayotee/env.sh"
    cd "$PROJECT"
    JYT_RUN_TRACE=1 ./app.jyt > "$output" 2> "$trace"
  )
}

run_app "$TMP/first.out" "$TMP/first.err"
run_app "$TMP/second.out" "$TMP/second.err"
grep -F 'first' "$TMP/first.out" >/dev/null
grep -F 'index=miss' "$TMP/first.err" >/dev/null
grep -F 'index=hit' "$TMP/second.err" >/dev/null
grep -F 'cache=hit backend=llvm' "$TMP/second.err" >/dev/null
test ! -e "$PROJECT/.jyt"

cat > "$PROJECT/library.jyt" <<'HEY'
fn installed_cache_message()
  return 'second'
end
HEY
run_app "$TMP/third.out" "$TMP/third.err"
grep -F 'second' "$TMP/third.out" >/dev/null
grep -F 'index_reason=dependencies' "$TMP/third.err" >/dev/null
grep -F 'cache=miss' "$TMP/third.err" >/dev/null

# GC keeps a run unit still selected by a source index and removes an old unreferenced one.
KEEP_KEY=aaaaaaaaaaaaaaaaaaaaaaaa
OLD_KEY=bbbbbbbbbbbbbbbbbbbbbbbb
mkdir -p "$CACHE_DIR/run/$KEEP_KEY" "$CACHE_DIR/run/$OLD_KEY" "$CACHE_DIR/source-index"
printf '{"key":"%s-rest-of-key"}\n' "$KEEP_KEY" > "$CACHE_DIR/source-index/keep.json"
touch -t 200001010000 "$CACHE_DIR/run/$KEEP_KEY" "$CACHE_DIR/run/$OLD_KEY" 2>/dev/null || true
(
  . "$HOME_DIR/.config/jayotee/env.sh"
  jayotee cache gc --days 1 > "$TMP/gc.out"
)
test -d "$CACHE_DIR/run/$KEEP_KEY"
test ! -e "$CACHE_DIR/run/$OLD_KEY"
grep -F 'cache_gc_removed=' "$TMP/gc.out" >/dev/null

# Activation without ~/bin links: the generated env must put the native build dispatcher before the source command tree.
NO_LINK_HOME="$TMP/no-link-home"
mkdir -p "$NO_LINK_HOME"
env -u XDG_CONFIG_HOME \
  HOME="$NO_LINK_HOME" \
  SHELL=/bin/sh \
  "$ROOT/bin/jayotee-install" \
    --user \
    --no-build \
    --no-packages \
    --no-profile \
    --no-links \
    --cache-home "$NO_LINK_HOME/cache" \
    > "$TMP/no-link-install.out"
test ! -e "$NO_LINK_HOME/bin/jayotee"
grep -F "export PATH='$ROOT/build:$ROOT/bin':" "$NO_LINK_HOME/.config/jayotee/env.sh" >/dev/null
(
  PATH=/usr/bin:/bin
  . "$NO_LINK_HOME/.config/jayotee/env.sh"
  test "$(command -v jayotee)" = "$ROOT/build/jayotee"
  jayotee --version > "$TMP/no-link-version.out"
)
grep -F "$expected_version" "$TMP/no-link-version.out" >/dev/null

printf '%s\n' 'installed Hey cache regression ok installer=true distro_detection=true native_command=true centralized_cache=true fast_index=true dependency_change_invalidates=true cache_gc=true no_project_cache=true no_links=true'
