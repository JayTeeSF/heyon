#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
OUT=build/regression-ios-structural-sdk
rm -rf "$OUT"

doctor="$(./bin/jayotee mobile ios doctor)"
printf '%s\n' "$doctor" | grep -F 'object_emission_ready=true' >/dev/null
receipt="$(./bin/jayotee mobile ios sdk --out "$OUT")"
for marker in 'objects=3' 'device_arm64=true' 'simulator_arm64=true' 'simulator_x86_64=true' 'mach_o=true' 'native_link=false' 'signed_ipa=false'; do
  printf '%s\n' "$receipt" | grep -F "$marker" >/dev/null
done

for object in \
  "$OUT/objects/hey-ios-device-arm64.o" \
  "$OUT/objects/hey-ios-simulator-arm64.o" \
  "$OUT/objects/hey-ios-simulator-x86_64.o"
 do
  test -s "$object"
  file "$object" | grep -F 'Mach-O 64-bit' >/dev/null
done
file "$OUT/objects/hey-ios-device-arm64.o" | grep -F 'arm64' >/dev/null
file "$OUT/objects/hey-ios-simulator-arm64.o" | grep -F 'arm64' >/dev/null
file "$OUT/objects/hey-ios-simulator-x86_64.o" | grep -F 'x86_64' >/dev/null

grep -F '"object_emission":"passed"' "$OUT/manifest.json" >/dev/null
grep -F '"native_link":"pending"' "$OUT/manifest.json" >/dev/null
grep -F '"signed_ipa":false' "$OUT/manifest.json" >/dev/null

printf '%s\n' 'iOS structural SDK regression ok macho=true device_arm64=true simulator_arm64=true simulator_x86_64=true link=pending signing=pending native_claim=false'
