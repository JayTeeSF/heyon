#!/bin/sh
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
cd "$ROOT"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT HUP INT TERM
./bin/heyon mobile ios native-app --source examples/mobile/native_ios_app.hey --out "$tmp/app" --plan-only >/dev/null
test -f "$tmp/app/src/hey_native_capabilities.h"
test -f "$tmp/app/src/hey_native_capabilities.m"
test -f "$tmp/app/HeyNative.app/PrivacyInfo.xcprivacy"
grep -F 'kSecAttrAccessibleWhenUnlockedThisDeviceOnly' "$tmp/app/src/hey_native_capabilities.m" >/dev/null
grep -F 'SecRandomCopyBytes' "$tmp/app/src/hey_native_capabilities.m" >/dev/null
grep -F 'NSFileProtectionComplete' "$tmp/app/src/hey_native_capabilities.m" >/dev/null
grep -F 'NSURLSession' "$tmp/app/src/hey_native_capabilities.m" >/dev/null
grep -F 'requires HTTPS outside loopback' "$tmp/app/src/hey_native_capabilities.m" >/dev/null
grep -F 'plaintext_access' "$tmp/app/src/hey_native_capabilities.m" >/dev/null
grep -F 'HeyNativeEnsureDeviceSecret' "$tmp/app/src/main.m" >/dev/null
grep -F 'HeyNativeCheckHTTPSHealth' "$tmp/app/src/main.m" >/dev/null
grep -F 'HeyNativePrepareProtectedStorage' "$tmp/app/src/main.m" >/dev/null
grep -F '"keychain_capability":true' "$tmp/app/receipt.json" >/dev/null
grep -F '"privacy_manifest":true' "$tmp/app/receipt.json" >/dev/null
printf 'iOS native capabilities regression ok keychain=true device_only=true secure_random=true protected_storage=true https=true ciphertext_health=true privacy_manifest=true opaque=true\n'
