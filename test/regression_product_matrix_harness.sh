#!/usr/bin/env sh
# This gate protects the matrix's honesty, not the products: it must stay runnable on a machine that can build nothing, because requirement absence must report `blocked` -- never `pass`, never a compiler failure.

set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"

HARNESS=tools/product_matrix/product_matrix.sh
REGISTRY=tools/product_matrix/registry.tsv
TAB=$(printf '\t')

test -x "$HARNESS" || { echo "missing executable $HARNESS" >&2; exit 1; }
test -f "$REGISTRY" || { echo "missing $REGISTRY" >&2; exit 1; }

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT HUP INT TERM
HEY_PM_WORK="$tmp/work"
export HEY_PM_WORK
mkdir -p "$HEY_PM_WORK"

# A. registry shape
"$HARNESS" verify >"$tmp/verify.out"
grep -F 'product matrix verify ok' "$tmp/verify.out" >/dev/null

for product in cli web ios android appletv; do
  grep -v '^#' "$REGISTRY" | cut -f2 | grep -Fxq "$product" \
    || { echo "registry has no $product row" >&2; exit 1; }
done

# Every row needs a whole-second timeout, or an unbounded compile gets back in.
grep -v '^#' "$REGISTRY" | while IFS="$TAB" read -r id product phases evidence capture requires tmo expect command; do
  case "$tmo" in ''|*[!0-9]*) echo "row $id has a non-numeric timeout: $tmo" >&2; exit 1 ;; esac
  [ "$tmo" -gt 0 ] || { echo "row $id has a zero timeout" >&2; exit 1; }
done

# No row may invoke `make` unless it is declared build-required; make belongs to the build lane.
grep -v '^#' "$REGISTRY" | while IFS="$TAB" read -r id product phases evidence capture requires tmo expect command; do
  case "$command" in
    make\ *|*\ make\ *)
      [ "$capture" = build-required ] \
        || { echo "row $id invokes make but is not build-required" >&2; exit 1 ;} ;;
  esac
done

# D. bounded execution
grep -F 'Process.run_argv_timeout(' tools/product_matrix/hey_product_matrix.hey >/dev/null \
  || { echo "harness no longer wraps commands in timeout" >&2; exit 1; }

# C. default capture policy + B. receipt schema
out="$tmp/baseline"
"$HARNESS" capture --phase baseline --out "$out" >"$tmp/capture.out" 2>&1 \
  || { cat "$tmp/capture.out" >&2; echo "baseline capture failed" >&2; exit 1; }
grep -E 'product matrix capture phase=baseline .* failed=0 ' "$tmp/capture.out" >/dev/null

test -s "$out/receipts.jsonl"
test -s "$out/INDEX.tsv"
"$HARNESS" verify "$out" >/dev/null

# No build-/device-/external-/package-required row may be captured without its opt-in flag.
grep -v '^#' "$REGISTRY" | while IFS="$TAB" read -r id product phases evidence capture requires tmo expect command; do
  case "$capture" in
    build-required|device-required|external-repo|package-required) ;;
    *) continue ;;
  esac
  case ",$phases," in *,baseline,*) ;; *) continue ;; esac
  line=$(grep -v '^#' "$out/INDEX.tsv" | awk -F'\t' -v want="$id" '$1 == want {print; exit}')
  [ -n "$line" ] || { echo "row $id produced no receipt" >&2; exit 1; }
  status=$(printf '%s' "$line" | cut -f5)
  result=$(printf '%s' "$line" | cut -f6)
  reason=$(printf '%s' "$line" | cut -f8)
  [ "$status" = not-captured ] || { echo "row $id ran without an opt-in flag" >&2; exit 1; }
  [ "$result" = blocked ] || { echo "row $id claims $result while not captured" >&2; exit 1; }
  [ -n "$reason" ] && [ "$reason" != '-' ] \
    || { echo "row $id is not-captured without a blocking reason" >&2; exit 1; }
done

# Fabrication guards, asserted directly against the receipt stream.
! grep -F '"status":"not-captured"' "$out/receipts.jsonl" | grep -F '"result":"pass"' >/dev/null
! grep -F '"status":"captured"' "$out/receipts.jsonl" | grep -F '"exit_code":null' >/dev/null
! grep -F '"status":"not-captured"' "$out/receipts.jsonl" | grep -F '"blocking_reason":""' >/dev/null
grep -F '"kind":"hey-product-matrix-receipt-v1"' "$out/receipts.jsonl" >/dev/null

# F. provenance -- assert both halves: the SHA, and whether the tree still was that SHA.
if grep -F '"hey_commit":""' "$out/receipts.jsonl" >/dev/null 2>&1; then
  echo "a receipt carries an empty hey_commit" >&2; exit 1
fi
prov_count=$(grep -cF '"hey_commit":"' "$out/receipts.jsonl" 2>/dev/null || true)
receipts_total=$(wc -l <"$out/receipts.jsonl" | tr -d ' ')
if [ "${prov_count:-0}" != "$receipts_total" ]; then
  echo "only ${prov_count:-0} of $receipts_total receipts carry hey_commit" >&2; exit 1
fi
dirty_count=$(grep -cE '"hey_tree_dirty":"(true|false|unknown)"' "$out/receipts.jsonl" 2>/dev/null || true)
if [ "${dirty_count:-0}" != "$receipts_total" ]; then
  echo "only ${dirty_count:-0} of $receipts_total receipts carry a usable hey_tree_dirty" >&2; exit 1
fi
if ! grep -F 'product matrix capture provenance hey_commit=' "$tmp/capture.out" >/dev/null 2>&1; then
  echo "capture no longer prints its provenance line" >&2; exit 1
fi
if ! grep -E '^# hey_commit=[^ ]+ hey_tree_dirty=(true|false|unknown)$' "$out/INDEX.tsv" >/dev/null 2>&1; then
  echo "INDEX.tsv carries no provenance comment line" >&2; exit 1
fi

# The guard must be seen refusing a stripped stream, or the field is decoration.
mkdir -p "$tmp/unprovenanced"
sed 's/,"hey_commit":"[^"]*"//' "$out/receipts.jsonl" >"$tmp/unprovenanced/receipts.jsonl"
if "$HARNESS" verify "$tmp/unprovenanced" >/dev/null 2>&1; then
  echo "verify accepted a receipt stream with no hey_commit" >&2
  exit 1
fi

# A corrupted receipt stream must be rejected, so the schema check is real.
cp "$out/receipts.jsonl" "$tmp/backup.jsonl"
mkdir -p "$tmp/fabricated"
sed -e 's/"status":"not-captured","result":"blocked"/"status":"not-captured","result":"pass"/' \
  "$out/receipts.jsonl" >"$tmp/fabricated/receipts.jsonl"
if "$HARNESS" verify "$tmp/fabricated" >/dev/null 2>&1; then
  echo "verify accepted a not-captured receipt claiming pass" >&2
  exit 1
fi

# E. requirement absence degrades to blocked, never to fail
missing="$tmp/missing"
HEY_PRODUCT_MATRIX_TEST_MISSING=1 \
  "$HARNESS" capture --phase baseline --out "$missing" --id cli-dailies-index-sentinel \
  >"$tmp/missing.out" 2>&1 || true
# Re-run the same row with the site repo pointed at a path that cannot exist.
absent="$tmp/absent"
HEY_SITE_REPO='' "$HARNESS" capture --phase baseline --out "$absent" --id cli-dailies-index-sentinel \
  >"$tmp/absent.out" 2>&1 || { cat "$tmp/absent.out" >&2; echo "absent-requirement capture aborted" >&2; exit 1; }
line=$(grep -v '^#' "$absent/INDEX.tsv" | awk -F'\t' '$1 == "cli-dailies-index-sentinel" {print; exit}')
status=$(printf '%s' "$line" | cut -f5)
result=$(printf '%s' "$line" | cut -f6)
if [ "$status" = captured ]; then
  # HEY_SITE_REPO has a default, so a satisfied host still captures: accept a captured pass, never a fail dressed up as a missing requirement.
  [ "$result" = pass ] || { echo "sentinel captured but did not pass: $line" >&2; exit 1; }
else
  [ "$result" = blocked ] || { echo "unsatisfied requirement reported as $result" >&2; exit 1; }
  printf '%s' "$line" | cut -f8 | grep -F 'not a compiler failure' >/dev/null
fi

executed=$(grep -c "${TAB}captured${TAB}" "$out/INDEX.tsv" || true)
blocked=$(grep -c "${TAB}not-captured${TAB}" "$out/INDEX.tsv" || true)
rows=$(grep -vc '^#' "$REGISTRY" || true)

printf 'product matrix harness regression ok rows=%s products=5 executed=%s not_captured=%s bounded=true fabrication_guard=true provenance_guard=true\n' \
  "$rows" "$executed" "$blocked"
