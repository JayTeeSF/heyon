#!/bin/sh
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
cd "$ROOT"

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT HUP INT TERM

find bin -maxdepth 1 -type f -print | sed 's#^bin/##' | LC_ALL=C sort >"$tmp/actual"
cat >"$tmp/expected" <<'LIST'
hey
hey-compile
hey-install
hey-package
hey-packager
LIST
cmp "$tmp/expected" "$tmp/actual"

for path in \
  bin/subcmds/jayotee-help \
  bin/subcmds/jayotee-doc-site \
  bin/subcmds/jayotee-native \
  bin/subcmds/jayotee-tour \
  bin/subcmds/jayotee-vendor \
  bin/subcmds/jayotee-windows \
  bin/lib/jyt-version-lib \
  tools/jyt_target_archive.jyt \
  tools/windows/jyt-windows-test.cmd \
  tools/windows/jyt-windows-install-and-test.ps1 \
  tools/windows/jyt-windows-native-verify.ps1 \
  tools/windows/jyt-windows-authenticode-sign.ps1
do
  test -f "$path"
done

./bin/jayotee help all >"$tmp/help"
for marker in \
  'Everyday use' \
  'Learning and documentation' \
  'Packages and native extensions' \
  'Distributions' \
  'Source-checkout maintenance' \
  'bin/subcmds contains private implementations'
do
  grep -F "$marker" "$tmp/help" >/dev/null
done
if grep -E '\./bin/hey-(doc-site|native|tour|vendor|windows|target-archive)' "$tmp/help" >/dev/null; then
  echo 'public help leaks removed compatibility wrappers' >&2
  exit 1
fi

./bin/jayotee help windows >"$tmp/windows"
grep -F 'runtime-test-bundle' "$tmp/windows" >/dev/null
grep -F 'There is no windows-x64 target release yet.' "$tmp/windows" >/dev/null
./bin/jayotee native --help | grep -F 'Hey native extension generator' >/dev/null
./bin/jayotee tour --help | grep -F 'Usage:' >/dev/null
./bin/jayotee challenge --help | grep -F 'Usage:' >/dev/null
./libexec/perf --help | grep -F './libexec/perf scheduler' >/dev/null
./libexec/test --help | grep -F './libexec/test --compiler-contract' >/dev/null

printf 'cli porcelain layout regression ok top_level=5 subcommands=hidden help=complete windows_assets=tools\n'
