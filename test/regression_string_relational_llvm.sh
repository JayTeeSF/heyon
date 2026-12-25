#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT HUP INT TERM
source="$ROOT/test/fixtures/compiler/string_relational_llvm.hey"
expected="$work/expected"
printf 'false\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\n' > "$expected"

# stage0 lane retired: stage 0 deleted (the native-C `heyc stage0-build` lane). The product answers the pinned
# transcript. RED: any difference from $expected.
[ -x "$ROOT/build/hey-selfc" ] || { echo 'string_relational_llvm: build/hey-selfc is missing (run make build/hey-selfc)' >&2; exit 1; }
"$ROOT/build/hey-selfc" "$source" -o "$work/llvm" >/dev/null
"$work/llvm" > "$work/llvm.out"
cmp "$expected" "$work/llvm.out"

if grep -F 'native-c-fallback' "$ROOT/tools/hey_run.hey" >/dev/null
then
  echo 'source runner still contains native-C fallback' >&2
  exit 1
fi

printf 'string relational LLVM regression ok llvm=true source_runner_llvm_only=true\n'
