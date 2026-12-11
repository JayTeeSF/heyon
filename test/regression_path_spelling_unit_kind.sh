#!/usr/bin/env sh
# Path spellings of one file share ONE parser-cache entry, so whichever spelling populates it first decides the other's fate: assert BOTH cache orders, and assert BYTE-IDENTICAL HIR rather than merely "both say application".
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
cd "$ROOT"

SELFC="$ROOT/build/hey-selfc"
test -x "$SELFC"

OUT=$(mktemp -d)
trap 'rm -rf "$OUT"' EXIT HUP INT TERM

mkdir -p "$OUT/project/probes"
cat > "$OUT/project/probes/p.hey" <<'EOF'
program
  says 'spelling-token'
end
EOF

emit() {
  order=$1
  spelling=$2
  label=$3
  ( cd "$OUT/project" && env \
      HEY_ROOT="$ROOT" \
      HEY_STDLIB_PATH="$ROOT/stdlib" \
      HEY_COMPILER_BUILD_DIR="$ROOT/build" \
      HEY_PARSER_CACHE_DIR="$OUT/parser-$order" \
      "$SELFC" --emit-hir "$spelling" --sidecar-dir "$OUT/sidecars-$order-$label" \
      -o "$OUT/$order-$label.hir" ) > "$OUT/$order-$label.log" 2>&1
}

assert_application() {
  hir=$1
  what=$2
  if ! grep -q '^unit application$' "$hir"; then
    echo "$what: expected 'unit application', got:" >&2
    sed -n '1,4p' "$hir" >&2
    exit 1
  fi
  if ! grep -q '^entry main() -> Int$' "$hir"; then
    echo "$what: emitted HIR has no entry main()" >&2
    exit 1
  fi
}

# Order A: the `./` spelling populates the shared parser cache first.
mkdir -p "$OUT/parser-a"
emit a "./probes/p.hey" dot
emit a "probes/p.hey"   bare
assert_application "$OUT/a-dot.hir"  "dot-first / dot"
assert_application "$OUT/a-bare.hir" "dot-first / bare"

# Order B: the bare spelling populates it first -- flipping WHICH spelling breaks is the signature of the cache-order defect.
mkdir -p "$OUT/parser-b"
emit b "probes/p.hey"   bare
emit b "./probes/p.hey" dot
assert_application "$OUT/b-bare.hir" "bare-first / bare"
assert_application "$OUT/b-dot.hir"  "bare-first / dot"

# Deeper `/./` and `/../` spellings of the same file must agree too.
mkdir -p "$OUT/parser-c"
emit c "probes/./p.hey"        dotmid
emit c "probes/../probes/p.hey" dotdot
assert_application "$OUT/c-dotmid.hir" "embedded ./"
assert_application "$OUT/c-dotdot.hir" "embedded ../"

# Every spelling must produce BYTE-IDENTICAL HIR: one file is one semantic unit no matter how it was named.
cmp "$OUT/a-dot.hir" "$OUT/a-bare.hir"
cmp "$OUT/a-dot.hir" "$OUT/b-bare.hir"
cmp "$OUT/a-dot.hir" "$OUT/b-dot.hir"
cmp "$OUT/a-dot.hir" "$OUT/c-dotmid.hir"
cmp "$OUT/a-dot.hir" "$OUT/c-dotdot.hir"

echo 'path_spelling_unit_kind_ok=true'
