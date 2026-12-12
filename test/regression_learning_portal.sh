#!/usr/bin/env sh
set -eu
cd "$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"

out="build/regression-learning-portal"
site="$out/site"
rm -rf "$out"
mkdir -p "$out"

./bin/jayotee learn verify >"$out/verify.out"
grep 'static learning portal verify ok examples=8 challenges=4 server_required=false api_required=false worker=true' "$out/verify.out" >/dev/null

./bin/jayotee doc-site --source . --out "$site" --kind all --theme water --jobs 3 >"$out/docs.out"
grep 'static learning portal: learn/index.html' "$out/docs.out" >/dev/null

test -f "$site/learn/index.html"
test -f "$site/learn/catalog.json"
test -f "$site/learn/assets/app.js"
test -f "$site/learn/assets/jyt-browser.js"
test -f "$site/learn/service-worker.js"
grep 'hey-static-learning-catalog-v1' "$site/learn/catalog.json" >/dev/null
grep 'assets/jyt-browser.js' "$site/learn/index.html" >/dev/null
grep "fetch('catalog.json')" "$site/learn/assets/app.js" >/dev/null
grep "workerUrl: 'assets/jyt-browser.js'" "$site/learn/assets/app.js" >/dev/null
! grep -R '/api/run' "$site/learn" >/dev/null
! grep -R 'learn serve' "$site/learn" >/dev/null
! grep -R '127.0.0.1:3073' "$site/learn" >/dev/null

node test/browser_learning_runtime_test.js "$PWD" >"$out/runtime.out"
grep 'browser learning runtime ok examples=8' "$out/runtime.out" >/dev/null

# The docs catalog must not descend into dot-directories (.git, .worktrees, caches), or stale worktree pages flood the whole-repo catalog and the quadratic append spins for hours.
hid="$out/hidden-scan"
mkdir -p "$hid/src/.worktrees/wtmp"
printf '# visible\n' > "$hid/src/visible.md"
printf '# hidden\n' > "$hid/src/.worktrees/wtmp/hidden.md"
./bin/jayotee doc-site --source "$hid/src" --out "$hid/site" --kind all --theme water --jobs 1 >"$hid/docs.out"
test -f "$hid/site/visible.html"
! find "$hid/site" -name '*hidden*' | grep -q .
! find "$hid/site" -name '*worktrees*' | grep -q .

echo 'learning portal regression ok static=true docs_integrated=true browser_js=true web_worker=true server=false api=false share_autorun=false'
