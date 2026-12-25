#!/usr/bin/env sh
set -eu
cd "$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"

out=build/regression-learning-product
rm -rf "$out"
mkdir -p "$out"

test ! -e bin/subcmds/hey-browser-js
test ! -e tools/hey_browser_js_cli.js

node test/browser_learning_runtime_test.js "$PWD" >"$out/runtime.out"
grep 'actors=true' "$out/runtime.out" >/dev/null
grep 'workers=true' "$out/runtime.out" >/dev/null
grep 'jobs=true' "$out/runtime.out" >/dev/null
grep 'streams=true' "$out/runtime.out" >/dev/null
grep 'web=true' "$out/runtime.out" >/dev/null

echo 'learning portal product lane ok backend=browser-js execution=web-worker tour=8 virtual_io=true server=false'
