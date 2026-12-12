#!/usr/bin/env sh
# Drift detector for bin/lib/jyt-version-lib: the Hey tool is the only version ANSWERER once build/jayotee exists and the shell parser is a fragile twin, so this falsifies hey_version_check by re-quoting stdlib/Version.jyt's current() with double quotes in an ISOLATED scratch checkout (valid Hey, but invisible to the shell fallback's single-quote pattern) and requires it to go red, then green again on restore.
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
. "$ROOT/bin/lib/jyt-version-lib"

GREEN_LOG="$(mktemp "${TMPDIR:-/tmp}/hvc-green.XXXXXX")"
trap 'rm -f "$GREEN_LOG"' EXIT INT TERM

if ! hey_version_check "$ROOT" >"$GREEN_LOG" 2>&1; then
  echo "regression_version_lib_checker: hey_version_check unexpectedly failed on the real repo:" >&2
  cat "$GREEN_LOG" >&2
  exit 1
fi
if ! grep -Eq 'OK -|bootstrap window' "$GREEN_LOG"; then
  echo "regression_version_lib_checker: green receipt missing expected text:" >&2
  cat "$GREEN_LOG" >&2
  exit 1
fi

if [ ! -x "$ROOT/build/jayotee" ]; then
  echo "regression_version_lib_checker ok green=true falsify=skipped(bootstrap_window) restore=skipped"
  exit 0
fi

SCRATCH="$(mktemp -d "${TMPDIR:-/tmp}/hvc-scratch.XXXXXX")"
trap 'rm -rf "$SCRATCH" "$GREEN_LOG"' EXIT INT TERM
mkdir -p "$SCRATCH/build" "$SCRATCH/tools"
cp -R "$ROOT/stdlib" "$SCRATCH/stdlib"
cp "$ROOT/tools/jyt_version_cli.jyt" "$SCRATCH/tools/jyt_version_cli.jyt"
ln -s "$ROOT/build/jayotee" "$SCRATCH/build/jayotee"

# Sanity: the freshly-copied scratch tree must itself agree before corruption, otherwise a mismatch below would prove nothing about the checker.
PRECHECK_LOG="$(mktemp "${TMPDIR:-/tmp}/hvc-pre.XXXXXX")"
if ! hey_version_check "$SCRATCH" >"$PRECHECK_LOG" 2>&1; then
  echo "regression_version_lib_checker: scratch harness itself is broken before corruption:" >&2
  cat "$PRECHECK_LOG" >&2
  rm -f "$PRECHECK_LOG"
  exit 1
fi
rm -f "$PRECHECK_LOG"

orig_value="$(hey_version_current_fallback "$SCRATCH")"
if [ -z "$orig_value" ]; then
  echo "regression_version_lib_checker: could not read a current() value out of the scratch stdlib to corrupt" >&2
  exit 1
fi
cp "$SCRATCH/stdlib/Version.jyt" "$SCRATCH/stdlib/Version.jyt.orig"
sed -i.bak "s/return '$orig_value'/return \"$orig_value\"/" "$SCRATCH/stdlib/Version.jyt"
if cmp -s "$SCRATCH/stdlib/Version.jyt.orig" "$SCRATCH/stdlib/Version.jyt"; then
  echo "regression_version_lib_checker: corruption step was a no-op (pattern not found), cannot falsify" >&2
  exit 1
fi

MISMATCH_LOG="$(mktemp "${TMPDIR:-/tmp}/hvc-mismatch.XXXXXX")"
if hey_version_check "$SCRATCH" >"$MISMATCH_LOG" 2>&1; then
  echo "regression_version_lib_checker: FALSIFICATION FAILED - checker stayed green after the shell twin was made to drift:" >&2
  cat "$MISMATCH_LOG" >&2
  rm -f "$MISMATCH_LOG"
  exit 1
fi
if ! grep -q 'MISMATCH' "$MISMATCH_LOG"; then
  echo "regression_version_lib_checker: checker failed for the wrong reason (expected MISMATCH):" >&2
  cat "$MISMATCH_LOG" >&2
  rm -f "$MISMATCH_LOG"
  exit 1
fi
rm -f "$MISMATCH_LOG"

# Restore and reverify green: proves the mismatch was caused by the corruption, not by something wrong with the scratch harness itself.
mv "$SCRATCH/stdlib/Version.jyt.bak" "$SCRATCH/stdlib/Version.jyt"
RESTORE_LOG="$(mktemp "${TMPDIR:-/tmp}/hvc-restore.XXXXXX")"
if ! hey_version_check "$SCRATCH" >"$RESTORE_LOG" 2>&1; then
  echo "regression_version_lib_checker: checker did not go green again after restoring the shell twin:" >&2
  cat "$RESTORE_LOG" >&2
  rm -f "$RESTORE_LOG"
  exit 1
fi
rm -f "$RESTORE_LOG"

echo "regression_version_lib_checker ok green=true falsify=caught restore=green"
