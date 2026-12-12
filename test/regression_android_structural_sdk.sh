#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
OUT=build/regression-android-structural-sdk
rm -rf "$OUT"

doctor="$(./bin/jayotee mobile android doctor)"
printf '%s\n' "$doctor" | grep -F 'object_emission_ready=true' >/dev/null
receipt="$(./bin/jayotee mobile android sdk --out "$OUT")"
for marker in 'objects=3' 'arm64_v8a=true' 'emulator_x86_64=true' 'armeabi_v7a=true' 'elf=true' 'native_shared_library=false' 'signed_apk=false'; do
  printf '%s\n' "$receipt" | grep -F "$marker" >/dev/null
done

for object in \
  "$OUT/objects/hey-android-arm64-v8a.o" \
  "$OUT/objects/hey-android-x86_64.o" \
  "$OUT/objects/hey-android-armeabi-v7a.o"
 do
  test -s "$object"
  file "$object" | grep -F 'ELF' >/dev/null
  file "$object" | grep -F 'relocatable' >/dev/null
done
file "$OUT/objects/hey-android-arm64-v8a.o" | grep -F 'aarch64' >/dev/null
file "$OUT/objects/hey-android-x86_64.o" | grep -F 'x86-64' >/dev/null
file "$OUT/objects/hey-android-armeabi-v7a.o" | grep -F 'ARM' >/dev/null

grep -F '"object_emission":"passed"' "$OUT/manifest.json" >/dev/null
grep -F '"native_shared_library":"pending"' "$OUT/manifest.json" >/dev/null
grep -F '"signed_apk":false' "$OUT/manifest.json" >/dev/null
grep -F '"play_store_ready":false' "$OUT/manifest.json" >/dev/null

printf '%s\n' 'Android structural SDK regression ok elf=true arm64_v8a=true emulator_x86_64=true armeabi_v7a=true jni=pending apk=pending signing=pending native_claim=false'
