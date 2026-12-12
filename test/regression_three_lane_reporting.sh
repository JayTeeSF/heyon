#!/usr/bin/env bash
# Reporting must retain every row and literal compiler diagnostic, including LLVM % identifiers.
set -eu
root="$(cd "$(dirname "$0")/.." && pwd)"
work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT
mkdir -p "$work/test/lib" "$work/bin" "$work/fixtures" "$work/libexec"
cp "$root/test/gate_stdlib_three_lanes.sh" "$work/test/"
: > "$work/libexec/htgz-env.sh"
for name in Percent Backslash Following; do : > "$work/fixtures/$name.jyt"; done
printf 'Percent\tred-llvm\nBackslash\tred-llvm\nFollowing\tred-llvm\n' > "$work/fixtures/expectations.tsv"
# Compilation is the external boundary: no compiler build is needed to exercise the actual table/report code.
# The product lane is `bin/jayotee build`; the reference lane is `bin/jayotee FILE` (and `bin/jayotee test FILE`).
# stage0 lane retired: stage 0 deleted.
cat > "$work/bin/jayotee" <<'COMPILER'
#!/usr/bin/env bash
case "$1" in
  build)
    case "$*" in
      *Percent.jyt*) printf '%s\n' 'error: LLVM value %2 at 100%';;
      *Backslash.jyt*) printf '%s\n' 'error: literal \c and \n survive';;
      *) printf '%s\n' 'error: final diagnostic';;
    esac
    exit 1;;
  test) printf '%s\n' reference;;
  *.jyt) printf '%s\n' reference;;
  *) echo "unexpected hey $1" >&2; exit 2;;
esac
COMPILER
chmod +x "$work/bin/jayotee"
set +e
HEY_LANES_DIR=fixtures HEY_STDLIB_LANES_PORT=49999 bash "$work/test/gate_stdlib_three_lanes.sh" \
  Percent Backslash Following Missing > "$work/report" 2> "$work/stderr"
rc=$?
set -e
fail() { cat "$work/report" "$work/stderr" >&2; echo "FAIL: $*" >&2; exit 1; }
[ "$rc" -eq 1 ] || fail "missing fixture must keep exit 1, got $rc"
awk -F '\t' 'NR > 1 { if (NF != 6) exit 1; count++ } END { if (count != 4) exit 1 }' "$work/report" \
  || fail 'expected four complete six-column rows'
grep -F 'LLVM value %2 at 100%' "$work/report" >/dev/null || fail 'percent diagnostic was changed'
grep -F 'literal \c and \n survive' "$work/report" >/dev/null || fail 'backslash diagnostic was changed'
awk -F '\t' '$1 == "Following" && $3 == "red-llvm" && $5 == "ok" {found=1} END {exit !found}' "$work/report" \
  || fail 'row after diagnostics is missing'
grep -F '4 modules, 1 SKIPPED by the HARNESS' "$work/stderr" >/dev/null || fail 'summary counts are incomplete'
if grep -F 'printf:' "$work/stderr" >/dev/null; then fail 'diagnostic was interpreted as a printf format'; fi
HEY_LANES_DIR=fixtures HEY_STDLIB_LANES_PORT=49999 bash "$work/test/gate_stdlib_three_lanes.sh" \
  Percent Backslash Following > "$work/report" 2> "$work/stderr" || fail 'expected red cells must still pass'
grep -F 'PASS (3 modules measured, 3 red as expected;' "$work/report" >/dev/null || fail 'passing summary count is incomplete'
grep -F 'stage0 lane retired: stage 0 deleted' "$work/report" >/dev/null || fail 'the retired stage0 lane is not recorded'
# RED control 1: an expectation in the retired stage0 vocabulary is STALE, never read as green or red-llvm.
printf 'Percent\tred-both\n' > "$work/fixtures/expectations.tsv"
if HEY_LANES_DIR=fixtures HEY_STDLIB_LANES_PORT=49999 bash "$work/test/gate_stdlib_three_lanes.sh" Percent > "$work/report" 2> "$work/stderr"; then
  fail 'a red-both expectation was accepted'
fi
awk -F '\t' '$1 == "Percent" && $5 == "STALE" {found=1} END {exit !found}' "$work/report" || fail 'red-both was not reported STALE'
echo 'PASS: three-lane reporting preserves percent/backslash diagnostics, later rows, counts, and exit status'
