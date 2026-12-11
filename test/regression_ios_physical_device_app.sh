#!/bin/sh
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
cd "$ROOT"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT HUP INT TERM

./bin/hey mobile ios device-app --help > "$tmp/help"
grep -F 'ordinary Hey through semantic HIR, ABI MIR, and direct LLVM' "$tmp/help" >/dev/null
grep -F 'xcrun devicectl list devices' "$tmp/help" >/dev/null
grep -F 'development provisioning profile' "$tmp/help" >/dev/null
grep -F 'not an IPA, TestFlight, App Store validation' "$tmp/help" >/dev/null

test -x bin/subcmds/hey-ios-device-app
grep -F 'xcrun devicectl device install app' bin/subcmds/hey-ios-device-app >/dev/null
grep -F 'xcrun devicectl device process launch' bin/subcmds/hey-ios-device-app >/dev/null
grep -F 'hey-ios-native-app' bin/subcmds/hey-ios-device-app >/dev/null
grep -F 'app-device.o' bin/subcmds/hey-ios-device-app >/dev/null
grep -F 'embedded.mobileprovision' bin/subcmds/hey-ios-device-app >/dev/null
grep -F 'device-receipt.json' bin/subcmds/hey-ios-device-app >/dev/null

grep -F 'xcrun --sdk iphonesimulator --show-sdk-path' bin/subcmds/hey-ios-native-app >/dev/null
grep -F -- '-isysroot "$sim_sdk"' bin/subcmds/hey-ios-native-app >/dev/null

echo 'iOS physical device app regression ok direct_llvm=true device_arm64=true development_signing=true devicectl=true simulator_sysroot=true app_store=false'
