#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
OUT="build/regression-actor-local-loop-dominance"
rm -rf "$OUT" "$OUT.ll"
./bin/jayotee build --keep-ir test/fixtures/compiler/actor_local_loop_dominance.jyt -o "$OUT" >/dev/null
awk '
  /^define .* @(__hey_program_main|hey_actor_turn_)/ { in_fn = 1; first_block = 0; bad_alloca = 0; next }
  in_fn && /^}/ { in_fn = 0; next }
  in_fn && /^[[:alnum:]_.]+:$/ && first_block == 0 { first_block = NR; next }
  in_fn && first_block > 0 && /= alloca / { bad_alloca = 1 }
  END { exit bad_alloca }
' "$OUT.ll"
output="$($OUT)"
test "$output" = 'ok'
printf 'actor loop-local dominance regression ok\n'
