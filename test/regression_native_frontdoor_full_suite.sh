#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
./bin/jayotee test specs/language/335_actor_refs_and_object_arrays.jyt | grep 'PASS: actor refs and object arrays' >/dev/null
./bin/jayotee test --all >/tmp/hey-frontdoor-full-suite.out
printf '%s\n' "$(grep 'heyc spec specs/language/335_actor_refs_and_object_arrays.jyt' /tmp/hey-frontdoor-full-suite.out)" >/dev/null
grep '^ok$' /tmp/hey-frontdoor-full-suite.out >/dev/null
