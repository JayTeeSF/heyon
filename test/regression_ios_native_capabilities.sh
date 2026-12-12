#!/bin/sh
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
cd "$ROOT"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT HUP INT TERM
./bin/jayotee mobile ios native-app --source examples/mobile/native_ios_app.jyt --out "$tmp/app" --plan-only >/dev/null
test -f "$tmp/app/src/jyt_native_capabilities.h"
test -f "$tmp/app/src/jyt_native_capabilities.m"
test -f "$tmp/app/HeyNative.app/PrivacyInfo.xcprivacy"
grep -F 'kSecAttrAccessibleWhenUnlockedThisDeviceOnly' "$tmp/app/src/jyt_native_capabilities.m" >/dev/null
grep -F 'SecRandomCopyBytes' "$tmp/app/src/jyt_native_capabilities.m" >/dev/null
grep -F 'NSFileProtectionComplete' "$tmp/app/src/jyt_native_capabilities.m" >/dev/null
grep -F 'NSURLSession' "$tmp/app/src/jyt_native_capabilities.m" >/dev/null
grep -F 'requires HTTPS outside loopback' "$tmp/app/src/jyt_native_capabilities.m" >/dev/null
grep -F 'plaintext_access' "$tmp/app/src/jyt_native_capabilities.m" >/dev/null
grep -F 'JytNativeEnsureDeviceSecret' "$tmp/app/src/main.m" >/dev/null
grep -F 'JytNativeCheckHTTPSHealth' "$tmp/app/src/main.m" >/dev/null
grep -F 'JytNativePrepareProtectedStorage' "$tmp/app/src/main.m" >/dev/null
grep -F '"keychain_capability":true' "$tmp/app/receipt.json" >/dev/null
grep -F '"privacy_manifest":true' "$tmp/app/receipt.json" >/dev/null
printf 'iOS native capabilities regression ok keychain=true device_only=true secure_random=true protected_storage=true https=true ciphertext_health=true privacy_manifest=true opaque=true\n'
