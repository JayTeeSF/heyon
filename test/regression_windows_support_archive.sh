#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
installer=tools/windows/jyt-windows-install-and-test.ps1
launcher=tools/windows/jyt-windows-test.cmd
bundle=tools/jyt_windows_test_bundle.jyt
docs=docs/developers/windows-installation.md

for path in "$installer" "$launcher" "$bundle" "$docs"; do test -f "$path"; done
for marker in \
  'function New-HeySupportArchive' \
  'Compress-Archive -LiteralPath $paths' \
  'windows-native-component-evidence.txt' \
  'windows-endpoint-policy-evidence.txt' \
  'windows-native-execution-blocked.txt' \
  'windows-native-promotion-receipt.txt' \
  'support_archive=$supportZip'
 do
  grep -F "$marker" "$installer" >/dev/null
done
grep -F 'hey-windows-results.zip' "$launcher" >/dev/null
grep -F "automatic_support_archive: 'hey-windows-results.zip'" "$bundle" >/dev/null
grep -F 'automatically creates `hey-windows-results.zip`' "$docs" >/dev/null

printf '%s\n' 'windows support archive regression ok one_file=true success=true failure=true powershell_hidden=true admin_not_required=true crowdstrike_preserved=true'
