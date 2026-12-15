#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"

for forbidden in \
  bin/subcmds/hey-party \
  bin/subcmds/hey-television \
  bin/subcmds/hey-tvos-native-app \
  bin/subcmds/heyon-android-tv-app \
  tools/tvos/hey_native_tv_runtime.m \
  examples/television/native_tvos_app.hey \
  examples/television/native_android_tv_app.hey
do
  if [ -e "$forbidden" ]; then
    echo "package-owned television/party file leaked into core: $forbidden" >&2
    exit 1
  fi
done

! grep -Eq 'television\|tv\|tvos\)|party\|party-room\)' libexec/heyon-command
! grep -F 'exec "$ROOT/bin/subcmds/hey-tvos"' bin/subcmds/heyon-mobile

grep -F '`hey_tv`' docs/developers/television-and-party-packages.md >/dev/null
grep -F '`hey_ios_tv`' docs/developers/television-and-party-packages.md >/dev/null
grep -F '`hey_android_tv`' docs/developers/television-and-party-packages.md >/dev/null
grep -F '`hey_party`' docs/developers/television-and-party-packages.md >/dev/null
grep -F 'package command' docs/developers/television-and-party-packages.md >/dev/null

tmp=build/regression-television-package-boundary
rm -rf "$tmp"
mkdir -p "$tmp"
cat > "$tmp/public_display.hey" <<'HEY'
fn public_display_manifest()
  return {kind: 'public_display', room_code: 'ABCD'}
end
program
  says public_display_manifest().kind
end
HEY
# The portable LLVM route is the product (`hey build`; formerly heyc build --emit-llvm-ir, stage 0 deleted), decided
# by the program's answer, not by the spelling of a symbol in the emitted IR. RED: an answer other than public_display.
[ -x build/hey-selfc ] || { echo 'television_package_boundary: build/hey-selfc is missing (run make build/hey-selfc)' >&2; exit 1; }
./bin/heyon build --keep-ir "$tmp/public_display.hey" -o "$tmp/public_display" >/dev/null
test -s "$tmp/public_display.ll"
[ "$("$tmp/public_display")" = 'public_display' ]

printf '%s\n' 'television package boundary regression ok core=plumbing packages=porcelain commands=lock-bound portable_llvm=true'
