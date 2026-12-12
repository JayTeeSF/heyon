#!/usr/bin/env bash
# The worker-pool scaler's default policy is a pure function of a plain context, and the split that made it
# one changed no decision: test/fixtures/native/jobs_scale_policy_driver.c checks each rule and boundary
# from a table, the 5% climb test at its threshold, and the split against a word-for-word copy of the
# function it replaced over generated pool states. The decision ring is absent until enabled, adds one
# status field and changes no other, coalesces, overwrites its oldest record, and replays to the same
# decisions. Needs a C compiler and the runtime sources only.
set -euo pipefail
for v in $(env | sed -n 's/^\(HEY_[A-Z0-9_]*\)=.*/\1/p'); do unset "$v"; done
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
OUT="$(mktemp -d "${TMPDIR:-/tmp}/hey-scale-policy.XXXXXX")"
trap 'rm -rf "$OUT"' EXIT
DL=''
[ "$(uname -s)" != Linux ] || DL='-ldl'
${CC:-cc} -O0 -g -Wall -Wextra -Werror -std=c11 -pthread -Iruntime -DHEY_VERSION='"gate"' -DHEY_RUNTIME_TEST_HOOKS=1 \
  $(bin/subcmds/jayotee-openssl-flags cflags) test/fixtures/native/jobs_scale_policy_driver.c \
  $(bin/subcmds/jayotee-openssl-flags libs) $DL -lm -o "$OUT/probe"

"$OUT/probe" policy
"$OUT/probe" climb
"$OUT/probe" same
"$OUT/probe" ring
echo 'gate_jobs_scale_policy: PASS policy=table climb=threshold same=before-the-split ring=opt-in'
