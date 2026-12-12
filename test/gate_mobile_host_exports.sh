#!/usr/bin/env bash
# A mobile host calls Hey through the resolver-published export facts (ledger L-CLI-24), never through a symbol it
# builds from a function's name. The iOS simulator build must publish <out>.exports beside the Hey-emitted LLVM IR,
# the UIKit glue must name exactly the symbols that file lists, and the app must link against them.
# Needs Xcode (the iOS simulator SDK); without it the gate says SKIP and passes.
set -euo pipefail
REPO_ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$REPO_ROOT"
if ! command -v xcrun >/dev/null 2>&1 || ! xcrun --sdk iphonesimulator --show-sdk-path >/dev/null 2>&1; then
  echo 'gate_mobile_host_exports: SKIP (no iOS simulator SDK on this host)'
  exit 0
fi
WORK="$(mktemp -d "${TMPDIR:-/tmp}/hey-mobile-exports.XXXXXX")"
trap 'rm -rf "$WORK"' EXIT
fail() { echo "FAIL gate_mobile_host_exports: $*" >&2; exit 1; }

./bin/jayotee mobile ios native-app --out "$WORK/ios" > "$WORK/out" 2> "$WORK/err" || fail "the iOS build failed: $(tail -c 600 "$WORK/err")"
exports="$WORK/ios/src/app.exports"
[ -f "$exports" ] || fail "the build published no export facts at src/app.exports"

# Query output is an ordered scalar transport after original-admission checks.
{
  IFS= read -r manifest || fail 'missing verified manifest symbol'
  IFS= read -r action || fail 'missing verified action symbol'
  if IFS= read -r unexpected_symbol; then fail 'unexpected host symbol'; fi
} < "$WORK/ios/src/app.host-symbols"

# The glue names the published symbols and never a name-derived one.
grep -F "$manifest" "$WORK/ios/src/main.m" >/dev/null || fail "the UIKit glue does not call $manifest"
grep -F "$action" "$WORK/ios/src/main.m" >/dev/null || fail "the UIKit glue does not call $action"
# A String crosses with its stored byte length (Maintainer requirement), never as a NUL-terminated C string.
grep -F 'jyt_host_string_view(result, &length)' "$WORK/ios/src/main.m" >/dev/null || fail 'the UIKit glue does not read the manifest through the counted String view'
if grep -E 'strlen|raw_string_cstr' "$WORK/ios/src/main.m" >/dev/null; then fail 'the UIKit glue measures a String with strlen'; fi

# The Hey object defines both symbols with external linkage, and the app links.
nm -g "$WORK/ios/objects/app-simulator.o" > "$WORK/nm"
grep -E " T _$manifest\$" "$WORK/nm" >/dev/null || fail "$manifest is not an external definition in the Hey object"
grep -E " T _$action\$" "$WORK/nm" >/dev/null || fail "$action is not an external definition in the Hey object"
file "$WORK/ios/JytNative.app/JytNative" | grep -F 'Mach-O 64-bit' >/dev/null || fail 'the UIKit app did not link'
# The executable imports the single runtime from its source dylib. Its own main
# stays distinct from the unused source main, which remains present in the dylib.
nm -g "$WORK/ios/JytNative.app/JytNative" > "$WORK/app.nm"
nm -g "$WORK/ios/JytNative.app/Frameworks/libHeySource.dylib" > "$WORK/source.nm"
grep -E ' U _hey_runtime_init$' "$WORK/app.nm" >/dev/null || fail 'app does not import its runtime'
if grep -E ' T _hey_runtime_init$' "$WORK/app.nm" >/dev/null; then fail 'app embeds a second runtime'; fi
grep -E ' T _hey_runtime_init$' "$WORK/source.nm" >/dev/null || fail 'source dylib does not own runtime'
grep -E ' T _main$' "$WORK/source.nm" >/dev/null || fail 'source main was removed'
otool -L "$WORK/ios/JytNative.app/JytNative" > "$WORK/app.links"
otool -L "$WORK/ios/JytNative.app/Frameworks/libHeySource.dylib" > "$WORK/source.links"
grep -F '@rpath/libHeySource.dylib' "$WORK/app.links" >/dev/null || fail 'app source relocation is missing'
grep -F '@rpath/libHeySource.dylib' "$WORK/source.links" >/dev/null || fail 'source install name changed'
otool -l "$WORK/ios/JytNative.app/JytNative" > "$WORK/app.load"
grep -F '@executable_path/Frameworks' "$WORK/app.load" >/dev/null || fail 'source framework rpath is missing'

echo "gate_mobile_host_exports ok manifest=$manifest action=$action"
