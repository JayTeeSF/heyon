#!/bin/sh
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT HUP INT TERM
mkdir -p "$tmp/package"
cat > "$tmp/package/hey-package.json" <<'JSON'
{"manifest_version":1,"name":"cwd_probe","version":"0.1.0","modules":{"main":"main.hey"},"files":["hey-package.json","main.hey"],"dependencies":{}}
JSON
cat > "$tmp/package/main.hey" <<'HEY'
module CwdProbe
  fn value()
    return 42
  end
end
HEY
(
  cd "$tmp"
  env -u HEY_ROOT -u HEY_STDLIB_PATH -u HEY_STDLIB_HEYC "$ROOT/bin/heyon" package verify "$tmp/package" > "$tmp/verify.out"
)
grep -F 'verified cwd_probe@0.1.0' "$tmp/verify.out" >/dev/null
printf 'package launcher unrelated cwd ok root=%s stdlib=resolved\n' "$ROOT"
