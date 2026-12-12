#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT HUP INT TERM
source="$ROOT/test/fixtures/compiler/string_relational_llvm.jyt"
expected="$work/expected"
printf 'false\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\n' > "$expected"

# stage0 lane retired: stage 0 deleted (the native-C `heyc stage0-build` lane). The product answers the pinned
# transcript. RED: any difference from $expected.
[ -x "$ROOT/build/jyt-selfc" ] || { echo 'string_relational_llvm: build/jyt-selfc is missing (run make build/jyt-selfc)' >&2; exit 1; }
"$ROOT/build/jyt-selfc" "$source" -o "$work/llvm" >/dev/null
"$work/llvm" > "$work/llvm.out"
cmp "$expected" "$work/llvm.out"

if grep -F 'native-c-fallback' "$ROOT/tools/jyt_run.jyt" >/dev/null
then
  echo 'source runner still contains native-C fallback' >&2
  exit 1
fi

printf 'string relational LLVM regression ok llvm=true source_runner_llvm_only=true\n'
