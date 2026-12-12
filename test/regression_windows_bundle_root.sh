#!/bin/sh
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
cd "$ROOT"

# The bundle tooling runs on the interpreter; a missing interpreter is a failure, never an implicit build.
[ -x build/jayotee ] || { echo "$0: build/jayotee is missing (run make build/jayotee)" >&2; exit 1; }

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT HUP INT TERM
bundle="$tmp/hey-windows-native-test.zip"

./bin/jayotee windows bundle --out "$bundle" >"$tmp/bundle.out"
unzip -q "$bundle" -d "$tmp/extracted"
start="$tmp/extracted/START-HERE.cmd"
launcher="$tmp/extracted/RUN-WINDOWS-TEST.cmd"
installer="$tmp/extracted/bin/hey-windows-install-and-test.ps1"

grep -F 'cd /d "%~dp0"' "$start" >/dev/null
grep -F 'call "%~dp0RUN-WINDOWS-TEST.cmd"' "$start" >/dev/null
grep -F 'cd /d "%~dp0"' "$launcher" >/dev/null
if grep -F 'cd /d "%~dp0\.."' "$launcher" >/dev/null; then
  echo 'Windows launcher still moves above the extracted bundle root' >&2
  exit 1
fi
grep -F 'set "JYT_INSTALLER=%JYT_ROOT%\bin\hey-windows-install-and-test.ps1"' "$launcher" >/dev/null
grep -F 'if not exist "%JYT_INSTALLER%"' "$launcher" >/dev/null
grep -F '$manifestPath = Join-Path $root "manifest.json"' "$installer" >/dev/null
grep -F '$verifierPath = Join-Path $root "bin\hey-windows-native-verify.ps1"' "$installer" >/dev/null

test -f "$tmp/extracted/manifest.json"
test -f "$tmp/extracted/bin/hey-windows-native-verify.ps1"

printf 'windows bundle root regression ok extracted_root=true parent_escape=false installer_preflight=true entrypoint=START-HERE.cmd\n'
