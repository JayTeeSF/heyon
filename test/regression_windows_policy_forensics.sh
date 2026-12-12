#!/bin/sh
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
cd "$ROOT"
verifier=tools/windows/jyt-windows-native-verify.ps1
component=runtime/jyt_windows_component_receipt.c
bundle=tools/jyt_windows_test_bundle.jyt
installer=tools/windows/jyt-windows-install-and-test.ps1

for marker in \
  'JYT_WINDOWS_COMPONENT_CONTROL' \
  'Name = "control"' \
  'windows-endpoint-policy-evidence.txt' \
  'Microsoft-Windows-CodeIntegrity/Operational' \
  'Microsoft-Windows-AppLocker/EXE and DLL' \
  'Microsoft-Windows-Windows Defender/Operational' \
  'CrowdStrike|Falcon|CSFalcon' \
  'common_component_image_policy' \
  'ContinueAfterPolicyBlock' \
  'security_action=observe_only_do_not_disable'
do
  grep -F "$marker" "$verifier" "$component" "$bundle" "$installer" >/dev/null
done

grep -F "component_order: ['control', 'platform', 'process', 'iocp', 'http', 'managed']" "$bundle" >/dev/null
grep -F 'endpoint_policy_evidence:' "$bundle" >/dev/null
grep -F 'policy_summary blocked=' "$verifier" >/dev/null

if grep -E 'Set-MpPreference|DisableRealtimeMonitoring|Stop-Service.*CrowdStrike|sc(\.exe)?[[:space:]]+stop|Unblock-File' "$verifier" "$installer" >/dev/null; then
  echo 'Windows policy forensics attempts to disable or bypass endpoint security' >&2
  exit 1
fi

printf 'windows policy forensics regression ok control=true complete_matrix=true code_integrity=true applocker=true defender=true crowdstrike_application_events=true security_preserved=true\n'
