#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"

tmp="$(mktemp -d)"
cleanup() { rm -rf "$tmp"; }
trap cleanup EXIT HUP INT TERM

if ! ./bin/jayotee target matrix --verify >"$tmp/matrix.out" 2>"$tmp/matrix.err"
then
  echo 'target matrix command failed' >&2
  test ! -s "$tmp/matrix.out" || { echo '--- stdout ---' >&2; cat "$tmp/matrix.out" >&2; }
  test ! -s "$tmp/matrix.err" || { echo '--- stderr ---' >&2; cat "$tmp/matrix.err" >&2; }
  exit 1
fi

text_out="$(cat "$tmp/matrix.out")"
require_line() {
  needle="$1"
  if ! printf '%s\n' "$text_out" | grep -F "$needle" >/dev/null
  then
    echo "target matrix output missing: $needle" >&2
    cat "$tmp/matrix.out" >&2
    exit 1
  fi
}
require_gate_status() {
  gate="$1"
  allowed="$2"
  line=$(printf '%s\n' "$text_out" | grep -F "gate=$gate status=" | head -1 || true)
  [ -n "$line" ] || { echo "target matrix output missing gate: $gate" >&2; cat "$tmp/matrix.out" >&2; exit 1; }
  status=${line#*status=}
  status=${status%% *}
  case ",$allowed," in
    *",$status,"*) ;;
    *) echo "target matrix gate has unexpected status: gate=$gate status=$status allowed=$allowed" >&2; cat "$tmp/matrix.out" >&2; exit 1 ;;
  esac
}

require_line 'target=linux-x64 product_release=true'
# Host-native product gates may truthfully skip on another OS, and a failed gate is already fatal to `target matrix --verify`, so accepting `skipped` preserves evidence honesty without requiring a Linux SDK on a Darwin host.
require_gate_status 'contained-sdk-closure' 'passed,skipped'
require_line 'target=darwin-arm64 product_release=true'
require_gate_status 'lld-runtime-closure' 'passed,skipped'
require_line 'target=windows-x64 product_release=false'
require_gate_status 'contained-cross-sdk' 'passed'
require_gate_status 'relocated-host-toolchain' 'passed'
require_gate_status 'click-to-run-bundle' 'passed'
require_line 'target_matrix_ok=true'
if printf '%s\n' "$text_out" | grep '^nil$' >/dev/null; then
  echo 'target matrix leaked an internal nil result' >&2
  exit 1
fi

if ! ./bin/jayotee target matrix --json >"$tmp/matrix.json" 2>"$tmp/matrix-json.err"
then
  echo 'target matrix JSON command failed' >&2
  cat "$tmp/matrix-json.err" >&2
  exit 1
fi
json_out="$(cat "$tmp/matrix.json")"
printf '%s\n' "$json_out" | grep '"structural_verification_requested":false' >/dev/null
printf '%s\n' "$json_out" | grep '"product_release":false' >/dev/null
printf '%s\n' "$json_out" | grep '"publication_ready":false' >/dev/null
printf '%s\n' "$json_out" | grep 'structural compilation is not a native receipt' >/dev/null

printf 'target matrix regression ok linux=true darwin=true windows=structural evidence_levels=separate\n'
