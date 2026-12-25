#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
TMP="$(mktemp -d)"
cleanup() { rm -rf "$TMP"; }
trap cleanup EXIT HUP INT TERM
PKG="$TMP/alias_demo"
APP="$TMP/app"
mkdir -p "$PKG/src" "$APP"
cat > "$PKG/hey-package.json" <<'JSON'
{
  "manifest_version": 1,
  "name": "alias_demo",
  "version": "1.0.0",
  "description": "Package module alias regression",
  "modules": {"main": "src/main.hey"},
  "files": ["src/main.hey"],
  "dependencies": {}
}
JSON
cat > "$PKG/src/main.hey" <<'HEY'
module AliasDemo
  exposes value
  fn value()
    return 'manifest alias works'
  end
end
HEY

"$ROOT/bin/heyon" package pack "$PKG" --out "$TMP/dist" >/dev/null
cd "$APP"
"$ROOT/bin/heyon" package install \
  --release "$TMP/dist/alias_demo-1.0.0.release.json" \
  --archive "$TMP/dist/alias_demo-1.0.0.zip" \
  --root .hey/packages \
  --lock hey.lock.json >/dev/null

cat > app.hey <<'HEY'
import 'pkg:alias_demo@1.0.0/main'
program
  says AliasDemo.value()
end
HEY
output="$("$ROOT/bin/heyon" app.hey)"
test "$output" = 'manifest alias works'

cat > direct.hey <<'HEY'
import 'pkg:alias_demo@1.0.0/src/main'
program
  says AliasDemo.value()
end
HEY
direct="$("$ROOT/bin/heyon" direct.hey)"
test "$direct" = 'manifest alias works'

printf '\n# tampered\n' >> .hey/packages/alias_demo/1.0.0/src/main.hey
if "$ROOT/bin/heyon" app.hey >/dev/null 2>tamper.err; then
  echo 'tampered aliased module unexpectedly executed' >&2
  exit 1
fi
grep 'package module checksum mismatch' tamper.err >/dev/null

printf '%s\n' 'package manifest alias regression ok alias=main path=src/main.hey checksum=true lock=true'
