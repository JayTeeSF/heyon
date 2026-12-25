#!/usr/bin/env sh
# `hey toolchain ...` and `hey link-ll ...` reach the native toolchain owner (hey-toolchain) with their arguments
# unchanged, and a missing toolchain is a refusal (70), never a fall-through to another compiler. The routes run in a
# scratch root whose hey-toolchain is a stand-in that records its argv, so the gate needs no build.
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
WORK="${TOOLCHAIN_ROUTES_WORK:-$ROOT/build/gate-hey-toolchain-routes}"
rm -rf "$WORK"; mkdir -p "$WORK/libexec" "$WORK/bin/subcmds" "$WORK/build"
cp "$ROOT/libexec/heyon-command" "$WORK/libexec/heyon-command"
cp "$ROOT/bin/subcmds/heyon-toolchain" "$WORK/bin/subcmds/heyon-toolchain"
printf '#!/bin/sh\nprintf "toolchain-argv:%%s\\n" "$*"\n' >"$WORK/build/hey-toolchain"
chmod +x "$WORK/libexec/heyon-command" "$WORK/bin/subcmds/heyon-toolchain" "$WORK/build/hey-toolchain"
fail() { echo "gate_hey_toolchain_routes: RED: $*" >&2; exit 1; }
out=$("$WORK/libexec/heyon-command" link-ll app.ll --object a.o -o app) || fail 'hey link-ll did not run the toolchain'
[ "$out" = 'toolchain-argv:link-ll app.ll --object a.o -o app' ] || fail "hey link-ll forwarded '$out'"
out=$("$WORK/libexec/heyon-command" toolchain --link-inputs) || fail 'hey toolchain did not run the toolchain'
[ "$out" = 'toolchain-argv:toolchain --link-inputs' ] || fail "hey toolchain forwarded '$out'"
# RED control: with no toolchain the route refuses with 70 and names the missing tool.
rm "$WORK/build/hey-toolchain"
set +e; err=$("$WORK/libexec/heyon-command" link-ll app.ll -o app 2>&1); rc=$?; set -e
[ "$rc" = 70 ] || fail "a missing toolchain exited $rc, expected 70"
case "$err" in *'hey-toolchain: the native toolchain tool is missing'*) ;; *) fail "a missing toolchain said '$err'" ;; esac
echo 'gate_hey_toolchain_routes: PASS'
