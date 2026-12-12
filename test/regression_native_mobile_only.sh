#!/bin/sh
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
cd "$ROOT"

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT HUP INT TERM

react_slug='react'"-"'native'
react_id='react'"_"'native'
sim_slug='ios'"-"'simulator-app'
bridge_slug='ios'"_"'hey_source_bridge'

legacy_paths="
bin/subcmds/hey-$sim_slug
tools/hey_mobile_${react_id}_demo.jyt
examples/mobile/${react_id}_demo.jyt
docs/developers/mobile-${react_slug}-demo.md
docs/developers/$sim_slug.md
test/regression_mobile_${react_id}_demo.sh
test/regression_${sim_slug}.sh
test/regression_${bridge_slug}.sh
specs/language/1072_mobile_${react_id}_demo.jyt
specs/compiler/1039_mobile_${react_id}_demo_contract.jyt
specs/language/1077_${sim_slug}.jyt
specs/compiler/1044_${sim_slug}_contract.jyt
specs/language/1078_${bridge_slug}.jyt
specs/compiler/1045_${bridge_slug}_contract.jyt
"
printf '%s\n' "$legacy_paths" | while IFS= read -r path; do
  [ -z "$path" ] && continue
  if [ -e "$path" ]; then
    echo "legacy mobile artifact remains: $path" >&2
    exit 1
  fi
done

if ./bin/jayotee mobile "$react_slug-demo" >"$tmp/legacy-mobile.out" 2>"$tmp/legacy-mobile.err"; then
  echo 'retired non-native mobile command still succeeds' >&2
  exit 1
fi
if ./bin/jayotee mobile ios "${sim_slug#ios-}" >"$tmp/legacy-ios.out" 2>"$tmp/legacy-ios.err"; then
  echo 'obsolete iOS bridge command still succeeds' >&2
  exit 1
fi

grep -F 'unknown Hey mobile command' "$tmp/legacy-mobile.err" >/dev/null
grep -F 'unknown Hey iOS command' "$tmp/legacy-ios.err" >/dev/null

# Build forbidden names from fragments so the maintained tree does not retain them.
term_react='React'" "'Native'
term_react_slug="$react_slug"
term_react_id="$react_id"
term_jsc='JavaScript'"Core"
term_jsc_id='javascript'"core"
term_webview='WK'"WebView"
term_expo='Ex'"po"

for term in "$term_react" "$term_react_slug" "$term_react_id" "$term_jsc" "$term_jsc_id" "$term_webview"; do
  if grep -RIlF "$term" bin docs examples runtime specs stdlib test tools Makefile README.md 2>/dev/null | grep -v '^test/regression_native_mobile_only.sh$' >"$tmp/matches"; then
    echo "retired non-native mobile reference remains: $term" >&2
    cat "$tmp/matches" >&2
    exit 1
  fi
done

if grep -RIlE "(^|[^[:alnum:]_])${term_expo}([^[:alnum:]_]|$)" bin docs examples runtime specs stdlib test tools Makefile README.md 2>/dev/null | grep -v '^test/regression_native_mobile_only.sh$' >"$tmp/matches"; then
  echo "retired non-native mobile reference remains: $term_expo" >&2
  cat "$tmp/matches" >&2
  exit 1
fi

./bin/jayotee mobile ios --help >"$tmp/ios-help"
grep -F 'native-app' "$tmp/ios-help" >/dev/null
grep -F 'device-app' "$tmp/ios-help" >/dev/null
./bin/jayotee mobile android --help >"$tmp/android-help"
grep -F 'Android' "$tmp/android-help" >/dev/null

./bin/jayotee mobile ios native-app \
  --source examples/mobile/native_ios_app.jyt \
  --out "$tmp/native-ios" \
  --plan-only >"$tmp/native.out"
grep -F 'native_hey_codegen=true' "$tmp/native.out" >/dev/null
test -f "$tmp/native-ios/objects/app-simulator.o"

printf '%s\n' 'native mobile cleanup regression ok non_native_surface_absent=true native_ios=true native_android=true'
