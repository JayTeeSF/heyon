#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"

for forbidden in \
  bin/subcmds/hey-party \
  bin/subcmds/hey-television \
  bin/subcmds/hey-tvos-native-app \
  bin/subcmds/jayotee-android-tv-app \
  tools/tvos/hey_native_tv_runtime.m \
  examples/television/native_tvos_app.jyt \
  examples/television/native_android_tv_app.jyt
do
  if [ -e "$forbidden" ]; then
    echo "package-owned television/party file leaked into core: $forbidden" >&2
    exit 1
  fi
done

! grep -Eq 'television\|tv\|tvos\)|party\|party-room\)' libexec/jayotee-command
! grep -F 'exec "$ROOT/bin/subcmds/hey-tvos"' bin/subcmds/jayotee-mobile

grep -F '`jyt_tv`' docs/developers/television-and-party-packages.md >/dev/null
grep -F '`jyt_ios_tv`' docs/developers/television-and-party-packages.md >/dev/null
grep -F '`jyt_android_tv`' docs/developers/television-and-party-packages.md >/dev/null
grep -F '`jyt_party`' docs/developers/television-and-party-packages.md >/dev/null
grep -F 'package command' docs/developers/television-and-party-packages.md >/dev/null

tmp=build/regression-television-package-boundary
rm -rf "$tmp"
mkdir -p "$tmp"
cat > "$tmp/public_display.jyt" <<'HEY'
fn public_display_manifest()
  return {kind: 'public_display', room_code: 'ABCD'}
end
program
  says public_display_manifest().kind
end
HEY
# The portable LLVM route is the product (`hey build`; formerly heyc build --emit-llvm-ir, stage 0 deleted), decided
# by the program's answer, not by the spelling of a symbol in the emitted IR. RED: an answer other than public_display.
[ -x build/jyt-selfc ] || { echo 'television_package_boundary: build/jyt-selfc is missing (run make build/jyt-selfc)' >&2; exit 1; }
./bin/jayotee build --keep-ir "$tmp/public_display.jyt" -o "$tmp/public_display" >/dev/null
test -s "$tmp/public_display.ll"
[ "$("$tmp/public_display")" = 'public_display' ]

printf '%s\n' 'television package boundary regression ok core=plumbing packages=porcelain commands=lock-bound portable_llvm=true'
