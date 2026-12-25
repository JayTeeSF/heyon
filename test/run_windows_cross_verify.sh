#!/bin/sh
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
cd "$ROOT"

phase() { printf '\n== Windows cross verification: %s ==\n' "$1"; }
run() { label=$1; shift; phase "$label"; "$@"; }

run 'PE bootstrap' test/regression_windows_pe_bootstrap.sh
run 'platform COFF' test/regression_windows_platform_shim.sh
run 'process COFF' test/regression_windows_process_shim.sh
run 'IOCP COFF' test/regression_windows_iocp_shim.sh
run 'HTTP TLS COFF' test/regression_windows_http_shim.sh
run 'contained cross SDK' test/regression_windows_sdk_package.sh
run 'native receipt contract' test/regression_windows_native_receipt_contract.sh

printf '\nWindows cross verification complete; run bin/hey-windows-native-verify.ps1 on Windows to produce the required promotion receipt.\n'
