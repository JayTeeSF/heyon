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
  bin/subcmds/heyon-help \
  bin/subcmds/heyon-doc-site \
  bin/subcmds/heyon-native \
  bin/subcmds/heyon-tour \
  bin/subcmds/heyon-vendor \
  bin/subcmds/heyon-windows \
  bin/lib/hey-version-lib \
  tools/hey_target_archive.hey \
  tools/windows/hey-windows-test.cmd \
  tools/windows/hey-windows-install-and-test.ps1 \
  tools/windows/hey-windows-native-verify.ps1 \
  tools/windows/hey-windows-authenticode-sign.ps1
do
  test -f "$path"
done

./bin/heyon help all >"$tmp/help"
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

./bin/heyon help windows >"$tmp/windows"
grep -F 'runtime-test-bundle' "$tmp/windows" >/dev/null
grep -F 'There is no windows-x64 target release yet.' "$tmp/windows" >/dev/null
./bin/heyon native --help | grep -F 'Hey native extension generator' >/dev/null
./bin/heyon tour --help | grep -F 'Usage:' >/dev/null
./bin/heyon challenge --help | grep -F 'Usage:' >/dev/null
./libexec/perf --help | grep -F './libexec/perf scheduler' >/dev/null
./libexec/test --help | grep -F './libexec/test --compiler-contract' >/dev/null

printf 'cli porcelain layout regression ok top_level=5 subcommands=hidden help=complete windows_assets=tools\n'
