#!/usr/bin/env sh
# =====================================================================================================
# THE DIFFERENTIAL CORPUS GATE -- one mechanism for every "the two lanes disagree" bug
# =====================================================================================================
# Every program in test/fixtures/differential/ runs through the interpreter (`bin/jayotee f.jyt`) and the
# compiled lane (`bin/jayotee build`, the product), and the two must agree: same stdout, and both succeed or both fail. Where
# the interpreter itself is wrong, a `<name>.expected` file holds the answer the language requires, and BOTH
# (Before stage 0 was deleted the compiled lane was `bin/heyc build`.)
# A program both lanes must refuse has a `<name>.refuses` file: a line `interpreter<TAB>text` and a line
# `compiled<TAB>text`; it is SAME only when the interpreter fails with output containing the first text and the
# compiled lane's build fails with a log containing the second, and WRONG otherwise.
#
# A .stderr file (empty) makes stderr part of the answer: the compiled lane runs with JYT_RC_ASSERT=1 and both lanes'
# stderr must be identical, so a program's `warn` output is compared and a reference-count violation is DIFF.
# A .leak file additionally requests exact allocation accounting of the product's LLVM output.
# Each program ends in SAME, DIFF (both ran, different answers -- wrong code), REFUSED (the
# compiled lane would not build it), or WRONG (a lane disagrees with <name>.expected). Programs that do not end in
# SAME must be listed in test/fixtures/differential/known.tsv with the ROOT CAUSE they are evidence of;
# LEAK means a correct-answer program left growing outstanding allocations:
#   R1  HIR is built from expression strings, not the token tree (interpolation, operators, precedence)
#   R2  uses are names, not binding ids (shadowing, rename-by-text)
#   R3  types, dispatch or representation chosen from spelling instead of a resolved identity or type
#   R4  ownership decided from emitted IR text
#   R5  the runtime re-decides at run time what the compiler knew
#   R6  a raw String is a C string without its length, so embedded NUL is refused or cut (SDS runbook Phase 3)
# (Syntactic shortcut differential corpus.)
#
# The table is a ratchet in both directions: a program that newly diverges fails the gate, and a listed program
# that now passes ALSO fails it until its row is deleted -- so the table always says exactly what is still
# broken, and the per-root-cause counts printed at the end measure the root-cause work. Adding a case is one
# .jyt file (plus a row if it is a known divergence), never a new spec.
#
# Programs that live elsewhere join the corpus by path, one per line, in $CORPUS/members.txt; a program's
# name is its basename, so names must be unique across the directory and the list.
#
# Usage: test/gate_differential_corpus.sh [--record]   (--record prints the observed table instead of judging)
set -eu
REPO_ROOT="${HEY_REPO_ROOT:-$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)}"
cd "$REPO_ROOT"
. ./libexec/htgz-env.sh
REPO_ROOT="$HTGZ_ROOT"

CORPUS="${DIFF_CORPUS:-$REPO_ROOT/test/fixtures/differential}"
KNOWN="$CORPUS/known.tsv"
WORK="${BUILD_DIR:-$REPO_ROOT/build}/gate-differential-corpus"
rm -rf "$WORK"; mkdir -p "$WORK"
RECORD=0; [ "${1:-}" = --record ] && RECORD=1

fail() { printf 'differential-corpus: FAIL %s\n' "$1" >&2; exit 1; }
[ -d "$CORPUS" ] || fail "no corpus at $CORPUS"
# A missing product compiler is a failure, never a skip.
[ -x "$REPO_ROOT/build/jyt-selfc" ] || fail "build/jyt-selfc is missing (run make build/jyt-selfc)"

# One program -> its state, with evidence files in $WORK/<name>.{interp,compiled,build}.log
run_one() {
  src="$1"; name=$(basename "$src" .jyt)
  if JYT_RUN_CACHE_DIR="$WORK/run-cache-$name" timeout 120 bin/jayotee "$src" > "$WORK/$name.interp" 2> "$WORK/$name.interp.err"; then irc=0; else irc=1; fi
  if [ -f "$CORPUS/$name.refuses" ]; then
    # Both lanes must refuse, each with the refusal its row names: the interpreter stops with a failure, the
    # compiled lane will not build the program.
    imsg=$(sed -n 's/^interpreter	//p' "$CORPUS/$name.refuses"); cmsg=$(sed -n 's/^compiled	//p' "$CORPUS/$name.refuses")
    [ -n "$imsg" ] && [ -n "$cmsg" ] || { echo WRONG; return; }
    if timeout 300 bin/jayotee build "$src" -o "$WORK/$name.bin" > "$WORK/$name.build.log" 2>&1; then echo WRONG; return; fi
    if [ "$irc" = 1 ] && cat "$WORK/$name.interp" "$WORK/$name.interp.err" | grep -F -- "$imsg" >/dev/null \
       && grep -F -- "$cmsg" "$WORK/$name.build.log" >/dev/null; then echo SAME; else echo WRONG; fi
    return
  fi
  if ! timeout 300 bin/jayotee build --keep-ir "$src" -o "$WORK/$name.bin" > "$WORK/$name.build.log" 2>&1; then
    echo REFUSED; return
  fi
  stderr_compared=0; [ -f "$CORPUS/$name.stderr" ] && stderr_compared=1
  if [ "$stderr_compared" = 1 ]; then
    if JYT_RC_ASSERT=1 timeout 120 "$WORK/$name.bin" > "$WORK/$name.compiled" 2> "$WORK/$name.compiled.err"; then crc=0; else crc=1; fi
  elif timeout 120 "$WORK/$name.bin" > "$WORK/$name.compiled" 2> "$WORK/$name.compiled.err"; then crc=0; else crc=1; fi
  if [ -f "$CORPUS/$name.expected" ]; then
    if cmp -s "$WORK/$name.interp" "$CORPUS/$name.expected" && cmp -s "$WORK/$name.compiled" "$CORPUS/$name.expected" \
       && [ "$irc" = 0 ] && [ "$crc" = 0 ]; then state=SAME; else state=WRONG; fi
  else
    if cmp -s "$WORK/$name.interp" "$WORK/$name.compiled" && [ "$irc" = "$crc" ]; then state=SAME; else state=DIFF; fi
    if [ "$state" = SAME ] && [ "$stderr_compared" = 1 ] && ! cmp -s "$WORK/$name.interp.err" "$WORK/$name.compiled.err"; then state=DIFF; fi
  fi
  if [ "$state" = SAME ] && [ -f "$CORPUS/$name.leak" ]; then
    if ! ruby test/check_differential_leaks.rb "$WORK" "$name" "$CORPUS/$name.leak" > "$WORK/$name.leak-check.log" 2>&1; then
      state=LEAK
    fi
  fi
  echo "$state"
}

: > "$WORK/observed.tsv"
MEMBERS="$CORPUS/members.txt"
programs() { ls "$CORPUS"/*.jyt; [ ! -f "$MEMBERS" ] || grep -v '^#' "$MEMBERS"; }
dup=$(programs | xargs -n1 basename | sort | uniq -d)
[ -z "$dup" ] || fail "duplicate corpus program names: $dup"
ruby test/check_differential_leaks.rb --prepare "$WORK"
DIFF_JOBS="${HEY_DIFF_JOBS:-${JYT_BUILD_JOBS:-16}}"
case "$DIFF_JOBS" in ''|*[!0-9]*|0) DIFF_JOBS=16 ;; esac
mkdir -p "$WORK/rows"
idx=0
active=0
for src in $(programs); do
  [ -f "$src" ] || fail "corpus member is missing: $src"
  idx=$((idx + 1))
  row_file=$(printf '%s/rows/%05d.tsv' "$WORK" "$idx")
  (
    name=$(basename "$src" .jyt)
    printf '%s\t%s\n' "$name" "$(run_one "$src")" > "$row_file"
  ) &
  active=$((active + 1))
  if [ "$active" -ge "$DIFF_JOBS" ]; then
    wait
    active=0
  fi
done
wait
cat "$WORK"/rows/*.tsv > "$WORK/observed.tsv"

if [ "$RECORD" = 1 ]; then
  printf '# name\tstate\troot_cause\tnote\n'
  while IFS="$(printf '\t')" read -r name state; do
    [ "$state" = SAME ] && continue
    row=$(grep "^$name	" "$KNOWN" 2>/dev/null | head -1 || true)
    cause=$(printf '%s' "$row" | cut -f3); note=$(printf '%s' "$row" | cut -f4)
    printf '%s\t%s\t%s\t%s\n' "$name" "$state" "${cause:-?}" "$note"
  done < "$WORK/observed.tsv"
  exit 0
fi

[ -f "$KNOWN" ] || fail "no known-divergence table at $KNOWN (run with --record to draft one)"
errors=0
while IFS="$(printf '\t')" read -r name state; do
  row=$(grep "^$name	" "$KNOWN" | head -1 || true)
  want=$(printf '%s' "$row" | cut -f2)
  if [ -z "$row" ] && [ "$state" != SAME ]; then
    printf 'differential-corpus: NEW %s %s -- see %s/%s.*\n' "$state" "$name" "$WORK" "$name" >&2; errors=$((errors + 1))
  elif [ -n "$row" ] && [ "$state" = SAME ]; then
    printf 'differential-corpus: FIXED %s -- delete its row from known.tsv\n' "$name" >&2; errors=$((errors + 1))
  elif [ -n "$row" ] && [ "$state" != "$want" ]; then
    printf 'differential-corpus: CHANGED %s %s -> %s -- update its row\n' "$name" "$want" "$state" >&2; errors=$((errors + 1))
  fi
done < "$WORK/observed.tsv"
grep -v '^#' "$KNOWN" | cut -f1 | while read -r name; do
  programs | grep -q "/$name\.hey$" || printf 'differential-corpus: STALE row %s has no program\n' "$name" >&2
done

total=$(wc -l < "$WORK/observed.tsv" | tr -d ' ')
same=$(grep -c '	SAME$' "$WORK/observed.tsv" || true)
printf 'differential-corpus: %s programs, %s agree; still broken by root cause:' "$total" "$same"
for cause in R1 R2 R3 R4 R5 R6; do printf ' %s=%s' "$cause" "$(grep -v '^#' "$KNOWN" | cut -f3 | grep -c "^$cause" || true)"; done
printf '\n'
[ "$errors" = 0 ] || fail "$errors program(s) disagree with known.tsv"
printf 'differential-corpus: GREEN\n'
