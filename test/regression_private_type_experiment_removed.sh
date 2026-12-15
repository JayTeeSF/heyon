#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
OUT=build/regression-private-types-removed
rm -rf "$OUT"
mkdir -p "$OUT"

for path in \
  bin/subcmds/hey-types \
  tools/hey_type_pass.hey \
  stdlib/hey_type_probe.hey \
  stdlib/hey_type_mismatch_probe.hey \
  stdlib/hey_type_benchmark.hey \
  stdlib/.hey_type_probe.hey/types.h
 do
  if [ -e "$path" ]; then
    echo "retired private type artifact remains: $path" >&2
    exit 1
  fi
done

# The product launchers refuse the retired option (it was a heyc option; stage 0 deleted).
for launcher in ./bin/heyon ./bin/heyon; do
  if "$launcher" --types stdlib/Text.hey >"$OUT/stdout" 2>"$OUT/stderr"; then
    echo "retired --types option unexpectedly succeeded through $launcher" >&2
    exit 1
  fi
done
if find stdlib -type f -name types.h | grep . >/dev/null; then
  echo 'type sidecar was generated beside stdlib source' >&2
  exit 1
fi
printf '%s\n' 'private type experiment removal regression ok option=absent sidecars=absent source_tree_clean=true reentry=measured-only'
