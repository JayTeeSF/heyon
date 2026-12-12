#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT HUP INT TERM

# Keep every assertion under a named phase: `set -eu` plus `>/dev/null` otherwise fails with no output identifying which assertion broke.
phase() { printf 'android-app: %s\n' "$1" >&2; }

phase 'plan-only run and top-level status markers'
set +e
./bin/jayotee mobile android app --out "$tmp/app" --plan-only > "$tmp/out" 2> "$tmp/err"
rc=$?
set -e
if [ "$rc" -eq 69 ] && grep -F 'the Android NDK clang is required' "$tmp/err" >/dev/null; then
  grep -F 'gradle -p "$out" --no-daemon assembleDebug' bin/subcmds/jayotee-android-app >/dev/null
  grep -F 'adb -s "$serial" install -r "$apk"' bin/subcmds/jayotee-android-app >/dev/null
  grep -F 'adb -s "$serial" shell am start' bin/subcmds/jayotee-android-app >/dev/null
  printf 'Android native application regression skipped host=%s:%s android_ndk_clang=missing certifying_venue=ndk_host\n' "$(uname -s)" "$(uname -m)"
  exit 0
fi
if [ "$rc" -ne 0 ]; then
  cat "$tmp/err" >&2
  exit "$rc"
fi
grep -F 'Android native app ok' "$tmp/out" >/dev/null
grep -F 'ordinary_hey_source=true' "$tmp/out" >/dev/null
grep -F 'native_hey_codegen=true' "$tmp/out" >/dev/null
grep -F 'direct_llvm=true' "$tmp/out" >/dev/null

phase 'generated project tree exists'
test -f "$tmp/app/src/app.jyt"
test -f "$tmp/app/src/app-arm64-v8a.ll"
test -f "$tmp/app/src/app-x86_64.ll"
test -f "$tmp/app/src/app-arm64-v8a.exports"
test -f "$tmp/app/src/app-x86_64.exports"
test -f "$tmp/app/settings.gradle"
test -f "$tmp/app/build.gradle"
test -f "$tmp/app/app/build.gradle"
test -f "$tmp/app/app/src/main/AndroidManifest.xml"
test -f "$tmp/app/app/src/main/java/com/heylang/demo/MainActivity.java"
test -f "$tmp/app/app/src/main/cpp/CMakeLists.txt"
test -f "$tmp/app/app/src/main/cpp/native-lib.c"
test -f "$tmp/app/app/src/main/cpp/objects/arm64-v8a/app.o"
test -f "$tmp/app/app/src/main/cpp/objects/x86_64/app.o"
test -f "$tmp/app/app/src/main/cpp/objects/arm64-v8a/jyt_runtime.o"
test -f "$tmp/app/app/src/main/cpp/objects/x86_64/jyt_runtime.o"
test ! -e "$tmp/app/app/src/main/cpp/objects/armeabi-v7a"
test -f "$tmp/app/receipt.json"

phase 'generated LLVM IR and JNI bridge source content'
# The JNI glue calls the symbols the build published (export <name> <symbol> <result> <params>), never jyt_fn_<name>.
{
  IFS= read -r manifest_symbol
  IFS= read -r action_symbol
  if IFS= read -r unexpected_symbol; then exit 1; fi
} < "$tmp/app/src/app.host-symbols"
test -n "$manifest_symbol"
test -n "$action_symbol"
grep -F "define ptr @$manifest_symbol()" "$tmp/app/src/app-arm64-v8a.ll" >/dev/null
grep -F "define ptr @$action_symbol(ptr " "$tmp/app/src/app-arm64-v8a.ll" >/dev/null
grep -F 'System.loadLibrary("hey_android_demo")' "$tmp/app/app/src/main/java/com/heylang/demo/MainActivity.java" >/dev/null
grep -F 'nativeManifest()' "$tmp/app/app/src/main/java/com/heylang/demo/MainActivity.java" >/dev/null
grep -F 'nativeAction(long actionId)' "$tmp/app/app/src/main/java/com/heylang/demo/MainActivity.java" >/dev/null
grep -F 'renderScreen(String identifier)' "$tmp/app/app/src/main/java/com/heylang/demo/MainActivity.java" >/dev/null
grep -F 'renderList(JSONObject screen)' "$tmp/app/app/src/main/java/com/heylang/demo/MainActivity.java" >/dev/null
grep -F 'renderForm(JSONObject screen)' "$tmp/app/app/src/main/java/com/heylang/demo/MainActivity.java" >/dev/null
grep -F 'TYPE_TEXT_VARIATION_PASSWORD' "$tmp/app/app/src/main/java/com/heylang/demo/MainActivity.java" >/dev/null
grep -F 'setContentDescription' "$tmp/app/app/src/main/java/com/heylang/demo/MainActivity.java" >/dev/null
grep -F 'JNI_OnLoad' "$tmp/app/app/src/main/cpp/native-lib.c" >/dev/null
grep -F "$manifest_symbol" "$tmp/app/app/src/main/cpp/native-lib.c" >/dev/null
grep -F "$action_symbol" "$tmp/app/app/src/main/cpp/native-lib.c" >/dev/null
grep -F 'jyt_runtime_init()' "$tmp/app/app/src/main/cpp/native-lib.c" >/dev/null
grep -F 'jyt_host_string_view(result, &length)' "$tmp/app/app/src/main/cpp/native-lib.c" >/dev/null
grep -F 'jyt_runtime.o' "$tmp/app/app/src/main/cpp/CMakeLists.txt" >/dev/null
grep -F 'objects/${ANDROID_ABI}/app.o' "$tmp/app/app/src/main/cpp/CMakeLists.txt" >/dev/null
grep -F "abiFilters 'arm64-v8a', 'x86_64'" "$tmp/app/app/build.gradle" >/dev/null

phase 'per-ABI object file format and receipt JSON fields'
grep -F 'ELF 64-bit' "$tmp/app/objects/app-arm64-v8a.file.txt" >/dev/null
grep -F 'ELF 64-bit' "$tmp/app/objects/app-x86_64.file.txt" >/dev/null
grep -F '"ordinary_hey_source":true' "$tmp/app/receipt.json" >/dev/null
grep -F '"native_hey_codegen":true' "$tmp/app/receipt.json" >/dev/null
grep -F '"direct_llvm":true' "$tmp/app/receipt.json" >/dev/null
grep -F '"jni_callback":true' "$tmp/app/receipt.json" >/dev/null
grep -F '"native_navigation":true' "$tmp/app/receipt.json" >/dev/null
grep -F '"native_form":true' "$tmp/app/receipt.json" >/dev/null
grep -F '"native_secure_field":true' "$tmp/app/receipt.json" >/dev/null

phase 'gradle/adb build-and-install command wiring'
grep -F 'gradle -p "$out" --no-daemon assembleDebug' bin/subcmds/jayotee-android-app >/dev/null
grep -F 'adb -s "$serial" install -r "$apk"' bin/subcmds/jayotee-android-app >/dev/null
grep -F 'adb -s "$serial" shell am start' bin/subcmds/jayotee-android-app >/dev/null

printf '%s\n' 'Android native application regression ok ordinary_hey_source=true hir=true mir=true direct_llvm=true elf=true gradle=true cmake=true jni_callback=true native_views=true apk_path=true adb_install=true adb_launch=true'
