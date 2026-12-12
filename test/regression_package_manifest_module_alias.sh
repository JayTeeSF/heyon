#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
TMP="$(mktemp -d)"
cleanup() { rm -rf "$TMP"; }
trap cleanup EXIT HUP INT TERM
PKG="$TMP/alias_demo"
APP="$TMP/app"
mkdir -p "$PKG/src" "$APP"
cat > "$PKG/jyt-package.json" <<'JSON'
{
  "manifest_version": 1,
  "name": "alias_demo",
  "version": "1.0.0",
  "description": "Package module alias regression",
  "modules": {"main": "src/main.jyt"},
  "files": ["src/main.jyt"],
  "dependencies": {}
}
JSON
cat > "$PKG/src/main.jyt" <<'HEY'
module AliasDemo
  exposes value
  fn value()
    return 'manifest alias works'
  end
end
HEY

"$ROOT/bin/jayotee" package pack "$PKG" --out "$TMP/dist" >/dev/null
cd "$APP"
"$ROOT/bin/jayotee" package install \
  --release "$TMP/dist/alias_demo-1.0.0.release.json" \
  --archive "$TMP/dist/alias_demo-1.0.0.zip" \
  --root .jyt/packages \
  --lock jyt.lock.json >/dev/null

cat > app.jyt <<'HEY'
import 'pkg:alias_demo@1.0.0/main'
program
  says AliasDemo.value()
end
HEY
output="$("$ROOT/bin/jayotee" app.jyt)"
test "$output" = 'manifest alias works'

cat > direct.jyt <<'HEY'
import 'pkg:alias_demo@1.0.0/src/main'
program
  says AliasDemo.value()
end
HEY
direct="$("$ROOT/bin/jayotee" direct.jyt)"
test "$direct" = 'manifest alias works'

printf '\n# tampered\n' >> .jyt/packages/alias_demo/1.0.0/src/main.jyt
if "$ROOT/bin/jayotee" app.jyt >/dev/null 2>tamper.err; then
  echo 'tampered aliased module unexpectedly executed' >&2
  exit 1
fi
grep 'package module checksum mismatch' tamper.err >/dev/null

printf '%s\n' 'package manifest alias regression ok alias=main path=src/main.jyt checksum=true lock=true'
