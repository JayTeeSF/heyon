#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT HUP INT TERM

test -f tools/android/jyt_native_ui_runtime.java
test -f tools/android/jyt_native_bridge.c
grep -F '"screens"' examples/mobile/native_android_app.jyt >/dev/null
grep -F '"kind":"secure"' examples/mobile/native_android_app.jyt >/dev/null

set +e
./bin/jayotee mobile android app --out "$tmp/app" --plan-only > "$tmp/out" 2> "$tmp/err"
rc=$?
set -e
if [ "$rc" -eq 69 ] && grep -F 'the Android NDK clang is required' "$tmp/err" >/dev/null; then
  for marker in \
    'ArrayDeque' \
    'renderScreen(String identifier)' \
    'renderList(JSONObject screen)' \
    'renderForm(JSONObject screen)' \
    'navigation.push(destination)' \
    'TYPE_TEXT_VARIATION_PASSWORD' \
    'setContentDescription' \
    'nativeAction(actionId)'
  do
    grep -F "$marker" tools/android/jyt_native_ui_runtime.java >/dev/null
  done
  printf 'Android native view stack regression skipped host=%s:%s structural_half=passed android_ndk_clang=missing certifying_venue=ndk_host\n' "$(uname -s)" "$(uname -m)"
  exit 0
fi
if [ "$rc" -ne 0 ]; then
  cat "$tmp/err" >&2
  exit "$rc"
fi
java="$tmp/app/app/src/main/java/com/heylang/demo/MainActivity.java"
receipt="$tmp/app/receipt.json"

for marker in \
  'ArrayDeque' \
  'renderScreen(String identifier)' \
  'renderList(JSONObject screen)' \
  'renderForm(JSONObject screen)' \
  'navigation.push(destination)' \
  'TYPE_TEXT_VARIATION_PASSWORD' \
  'setContentDescription' \
  'nativeAction(actionId)'
do
  grep -F "$marker" "$java" >/dev/null
done

for marker in \
  '"native_navigation":true' \
  '"native_list":true' \
  '"native_form":true' \
  '"native_secure_field":true' \
  '"native_accessibility":true'
do
  grep -F "$marker" "$receipt" >/dev/null
done

grep -F '"screens"' "$tmp/app/src/app.jyt" >/dev/null
grep -F '"kind":"secure"' "$tmp/app/src/app.jyt" >/dev/null

test -f tools/android/jyt_native_ui_runtime.java
test -f tools/android/jyt_native_bridge.c

printf '%s\n' 'Android native view stack regression ok navigation=true list=true form=true secure_field=true accessibility=true callback=true package_shaped=true'
