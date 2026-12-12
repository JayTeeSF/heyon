#!/bin/sh
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
cd "$ROOT"

doc=docs/humans/native-mobile-plumbing-porcelain.md
zip_tool=tools/jyt_zip_source.jyt

test -f "$doc"

for marker in \
  'Language core: no new mobile syntax' \
  'Compiler and runtime plumbing' \
  'Standard library: promote only proven cross-platform workflows' \
  'Jayotee CLI porcelain' \
  'Third-party package candidates' \
  '`jyt_mobile`' \
  '`jyt_ios`' \
  '`jyt_android`' \
  'Use Jayotee'
  do
  grep -F "$marker" "$doc" >/dev/null
done

grep -F 'docs/humans/native-mobile-plumbing-porcelain.md' "$zip_tool" >/dev/null

grep -F 'ordinary_hey_source=true' docs/developers/android-app.md >/dev/null
grep -F 'direct_llvm=true' docs/developers/android-app.md >/dev/null
grep -F 'Play release receipts' docs/developers/android-app.md >/dev/null

grep -F 'native-app' bin/subcmds/jayotee-ios >/dev/null
grep -F 'Compile ordinary Hey through HIR, MIR, and direct LLVM' bin/subcmds/jayotee-android >/dev/null

printf '%s\n' 'native mobile architecture regression ok core_syntax=false runtime_plumbing=true cli_porcelain=true package_first=true android_truthful=true android_native=true'
