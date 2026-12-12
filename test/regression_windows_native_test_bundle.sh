#!/bin/sh
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
cd "$ROOT"

# The bundle tooling runs on the interpreter; a missing interpreter is a failure, never an implicit build.
[ -x build/jayotee ] || { echo "$0: build/jayotee is missing (run make build/jayotee)" >&2; exit 1; }

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT HUP INT TERM
bundle="$tmp/hey-windows-native-test.zip"

# Name every phase: `set -eu` plus `>/dev/null` otherwise turns any failure into a bare exit 1 with no output naming the broken assertion.
phase() { printf 'windows-native-test-bundle: %s\n' "$1" >&2; }

phase 'build and extract the bundle zip'
./bin/jayotee windows runtime-test-bundle --out "$bundle" >"$tmp/bundle.out"
unzip -tq "$bundle" >/dev/null
unzip -q "$bundle" -d "$tmp/extracted"

phase 'expected files present in extracted bundle'
for path in \
  README-FIRST.txt \
  START-HERE.cmd \
  RUN-WINDOWS-TEST.cmd \
  WINDOWS-TESTING.md \
  VERSION.txt \
  manifest.json \
  bin/hey-windows-install-and-test.ps1 \
  bin/hey-windows-native-verify.ps1 \
  bin/hey-windows-authenticode-sign.ps1 \
  runtime/jyt_windows_launch_probe.c \
  runtime/jyt_windows_component_receipt.c \
  runtime/jyt_windows_native_receipt.c \
  runtime/jyt_windows_platform.c \
  runtime/jyt_windows_process.c \
  runtime/jyt_windows_iocp.c \
  runtime/jyt_windows_http.c \
  runtime/jyt_windows_managed.c \
  test/fixtures/process/exit_zero_child.c
do
  test -f "$tmp/extracted/$path"
done

phase 'installer prerequisites, receipts, and stage markers'
grep -F 'Microsoft.VisualStudio.2022.BuildTools' "$tmp/extracted/bin/hey-windows-install-and-test.ps1" >/dev/null
grep -F 'Microsoft.VisualStudio.Workload.VCTools' "$tmp/extracted/bin/hey-windows-install-and-test.ps1" >/dev/null
grep -F 'START-HERE.cmd' "$tmp/extracted/README-FIRST.txt" >/dev/null
grep -F 'hey-windows-results.zip' "$tmp/extracted/README-FIRST.txt" >/dev/null
grep -F 'native_execution_required' "$tmp/extracted/manifest.json" >/dev/null
grep -F 'windows-test.log' "$tmp/extracted/README-FIRST.txt" >/dev/null
grep -F 'live_stage_output' "$tmp/extracted/manifest.json" >/dev/null
grep -F 'STAGE compile-and-run' "$tmp/extracted/bin/hey-windows-install-and-test.ps1" >/dev/null
grep -F 'Invoke-HeyLoggedNative -Stage "compile-native-receipt"' "$tmp/extracted/bin/hey-windows-native-verify.ps1" >/dev/null
phase 'native-verify component matrix and compile flags'
grep -F 'return @("/nologo", "/TC", "/W4", "/WX", "/O2", "/D_WIN32", "/I", "runtime") + $defineArguments + $Sources + @("/Fe:$Output", "/link") + $linkLibraries' "$tmp/extracted/bin/hey-windows-native-verify.ps1" >/dev/null
grep -F 'execute-launch-probe' "$tmp/extracted/bin/hey-windows-native-verify.ps1" >/dev/null
grep -F 'compile-process-child' "$tmp/extracted/bin/hey-windows-native-verify.ps1" >/dev/null
grep -F 'execute-process-child' "$tmp/extracted/bin/hey-windows-native-verify.ps1" >/dev/null
grep -F 'Name = "control"' "$tmp/extracted/bin/hey-windows-native-verify.ps1" >/dev/null
grep -F 'Name = "platform"' "$tmp/extracted/bin/hey-windows-native-verify.ps1" >/dev/null
grep -F 'Name = "managed"' "$tmp/extracted/bin/hey-windows-native-verify.ps1" >/dev/null
phase 'component and policy evidence markers'
grep -F 'Invoke-HeyLoggedNative -Stage "execute-component-$name"' "$tmp/extracted/bin/hey-windows-native-verify.ps1" >/dev/null
grep -F 'windows-native-component-evidence.txt' "$tmp/extracted/README-FIRST.txt" >/dev/null
grep -F 'windows-endpoint-policy-evidence.txt' "$tmp/extracted/README-FIRST.txt" >/dev/null
grep -F 'continue_after_policy_block' "$tmp/extracted/manifest.json" >/dev/null
grep -F 'control' "$tmp/extracted/manifest.json" >/dev/null
grep -F 'endpoint_security_disable_required' "$tmp/extracted/manifest.json" >/dev/null
grep -F 'windows-native-execution-blocked.txt' "$tmp/extracted/bin/hey-windows-install-and-test.ps1" >/dev/null

phase 'launcher scripts and bundle-root path independence'
grep -F 'call "%~dp0RUN-WINDOWS-TEST.cmd"' "$tmp/extracted/START-HERE.cmd" >/dev/null
grep -F 'cd /d "%~dp0"' "$tmp/extracted/START-HERE.cmd" >/dev/null
grep -F 'pause' "$tmp/extracted/RUN-WINDOWS-TEST.cmd" >/dev/null
grep -F 'cd /d "%~dp0"' "$tmp/extracted/RUN-WINDOWS-TEST.cmd" >/dev/null
if grep -F 'cd /d "%~dp0\.."' "$tmp/extracted/RUN-WINDOWS-TEST.cmd" >/dev/null; then
  echo 'Windows launcher escapes the extracted bundle root' >&2
  exit 1
fi
grep -F 'The complete Hey Windows test ZIP was not extracted' "$tmp/extracted/RUN-WINDOWS-TEST.cmd" >/dev/null
grep -F '$manifestPath' "$tmp/extracted/bin/hey-windows-install-and-test.ps1" >/dev/null
grep -F '$verifierPath' "$tmp/extracted/bin/hey-windows-install-and-test.ps1" >/dev/null

phase 'bundle excludes generated or repository-private paths'
if unzip -Z1 "$bundle" | grep -E '(^|/)(\.git|build|dist)(/|$)' >/dev/null; then
  echo 'Windows native test bundle contains generated or repository-private paths' >&2
  exit 1
fi

phase 'delegate to msvc-link, endpoint-security, and policy-forensics regressions'
test/regression_windows_msvc_link_boundary.sh >/dev/null
test/regression_windows_endpoint_security_boundary.sh >/dev/null
test/regression_windows_policy_forensics.sh >/dev/null

printf 'windows native test bundle regression ok one_click=true filename_independent=true folder_independent=true powershell_typed=false administrator_test=false prerequisites=automatic compiler=msvc-or-clang receipt=true log=true live_output=true pause_on_failure=true bundle_root=true source_checkout=false endpoint_security=true signing_hook=true component_matrix=true policy_forensics=true\n'
