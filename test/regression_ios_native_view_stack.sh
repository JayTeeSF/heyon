#!/bin/sh
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
cd "$ROOT"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT HUP INT TERM
./bin/jayotee mobile ios native-app --source examples/mobile/native_ios_app.jyt --out "$tmp/app" --plan-only > "$tmp/out"
grep -F 'JytNativeScreenController' "$tmp/app/src/main.m" >/dev/null
grep -F 'UINavigationController' "$tmp/app/src/main.m" >/dev/null
grep -F 'UITableViewController' "$tmp/app/src/main.m" >/dev/null
grep -F 'UITextField' "$tmp/app/src/main.m" >/dev/null
grep -F 'secureTextEntry' "$tmp/app/src/main.m" >/dev/null
grep -F 'pushViewController' "$tmp/app/src/main.m" >/dev/null
grep -F 'JytActionCode(' "$tmp/app/src/main.m" >/dev/null
grep -F '"native_view_manifest":true' "$tmp/app/receipt.json" >/dev/null
grep -F '"native_secure_field":true' "$tmp/app/receipt.json" >/dev/null
printf 'iOS native view stack regression ok navigation=true list=true form=true secure_field=true native_callback=true\n'
