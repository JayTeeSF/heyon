#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
WORK=build/package-verified-install
rm -rf "$WORK"
mkdir -p "$WORK/source"
cat > "$WORK/source/hey-package.json" <<'JSON'
{"manifest_version":1,"name":"verified_demo","version":"1.0.0","modules":{"main":"main.hey"},"files":["main.hey"],"dependencies":{}}
JSON
cat > "$WORK/source/main.hey" <<'HEY'
fn verified_answer()
  return 42
end
HEY
./bin/heyon package pack "$WORK/source" --out "$WORK/release" >/dev/null
./bin/heyon package install --release "$WORK/release/verified_demo-1.0.0.release.json" --root "$WORK/packages" --lock "$WORK/hey.lock.json" >/dev/null
./bin/heyon package verify-install "$WORK/packages/verified_demo/1.0.0" >/dev/null
cat > "$WORK/app.hey" <<'HEY'
import 'pkg:verified_demo@1.0.0/main'
program
  says verified_answer()
end
HEY
HEY_PACKAGE_PATH="$WORK/packages" HEY_LOCKFILE="$WORK/hey.lock.json" ./bin/heyon "$WORK/app.hey" | grep -x 42 >/dev/null
printf '\n# tampered\n' >> "$WORK/packages/verified_demo/1.0.0/main.hey"
if HEY_PACKAGE_PATH="$WORK/packages" HEY_LOCKFILE="$WORK/hey.lock.json" ./bin/heyon "$WORK/app.hey" >"$WORK/tamper.out" 2>"$WORK/tamper.err"; then
  echo 'tampered package import unexpectedly succeeded' >&2
  exit 1
fi
grep 'checksum mismatch' "$WORK/tamper.err" >/dev/null
printf 'verified package install regression ok\n'
