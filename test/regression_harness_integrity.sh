#!/bin/sh
# Guards the harness itself against three instrument-defect classes: parse death (a guard inside the dying file cannot fire, so the sh -n check must live HERE), non-executable gate scripts (fresh-clone only), and gates that are silent by construction and so produce unattributable zero-byte logs.
set -u
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
fail=0

# --- 1. every harness + regression script must PARSE -------------------------
for f in test/run_release_verify.sh test/run_compiler_contract_verify.sh test/regression_*.sh; do
  [ -f "$f" ] || continue
  if ! sh -n "$f" 2>"/tmp/harness_syntax_err.$$"; then
    echo "PARSE DEATH: $f fails sh -n:" >&2
    sed 's/^/    /' "/tmp/harness_syntax_err.$$" >&2
    fail=1
  fi
done
rm -f "/tmp/harness_syntax_err.$$"

# --- 2. every gate script must be executable ---------------------------------
for f in test/regression_*.sh test/run_release_verify.sh test/run_compiler_contract_verify.sh; do
  [ -f "$f" ] || continue
  if [ ! -x "$f" ]; then
    echo "MODE DEFECT: $f is not executable (fresh-clone spec-1025 class, the 470a put-gate defect)" >&2
    fail=1
  fi
done

# --- 3. minimum voice: a RATCHET -- pre-existing voiceless gates are pinned by name below, a NEW one fails immediately, and a pinned one that gains voice must leave the list in the same commit.
VOICELESS_PINNED="regression_canonical_camelcase_modules.sh
regression_cli_runtime_argv.sh
regression_generation2_scheduler.sh
regression_llvm_first_native_boundary.sh
regression_llvm_fragment_repl.sh
regression_native_frontdoor_full_suite.sh
regression_scheduler_contention_reduction.sh"
for f in test/regression_*.sh; do
  [ -f "$f" ] || continue
  # Deliberately crude: a '>' on the same line disqualifies the line, but stderr '>&2' counts as voice.
  if ! grep -E '^[^#]*\b(echo|printf|say|sayv)\b' "$f" | grep -vE '>[^&]' | grep -q .; then
    base=$(basename "$f")
    if printf '%s\n' "$VOICELESS_PINNED" | grep -qx "$base"; then
      echo "voiceless (pinned, wvoice queue): $base"
    else
      echo "VOICELESS GATE (NEW): $f has no unredirected echo/printf — a red here produces a zero-byte log; give it voice before landing" >&2
      fail=1
    fi
  fi
done

if [ "$fail" -ne 0 ]; then
  echo "FAIL: harness integrity (see defects above)"
  exit 1
fi
echo "PASS: harness integrity — all scripts parse, all executable, none voiceless"
