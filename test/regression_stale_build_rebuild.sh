#!/usr/bin/env sh
# bin/jayotee must rebuild a stale REPL session host before using it (bin/jayotee replaces bin/heyc and bin/hirb here: stage 0 and hirb deleted). NEVER put a broken artefact in the real build/ tree -- a trap does not fire on SIGKILL, so Part A drives the rebuild by ageing an mtime and Part B's broken tool stays confined to a private scratch root.
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"

# An mtime far enough in the past that no source file can be older than it.
STALE_STAMP=200001010000

REF_DIR="$(mktemp -d "${TMPDIR:-/tmp}/stale-rebuild-ref.XXXXXX")"
SCRATCH=""
cleanup() {
  rm -rf "$REF_DIR"
  if [ -n "$SCRATCH" ]; then rm -rf "$SCRATCH"; fi
  return 0
}
# This trap only removes PRIVATE temp dirs; nothing in the real tree may depend on it.
trap cleanup EXIT INT TERM

fail() {
  printf 'regression_stale_build_rebuild: %s\n' "$1" >&2
  exit 1
}

# rc captured directly, never read through a pipe (standing rule 14).
run_ok() {
  label="$1"
  shift
  log="$REF_DIR/$label.log"
  "$@" > "$log" 2>&1
  rc=$?
  if [ "$rc" -ne 0 ]; then cat "$log" >&2; fail "$label exited $rc"; fi
}

expect_in_log() {
  label="$1"
  needle="$2"
  if ! grep -q "$needle" "$REF_DIR/$label.log"; then
    cat "$REF_DIR/$label.log" >&2
    fail "$label output did not contain: $needle"
  fi
}

# PART A: a stale artefact is rebuilt before use, and no broken artefact is created.

# A missing tool is a failure, never an implicit build.
for tool in build/jayotee build/jyt-repl; do
  [ -x "$tool" ] || fail "$tool is missing (run make $tool)"
done

VERSION="$(./bin/subcmds/jayotee-version current)"
[ -n "$VERSION" ] || fail "could not read the current version"

assert_rebuilt_from_stale() {
  bin_path="$1"
  label="$2"
  shift 2
  touch -t "$STALE_STAMP" "$bin_path"
  # The reference must be created AFTER the ageing, so only a real rebuild can make the binary newer than it.
  touch "$REF_DIR/$label.before"
  if [ "$bin_path" -nt "$REF_DIR/$label.before" ]; then fail "$label: ageing did not take"; fi
  run_ok "$label" "$@"
  if [ ! "$bin_path" -nt "$REF_DIR/$label.before" ]; then fail "$label: stale $bin_path was NOT rebuilt"; fi
}

assert_not_rebuilt_when_fresh() {
  bin_path="$1"
  label="$2"
  shift 2
  # Mirror the binary's own mtime rather than "now", so there is no clock race.
  touch -r "$bin_path" "$REF_DIR/$label.fresh"
  run_ok "$label" "$@"
  if [ "$bin_path" -nt "$REF_DIR/$label.fresh" ]; then
    fail "$label: an already-fresh $bin_path was REPLACED by the launcher"
  fi
}

run_ok interp_smoke ./bin/jayotee examples/hello.jyt
expect_in_log interp_smoke 'Hello, world'
run_ok interp_version ./bin/jayotee --version
expect_in_log interp_version "$VERSION"

assert_rebuilt_from_stale build/jyt-repl repl_stale sh -c 'printf "1 + 1\nquit\n" | ./bin/jayotee --quiet'
expect_in_log repl_stale '^2$'
run_ok repl_version ./bin/jayotee -i --version
expect_in_log repl_version "$VERSION"
assert_not_rebuilt_when_fresh build/jyt-repl repl_fresh sh -c 'printf "1 + 1\nquit\n" | ./bin/jayotee --quiet'
expect_in_log repl_fresh '^2$'

# PART B: hey_version_broken_tool() calls exit, so every probe below must run in a subshell.

. "$ROOT/bin/lib/jyt-version-lib"

SCRATCH="$(mktemp -d "${TMPDIR:-/tmp}/stale-rebuild-gate.XXXXXX")"
mkdir -p "$SCRATCH/build" "$SCRATCH/tools"
cp -R "$ROOT/stdlib" "$SCRATCH/stdlib"
cp "$ROOT/tools/jyt_version_cli.jyt" "$SCRATCH/tools/jyt_version_cli.jyt"

# B-control must run BEFORE the broken probe, so a red below cannot be blamed on the scratch tree.
# hey_version_current answers through build/jayotee (bin/lib/jyt-version-lib).
ln -s "$ROOT/build/jayotee" "$SCRATCH/build/jayotee"
if ! control_value="$( (hey_version_current "$SCRATCH") 2>"$REF_DIR/gate_control.err" )"; then
  cat "$REF_DIR/gate_control.err" >&2
  fail "gate control: a REAL compiler in the scratch root failed to answer"
fi
[ "$control_value" = "$VERSION" ] || fail "gate control: scratch root answered '$control_value', expected '$VERSION'"

# B-probe: replace it with a tool that cannot answer. Confined to $SCRATCH.
rm -f "$SCRATCH/build/jayotee"
cat > "$SCRATCH/build/jayotee" <<'BROKEN'
#!/usr/bin/env sh
printf 'scratch-root hey is deliberately unable to answer\n' >&2
exit 70
BROKEN
chmod +x "$SCRATCH/build/jayotee"

if (hey_version_current "$SCRATCH") >"$REF_DIR/gate_probe.log" 2>&1; then
  cat "$REF_DIR/gate_probe.log" >&2
  fail "integrity gate did NOT fire on a broken tool -- it answered anyway"
fi
if ! grep -q 'BROKEN TOOL' "$REF_DIR/gate_probe.log"; then
  cat "$REF_DIR/gate_probe.log" >&2
  fail "gate failed for the wrong reason (expected the BROKEN TOOL receipt)"
fi

printf 'stale build rebuild regression ok rebuild=fired fresh_artefact_not_replaced=true gate_on_broken_tool=fired gate_control=green\n'
