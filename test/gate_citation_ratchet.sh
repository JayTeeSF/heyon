#!/usr/bin/env sh
# THE CITATION GATE. Every `path:line` citation in tracked files must resolve to an existing file,
# within range, on non-blank lines, and carry a checkable quote (`path:line` -- `the code`).
# Zero historical baseline rows and zero bare line-number citations are permitted.
#
#   test/gate_citation_ratchet.sh                # strict zero-violation, zero-bare gate
#   test/gate_citation_ratchet.sh --landing      # release landing gate (identical strict zero-baseline check)
#   test/gate_citation_ratchet.sh --relocate [--base REV]
#                                                # follow moved quoted citations found on exactly one line
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
TOOL="tools/check_citations.jyt"
FIXTURES="test/fixtures/citations"
JYT_BIN="$ROOT/build/jayotee"
[ -x "$JYT_BIN" ] || JYT_BIN="$ROOT/bin/jayotee"
[ -x "$JYT_BIN" ] || { echo "citation_ratchet=FAIL missing build/jayotee or bin/jayotee" >&2; exit 1; }

WORK="$(mktemp -d "${TMPDIR:-/tmp}/hey-cite.XXXXXX")"; trap 'rm -rf "$WORK"' EXIT INT TERM

# ---- SELF-TEST: prove the checker still sees each defect, and still clears the non-defects --------
selftest() { # selftest <fixture[.ext]> <field> <expected>   (no extension means .md)
  case "$1" in *.*) fixture="$FIXTURES/$1" ;; *) fixture="$FIXTURES/$1.md" ;; esac
  got=$("$JYT_BIN" "$TOOL" "$fixture" | head -1 | tr ' ' '\n' | sed -n "s/^$2=//p")
  if [ "${got:-missing}" != "$3" ]; then
    echo "citation_ratchet=FAIL instrument self-test: $1 expected $2=$3, got $2=${got:-missing}" >&2
    echo "  The CHECKER changed behaviour, not the tree. See $FIXTURES/README.md before touching a fixture." >&2
    exit 1
  fi
}
selftest good           ok             1
selftest good           token_mismatch 0
selftest blank_target   blank_target   1
selftest out_of_range   out_of_range   1
selftest missing_file   missing_file   1
selftest token_mismatch token_mismatch 1
selftest prose_backtick ok             1
selftest prose_backtick token_mismatch 0
selftest withdrawn_named      withdrawn      1
selftest withdrawn_named      out_of_range   0
selftest withdrawn_second_rot withdrawn      1
selftest withdrawn_second_rot blank_target   1
selftest withdrawn_unnamed    unnamed_marker 1
selftest withdrawn_unnamed    blank_target   1
selftest not_a_citation       not_citation   1
selftest not_a_citation       missing_file   0
selftest bare_new             bare           1
selftest bare_new             ok             1
selftest good                 bare           0
selftest expect_line.jyt           not_citation   1
selftest expect_line.jyt           bare           0
selftest expect_line.jyt           out_of_range   0
selftest expect_line_elsewhere.jyt bare           1
selftest expect_line_elsewhere.jyt out_of_range   1
selftest expect_line_md            bare           1
selftest expect_line_md            out_of_range   1

ruby test/check_citation_relocate.rb > "$WORK/relocate-selftest.log" 2>&1 || {
  echo "citation_ratchet=FAIL instrument self-test: $(tail -1 "$WORK/relocate-selftest.log")" >&2; exit 1; }
if [ "${1:-}" = "--relocate" ]; then
  shift
  "$JYT_BIN" "$TOOL" --relocate "$@"
  exit 0
fi

# ---- STRICT ZERO-VIOLATION & ZERO-BARE CHECK -----------------------------------------------------
"$JYT_BIN" "$TOOL" --baseline > "$WORK/now.tsv"
"$JYT_BIN" "$TOOL" --bare > "$WORK/bare_now.tsv"

if [ -s "$WORK/now.tsv" ]; then
  while IFS="$(printf '\t')" read -r kind src cited n; do
    [ -n "${kind:-}" ] || continue
    echo "citation_ratchet: $src cites $cited -- $kind ($n)" >&2
  done < "$WORK/now.tsv"
  echo "citation_ratchet=FAIL a citation points at something that is no longer there." >&2
  echo "  If an edit only MOVED the quoted code: test/gate_citation_ratchet.sh --relocate." >&2
  echo "  Re-derive it and QUOTE what it points at: \`path:line\` -- \`the code\`, or cite a function/target NAME." >&2
  exit 1
fi

if [ -s "$WORK/bare_now.tsv" ]; then
  while IFS="$(printf '\t')" read -r src cited n; do
    [ -n "${src:-}" ] || continue
    echo "citation_ratchet: $src cites $cited bare ($n, allowed 0)" >&2
  done < "$WORK/bare_now.tsv"
  echo "citation_ratchet=FAIL bare \`path:N\` citation found. Write NAME plus QUOTE -- \`path:N\` -- \`the code\` -- or cite a function or target NAME." >&2
  exit 1
fi

echo "citation_ratchet=PASS $("$JYT_BIN" "$TOOL" --quiet) bare_allowlist=0 rows (target 0)"
