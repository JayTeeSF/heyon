#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"

# Keep this trap: every assertion below is redirected to /dev/null under `set -e`, so without it a failure exits non-zero with ZERO output.
trap 'status=$?; if [ "$status" -ne 0 ]; then printf "regression_bootstrap_retirement: FAILED at line %s (exit %s)\n" "$LINENO" "$status" >&2; fi' EXIT

if [ -f "$ROOT/bootstrap/hey0.rb" ] || [ -f "$ROOT/archive/bootstrap/hey0.rb" ]; then
  echo "Ruby bootstrap files should not exist in the current source tree" >&2
  exit 1
fi

if grep -R "boot-ruby\|archive/bootstrap/hey0.rb\|bootstrap/hey0.rb" "$ROOT/bin" "$ROOT/docs" "$ROOT/README.md" >/dev/null 2>&1; then
  echo "current docs/bin must not advertise Ruby bootstrap escape hatches" >&2
  exit 1
fi

TMP="$ROOT/build/no-ruby-v63"
rm -rf "$TMP"
mkdir -p "$TMP"
cat > "$TMP/ruby" <<'RUBY'
#!/usr/bin/env sh
echo "ruby must not be required for normal current workflows" >&2
exit 99
RUBY
chmod +x "$TMP/ruby"

# Match a version SHAPE, never a pinned version: the subject is Ruby-independence, and a literal version makes this unsatisfiable within a few releases.
hey_version_out="$(PATH="$TMP:$PATH" "$ROOT/bin/jayotee" --version)"
case "$hey_version_out" in
  *[0-9].[0-9]*.[0-9]*) : ;;
  *) printf 'bootstrap retirement: bin/jayotee --version printed no version-shaped string (got: %s)\n' "$hey_version_out" >&2; exit 1 ;;
esac
PATH="$TMP:$PATH" "$ROOT/bin/jayotee" test "$ROOT/specs/language/001_hello.jyt" >/dev/null
PATH="$TMP:$PATH" "$ROOT/bin/jayotee" "$ROOT/tools/check_markdown_links.jyt" | grep 'docs ok' >/dev/null
