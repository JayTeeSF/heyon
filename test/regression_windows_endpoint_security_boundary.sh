#!/bin/sh
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
cd "$ROOT"

verifier=tools/windows/jyt-windows-native-verify.ps1
installer=tools/windows/jyt-windows-install-and-test.ps1
signer=tools/windows/jyt-windows-authenticode-sign.ps1
bundle=tools/jyt_windows_test_bundle.jyt
probe=runtime/hey_windows_launch_probe.c

for path in "$verifier" "$installer" "$signer" "$bundle" "$probe"; do
  test -f "$path"
done

grep -F 'Programs\Hey\PromotionTest' "$verifier" >/dev/null
grep -F 'compile-launch-probe' "$verifier" >/dev/null
grep -F 'runtime/hey_windows_launch_probe.c' "$verifier" >/dev/null
probe_block=$(awk '/\$probeSources = @\(/,/^\)/ { print }' "$verifier")
printf '%s\n' "$probe_block" | grep -F 'runtime/hey_windows_launch_probe.c' >/dev/null
if printf '%s\n' "$probe_block" | grep -F 'hey_windows_platform.c' >/dev/null; then
  echo 'Windows launch probe links the broader runtime and cannot isolate launch policy' >&2
  exit 1
fi
grep -F 'execute-launch-probe' "$verifier" >/dev/null
grep -F 'classification=endpoint_security_or_application_control' "$verifier" >/dev/null
grep -F 'security_action=do_not_disable_endpoint_protection' "$verifier" >/dev/null
grep -F 'windows_promoted=false' "$verifier" >/dev/null
grep -F 'windows-native-compilation-evidence.txt' "$verifier" >/dev/null
grep -F 'windows-endpoint-policy-evidence.txt' "$verifier" >/dev/null
grep -F 'Microsoft-Windows-CodeIntegrity/Operational' "$verifier" >/dev/null
grep -F 'CrowdStrike|Falcon|CSFalcon' "$verifier" >/dev/null
grep -F 'windows-native-execution-blocked.txt' "$installer" >/dev/null
grep -F 'Do not disable CrowdStrike' "$installer" >/dev/null
grep -F 'Get-AuthenticodeSignature' "$verifier" >/dev/null
grep -F '/fd SHA256 /tr $TimestampUrl /td SHA256' "$signer" >/dev/null
grep -F 'endpoint_security_disable_required: false' "$bundle" >/dev/null
grep -F 'runtime/hey_windows_launch_probe.c' "$bundle" >/dev/null

if grep -E 'Set-MpPreference|DisableRealtimeMonitoring|Stop-Service.*CrowdStrike|sc(\.exe)?[[:space:]]+stop|Unblock-File' "$verifier" "$installer" "$signer" >/dev/null; then
  echo 'Windows promotion tooling attempts to disable or bypass endpoint security' >&2
  exit 1
fi

printf 'windows endpoint-security boundary regression ok launch_probe=true installed_execution_root=true blocked_evidence=true signing_hook=true security_preserved=true promotion_truthful=true\n'
