#!/usr/bin/env sh
# A compile/link/package refusal is exit 1; a missing SDK, signing material or device is exit 0 with a NOT-MEASURED receipt naming the absent thing. It compiles the C probe only -- never a Hey program -- and writes only into `mktemp -d`.

set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"

PROBE_C=runtime/jyt_ios_probe.c
PROBE_H=runtime/jyt_ios_probe.h
DEVICE_TRIPLE=arm64-apple-tvos17.0
SIM_ARM_TRIPLE=arm64-apple-tvos17.0-simulator
SIM_X64_TRIPLE=x86_64-apple-tvos17.0-simulator

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT HUP INT TERM

say()  { printf 'appletv-canary: %s\n' "$*"; }
died() { printf 'appletv-canary: FAILED %s\n' "$*" >&2; }

# Exit 0 naming the missing thing: absence of a measurement is not a measured failure.
not_measured() {
  # $1 = stage reached, $2 = missing-thing description
  printf 'appletv-canary: NOT-MEASURED stage=%s missing=%s\n' "$1" "$2"
  printf 'appletv structural canary NOT-MEASURED stage=%s\n' "$1"
  exit 0
}

say "host=$(uname -s)-$(uname -m)"

# S0. Host preconditions
[ -f "$PROBE_C" ] || { died "S0 source $PROBE_C is missing from this checkout"; exit 1; }
[ -f "$PROBE_H" ] || { died "S0 header $PROBE_H is missing from this checkout"; exit 1; }

if [ "$(uname -s)" != Darwin ]; then
  not_measured S0-host 'not-darwin (the tvOS platform exists only under Xcode on macOS)'
fi
if ! command -v xcrun >/dev/null 2>&1; then
  not_measured S0-host 'xcrun (no Xcode command line tools)'
fi

SDK_DEVICE=$(xcrun --sdk appletvos --show-sdk-path 2>/dev/null || true)
if [ -z "$SDK_DEVICE" ] || [ ! -d "$SDK_DEVICE" ]; then
  not_measured S0-sdk "appletvos-sdk (install with: xcodebuild -downloadPlatform tvOS)"
fi
SDK_SIM=$(xcrun --sdk appletvsimulator --show-sdk-path 2>/dev/null || true)
if [ -z "$SDK_SIM" ] || [ ! -d "$SDK_SIM" ]; then
  not_measured S0-sdk "appletvsimulator-sdk (install with: xcodebuild -downloadPlatform tvOS)"
fi
CLANG=$(xcrun --sdk appletvos --find clang 2>/dev/null || true)
if [ -z "$CLANG" ] || [ ! -x "$CLANG" ]; then
  not_measured S0-toolchain 'tvos-clang'
fi

say "sdk_device=$(basename "$SDK_DEVICE") sdk_simulator=$(basename "$SDK_SIM")"

mkdir -p "$tmp/include" "$tmp/objects"
cp "$PROBE_C" "$tmp/jyt_ios_probe.c"
cp "$PROBE_H" "$tmp/include/jyt_ios_probe.h"

# S1. Compile. Capture `rc` directly off the compiler, never off a pipeline whose status belongs to its last command.
compile_one() { # $1=label $2=triple $3=sysroot $4=expected-vtool-platform
  _label=$1; _triple=$2; _sysroot=$3; _platform=$4
  _obj="$tmp/objects/$_label.o"
  rm -f "$_obj"
  _rc=0
  "$CLANG" --target="$_triple" -isysroot "$_sysroot" \
    -ffreestanding -fno-builtin -fvisibility=hidden -I"$tmp/include" \
    -c "$tmp/jyt_ios_probe.c" -o "$_obj" >"$tmp/$_label.log" 2>&1 || _rc=$?
  if [ "$_rc" -ne 0 ]; then
    cat "$tmp/$_label.log" >&2
    died "S1 compile $_label ($_triple) exited $_rc — the toolchain refused a tvOS object"
    exit 1
  fi
  [ -s "$_obj" ] || { died "S1 compile $_label reported success but produced no object"; exit 1; }
  if ! file "$_obj" | grep -q 'Mach-O'; then
    died "S1 $_label produced something that is not Mach-O: $(file "$_obj")"
    exit 1
  fi
  # Assert the platform load command: a wrong -isysroot still compiles to a Mach-O that is not tvOS evidence.
  if ! vtool -show-build-version "$_obj" 2>/dev/null | grep -q "platform $_platform"; then
    vtool -show-build-version "$_obj" >&2 2>/dev/null || true
    died "S1 $_label carries no LC_BUILD_VERSION naming $_platform — this is not tvOS evidence"
    exit 1
  fi
  say "S1 object $_label triple=$_triple platform=$_platform mach_o=true bytes=$(wc -c <"$_obj" | tr -d ' ')"
}

compile_one tvos-device-arm64        "$DEVICE_TRIPLE"  "$SDK_DEVICE" TVOS
compile_one tvos-simulator-arm64     "$SIM_ARM_TRIPLE" "$SDK_SIM"    TVOSSIMULATOR
compile_one tvos-simulator-x86_64    "$SIM_X64_TRIPLE" "$SDK_SIM"    TVOSSIMULATOR
say 'S1 ok objects=3 tvos_objects=true'

# S2. Link — a real tvOS-simulator executable, not just relocatable objects.
cat >"$tmp/main.c" <<'MAIN'
#include <stdio.h>
#include "jyt_ios_probe.h"
int main(void) {
  printf("hey-tvos-canary probe_version=%lld sum=%lld\n",
         jyt_ios_probe_version(), jyt_ios_probe_add(20, 22));
  return 0;
}
MAIN

BIN="$tmp/HeyTVCanary"
link_rc=0
"$CLANG" --target="$SIM_ARM_TRIPLE" -isysroot "$SDK_SIM" -I"$tmp/include" \
  "$tmp/main.c" "$tmp/objects/tvos-simulator-arm64.o" -o "$BIN" \
  >"$tmp/link.log" 2>&1 || link_rc=$?
if [ "$link_rc" -ne 0 ]; then
  cat "$tmp/link.log" >&2
  died "S2 link exited $link_rc — the tvOS simulator link is broken"
  exit 1
fi
[ -s "$BIN" ] || { died 'S2 link reported success but produced no executable'; exit 1; }
if ! file "$BIN" | grep -q 'Mach-O.*executable'; then
  died "S2 produced something that is not a Mach-O executable: $(file "$BIN")"
  exit 1
fi
if ! vtool -show-build-version "$BIN" 2>/dev/null | grep -q 'platform TVOSSIMULATOR'; then
  died 'S2 executable is not marked for the tvOS simulator platform'
  exit 1
fi
say "S2 ok link=passed binary=$(basename "$BIN") platform=TVOSSIMULATOR bytes=$(wc -c <"$BIN" | tr -d ' ')"

# A simulator-targeted binary cannot run on this machine; execution is deliberately not claimed.
say 'S2 note execution=NOT-MEASURED reason=tvos-simulator-binary-needs-a-booted-simulator-device'

# S3. Package — .app bundle shape.
APP="$tmp/HeyTVCanary.app"
mkdir -p "$APP"
cp "$BIN" "$APP/HeyTVCanary"
cat >"$APP/Info.plist" <<'PLIST'
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
  <key>CFBundleName</key><string>HeyTVCanary</string>
  <key>CFBundleDisplayName</key><string>Hey tvOS Canary</string>
  <key>CFBundleIdentifier</key><string>dev.hey.tvos.canary</string>
  <key>CFBundleExecutable</key><string>HeyTVCanary</string>
  <key>CFBundlePackageType</key><string>APPL</string>
  <key>CFBundleShortVersionString</key><string>1.0</string>
  <key>CFBundleVersion</key><string>1</string>
  <key>LSRequiresIPhoneOS</key><true/>
  <key>MinimumOSVersion</key><string>17.0</string>
  <key>UIDeviceFamily</key><array><integer>3</integer></array>
  <key>CFBundleSupportedPlatforms</key><array><string>AppleTVSimulator</string></array>
</dict>
</plist>
PLIST

if command -v plutil >/dev/null 2>&1; then
  plutil_rc=0
  plutil -lint "$APP/Info.plist" >"$tmp/plutil.log" 2>&1 || plutil_rc=$?
  if [ "$plutil_rc" -ne 0 ]; then
    cat "$tmp/plutil.log" >&2
    died 'S3 the generated Info.plist is not a valid property list'
    exit 1
  fi
  # UIDeviceFamily 3 is what makes this a TV bundle; a plist that merely parses proves nothing.
  family=$(plutil -extract UIDeviceFamily.0 raw -o - "$APP/Info.plist" 2>/dev/null || echo '')
  [ "$family" = 3 ] || { died "S3 Info.plist UIDeviceFamily is '$family', not 3 (Apple TV)"; exit 1; }
  say 'S3 plist_valid=true ui_device_family=3'
else
  say 'S3 note plutil absent; plist validated only by shape'
fi
[ -x "$APP/HeyTVCanary" ] || { died 'S3 bundle has no executable at its declared CFBundleExecutable path'; exit 1; }
say "S3 ok bundle=HeyTVCanary.app payload=$(ls "$APP" | tr '\n' ',' | sed 's/,$//')"

# S4. Sign — AD-HOC ONLY. Never reported as distribution signing.
if ! command -v codesign >/dev/null 2>&1; then
  not_measured S4-sign 'codesign (no /usr/bin/codesign on this host)'
fi
sign_rc=0
codesign --force --sign - --timestamp=none "$APP" >"$tmp/codesign.log" 2>&1 || sign_rc=$?
if [ "$sign_rc" -ne 0 ]; then
  cat "$tmp/codesign.log" >&2
  # An ad-hoc signature needs nothing from Apple, so a failure here means the packaging is wrong, not the host.
  died "S4 ad-hoc codesign exited $sign_rc over a locally-built simulator bundle"
  exit 1
fi
verify_rc=0
codesign --verify --deep --strict "$APP" >"$tmp/codesign-verify.log" 2>&1 || verify_rc=$?
if [ "$verify_rc" -ne 0 ]; then
  cat "$tmp/codesign-verify.log" >&2
  died "S4 ad-hoc signature did not verify (exit $verify_rc)"
  exit 1
fi
say 'S4 ok adhoc_codesign=passed adhoc_signature_verified=true distribution_signing=false'

# S5. Device — always NOT-MEASURED without team id, identity, profile and device.
missing=''
[ -n "${HEY_TVOS_TEAM_ID:-}" ] || missing="$missing env:HEY_TVOS_TEAM_ID"
[ -n "${HEY_TVOS_DEVELOPMENT_SIGNING_IDENTITY:-}" ] || missing="$missing env:HEY_TVOS_DEVELOPMENT_SIGNING_IDENTITY"
[ -n "${HEY_TVOS_DEVELOPMENT_PROVISIONING_PROFILE:-}" ] || missing="$missing env:HEY_TVOS_DEVELOPMENT_PROVISIONING_PROFILE"
[ -n "${HEY_TVOS_DEVICE:-}" ] || missing="$missing env:HEY_TVOS_DEVICE"

printf 'appletv-canary: S5 device_install=NOT-MEASURED missing=%s\n' "${missing# }"
printf 'appletv-canary: S5 note a device install also requires a paired Apple TV reachable by `xcrun devicectl`; none is claimed here.\n'

# The single greppable receipt line: the highest rung reached, and what was not measured, on one line.
printf 'appletv structural canary ok objects=3 tvos_device_object=true tvos_simulator_objects=2 link=passed bundle=passed adhoc_signature=passed distribution_signing=NOT-MEASURED device_install=NOT-MEASURED\n'
