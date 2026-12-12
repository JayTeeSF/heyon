#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
TMP="$(mktemp -d)"
cleanup() { rm -rf "$TMP"; }
trap cleanup EXIT HUP INT TERM
PACKAGE="$TMP/sample_tools"
PACKAGER="$TMP/hey_packager"

cd "$ROOT"
./bin/jayotee package init sample_tools \
  --path "$PACKAGE" \
  --description "Sample reusable tools" \
  --packager-version 0.1.0 >/dev/null

for path in \
  VERSION jyt-package.json README.md PROMPT.md in-progress.md todos.md done.md \
  src/main.jyt specs/main_spec.jyt \
  bin/check bin/package-zip bin/publish bin/release bin/source-zip \
  docs/README.md docs/DESIGN.md docs/GETTING_STARTED.md docs/ROADMAP.md \
  docs/TESTING.md docs/examples/basic.jyt
do
  test -f "$PACKAGE/$path"
done

for path in bin/check bin/package-zip bin/publish bin/release bin/source-zip; do
  test -x "$PACKAGE/$path"
done

JAYOTEE_ROOT="$ROOT" "$PACKAGE/bin/check" >/dev/null
JAYOTEE_ROOT="$ROOT" "$ROOT/bin/jayotee-packager" check "$PACKAGE" >/dev/null

grep 'jayotee-packager' "$PACKAGE/README.md" >/dev/null
grep 'hosting policy are owned by jayotee-packager' "$PACKAGE/README.md" >/dev/null
grep 'docs/TESTING.md' "$PACKAGE/jyt-package.json" >/dev/null
grep 'src/main.jyt' "$PACKAGE/jyt-package.json" >/dev/null
grep 'module SampleTools' "$PACKAGE/src/main.jyt" >/dev/null

a=0
if ./bin/jayotee package init sample_tools --path "$PACKAGE" >/dev/null 2>&1; then
  echo 'package init unexpectedly replaced an existing project' >&2
  exit 1
fi

mkdir -p "$PACKAGER/bin"
cat > "$PACKAGER/bin/jayotee-packager" <<'PACKAGER'
#!/usr/bin/env sh
printf '%s\n' "$*"
PACKAGER
chmod +x "$PACKAGER/bin/jayotee-packager"

release="$(JAYOTEE_ROOT="$PACKAGER" "$PACKAGE/bin/package-zip" --out "$TMP/dist")"
publish="$(JAYOTEE_ROOT="$PACKAGER" "$PACKAGE/bin/publish" --no-commit)"
source_zip="$(JAYOTEE_ROOT="$PACKAGER" "$PACKAGE/bin/source-zip" --source-out "$TMP/source.zip")"

echo "$release" | grep "release $PACKAGE --out $TMP/dist" >/dev/null
echo "$publish" | grep "publish $PACKAGE --no-commit" >/dev/null
echo "$source_zip" | grep "source-zip $PACKAGE --source-out $TMP/source.zip" >/dev/null

printf '%s\n' 'package init scaffold regression ok docs=true controls=true packager_boundary=true immutable=true'
