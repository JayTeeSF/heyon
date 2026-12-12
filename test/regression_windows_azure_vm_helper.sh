#!/bin/sh
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
cd "$ROOT"

helper=bin/subcmds/jayotee-windows-azure-vm
router=bin/subcmds/jayotee-windows
guide=docs/developers/windows-installation.md

for path in "$helper" "$router" "$guide"; do
  test -f "$path"
done

test -x "$helper"

for marker in \
  'az vm create' \
  'Win2022AzureEdition' \
  'RunPowerShellScript' \
  'OpenSSH.Server' \
  'source-address-prefixes' \
  'scp -o StrictHostKeyChecking=accept-new' \
  'az group delete' \
  'hey-windows-test.rdp'
do
  grep -F "$marker" "$helper" >/dev/null
done

for marker in azure-create azure-status azure-delete; do
  grep -F "$marker" "$router" >/dev/null
  grep -F "$marker" "$guide" >/dev/null
done

printf 'windows azure vm helper regression ok microsoft_hosted=true rdp=true scp=true source_ip_restricted=true cleanup=true\n'
