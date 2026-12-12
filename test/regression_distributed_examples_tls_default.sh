#!/usr/bin/env sh
# DISTRIBUTED-EXAMPLES-TLS-DEFAULT.
#
# THE INVARIANT THIS GATE PINS:
#
#   A distributed example that accepts a transport mode DEFAULTS TO TLS. Plaintext is reachable only
#   by naming it. No example acquires an unencrypted transport because of the order it was written in.
#
# WHY IT EXISTS. 01 and 04 defaulted to 'tls' while 05 and 06 defaulted to 'tcp' -- the same public
# example family teaching two different things, decided by nothing but authorship date. Combined with
# the seam defect fixed in 6d8cc2de6 (any spelling that was not exactly 'tls' selected plaintext
# SILENTLY, so establish_listen('TLS', ...) returned a live plaintext listener), a reader copying an
# example had two independent ways to end up unencrypted while believing otherwise.
#
# THE RULE. Secure by default; plaintext opt-in. The runtime half of this is already enforced --
# DistTransport refuses an unrecognised mode instead of falling back (test/minispec/
# dist_transport_mode_spec.jyt). This gate is the SOURCE half: it keeps the examples teaching the
# same rule the transport enforces.
#
# 02 and 03 are deliberately NOT in scope: they take no mode parameter at all, use the documented
# DistTransport.listen/accept_stream TCP convenience fixtures, and say "plain TCP" in their opening
# two lines. They are honestly labelled dev fixtures, not examples that look secure and are not.
# If either ever grows a transport mode, add it here.
set -eu
REPO_ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$REPO_ROOT"

RC=0
red() { printf 'regression_distributed_examples_tls_default: RED: %s\n' "$*" >&2; RC=1; }

FOUND=0
for f in examples/distributed/*.jyt; do
  # Only examples that actually choose a transport mode are in scope.
  grep -qE "^  let mode = '" "$f" || continue
  FOUND=$((FOUND + 1))
  default=$(sed -nE "s/^  let mode = '([a-z]+)'.*/\1/p" "$f" | head -1)
  case "$default" in
    tls) printf '%-42s PASS  default=tls\n' "$(basename "$f")" ;;
    *)   red "$(basename "$f") defaults to '$default'; a public distributed example must default to TLS and require plaintext to be named explicitly" ;;
  esac

  # A TLS default is only meaningful if the example can actually supply credentials. An example that
  # defaults to 'tls' but hands {} to the transport would fail on every run and invite a reader to
  # "fix" it by switching the default back to tcp -- which is precisely the outcome this gate exists
  # to prevent.
  if grep -qE 'DistTransport\.establish_(listen|accept|connect)\(mode' "$f"; then
    grep -qE '(transport_opts|server_tls_opts|client_tls_opts)' "$f" \
      || red "$(basename "$f") passes a mode to DistTransport.establish_* but wires no TLS credentials; its TLS default cannot work"
  fi
done

[ "$FOUND" -ge 4 ] || red "expected at least 4 mode-taking distributed examples, found $FOUND -- did the mode declaration change shape? this gate greps for it and must not silently measure nothing"

[ "$RC" -eq 0 ] || exit 1
printf 'distributed examples tls default ok examples_with_mode=%s plaintext_default=0\n' "$FOUND"
