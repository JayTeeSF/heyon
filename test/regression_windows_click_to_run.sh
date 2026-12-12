#!/bin/sh
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
cd "$ROOT"

start=tools/windows/jyt-windows-start-here.cmd
launcher=tools/windows/jyt-windows-test.cmd
installer=tools/windows/jyt-windows-install-and-test.ps1
bundle=tools/jyt_windows_test_bundle.jyt
docs=docs/developers/windows-installation.md

for path in "$start" "$launcher" "$installer" "$bundle" "$docs"; do
  test -f "$path"
done

grep -F 'cd /d "%~dp0"' "$start" >/dev/null
grep -F 'call "%~dp0RUN-WINDOWS-TEST.cmd"' "$start" >/dev/null
grep -F 'cd /d "%~dp0"' "$launcher" >/dev/null
grep -F 'No ZIP or folder rename is required.' "$launcher" >/dev/null
grep -F 'No PowerShell command needs to be typed.' "$launcher" >/dev/null
grep -F 'Administrator rights are not required for the test itself.' "$launcher" >/dev/null
grep -F 'administrator_required_for_test=false' "$installer" >/dev/null
grep -F 'manual_powershell_required=false' "$installer" >/dev/null
grep -F "entrypoint: 'START-HERE.cmd'" "$bundle" >/dev/null
grep -F 'archive_filename_independent: true' "$bundle" >/dev/null
grep -F 'extracted_folder_name_independent: true' "$bundle" >/dev/null
grep -F 'manual_powershell_required: false' "$bundle" >/dev/null
grep -F 'administrator_required_for_test: false' "$bundle" >/dev/null
grep -F 'Double-click **`START-HERE.cmd`**' "$docs" >/dev/null

if grep -F 'cd "$HOME\hey-windows-native-test' "$docs" >/dev/null; then
  echo 'Windows guide still requires a version-sensitive manual PowerShell path' >&2
  exit 1
fi
if grep -F 'How to open PowerShell manually' "$docs" >/dev/null; then
  echo 'Windows guide still presents manual PowerShell as a supported primary path' >&2
  exit 1
fi

printf 'windows click-to-run regression ok filename=arbitrary folder=arbitrary entrypoint=START-HERE.cmd powershell_typed=false administrator_test=false\n'
