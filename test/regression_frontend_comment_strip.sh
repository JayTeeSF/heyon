#!/usr/bin/env sh
# Decorated and bare source must produce THE SAME IR byte for byte with the same inferred types -- an answer-level check cannot see a fail-closed divergence -- and a mirror REFUSAL counts as a failure here, never as a pass.
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT HUP INT TERM
# stage0 lane retired: stage 0 deleted. Its native C MIR consumer (`build-mir --backend llvm`) and the
# the Hey emitter linked by `hey link-ll`, and the product compiler (`hey build`); every lane's stdout must equal the
# interpreter's. A missing product tool is a failure, never a skip.
for tool in build/jyt-selfc build/jyt-toolchain; do
  [ -x "$ROOT/$tool" ] || { echo "frontend comment strip: $tool is missing; run make $tool" >&2; exit 1; }
done

pipeline() {
  ./bin/jayotee tools/jyt_selfc_pipeline.jyt "$@"
}
# The resolved route (test/lib/resolved_route.sh): HIR and linked MIR from the driver's own resolution.
. ./test/lib/resolved_route.sh

# Drop the header lines that name the file or hash its bytes: path and content hashes necessarily differ
# between two files; everything after them must match exactly.
ir_body() {
  grep -v '^source \|^source-sha256 \|^source-graph-sha256 \|^hir-sha256 \|^ownership-sha256 ' "$1"
}

# same_ir <label> <bare> <deco>: identical HIR/MIR/mirror IR, and every lane's stdout == the interpreter's.
same_ir() {
  label="$1"; bare="$2"; deco="$3"
  for v in bare deco; do
    src=$bare; [ "$v" = deco ] && src=$deco
    ./bin/jayotee "$src" > "$work/$label.$v.interp" 2>"$work/$label.$v.interp.err" || {
      echo "interpreter refused $label/$v" >&2; cat "$work/$label.$v.interp.err" >&2; exit 1
    }
    resolved_ir "$src" "$work/$label.$v" || {
      echo "the resolved build refused $label/$v" >&2; cat "$work/$label.$v.resolved/build.log" >&2; exit 1
    }
    pipeline emit-llvm "$work/$label.$v.mir" "$work/$label.$v.hey.ll" >"$work/$label.$v.ll.log" 2>&1 || {
      echo "THE MIRROR REFUSED $label/$v; a decorated line must lower, not fail closed" >&2
      cat "$work/$label.$v.ll.log" >&2; exit 1
    }
    ./bin/jayotee link-ll "$work/$label.$v.hey.ll" -o "$work/$label.$v.mirbin" >/dev/null 2>&1
    "$work/$label.$v.mirbin" > "$work/$label.$v.mir.out" 2>&1
    ./bin/jayotee build "$src" -o "$work/$label.$v.dflt" >"$work/$label.$v.dflt.log" 2>&1 || {
      echo "the product compiler (hey build) refused $label/$v" >&2; cat "$work/$label.$v.dflt.log" >&2; exit 1
    }
    "$work/$label.$v.dflt" > "$work/$label.$v.dflt.out" 2>&1
    for lane in mir dflt; do
      cmp -s "$work/$label.$v.interp" "$work/$label.$v.$lane.out" || {
        echo "LANE $lane DIVERGES FROM THE INTERPRETER for $label/$v:" >&2
        echo "--- interpreter ---" >&2; cat "$work/$label.$v.interp" >&2
        echo "--- $lane ---" >&2; cat "$work/$label.$v.$lane.out" >&2
        exit 1
      }
    done
  done
  ir_body "$work/$label.bare.hir" > "$work/$label.bare.hirbody"
  ir_body "$work/$label.deco.hir" > "$work/$label.deco.hirbody"
  cmp -s "$work/$label.bare.hirbody" "$work/$label.deco.hirbody" || {
    echo "DECORATION CHANGED THE HIR for $label:" >&2
    diff "$work/$label.bare.hirbody" "$work/$label.deco.hirbody" >&2 || true
    exit 1
  }
  ir_body "$work/$label.bare.mir" > "$work/$label.bare.mirbody"
  ir_body "$work/$label.deco.mir" > "$work/$label.deco.mirbody"
  cmp -s "$work/$label.bare.mirbody" "$work/$label.deco.mirbody" || {
    echo "DECORATION CHANGED THE MIR for $label:" >&2
    diff "$work/$label.bare.mirbody" "$work/$label.deco.mirbody" >&2 || true
    exit 1
  }
  cmp -s "$work/$label.bare.hey.ll" "$work/$label.deco.hey.ll" || {
    echo "DECORATION CHANGED THE EMITTED IR for $label" >&2
    exit 1
  }
}

# (1) Every statement kind; the two programs below must differ ONLY in trailing comments.
cat > "$work/kinds_bare.jyt" <<'HEY'
fn spread(a, b)
  return a - b * 10
end

program
  let a = 25
  let b = 2
  says a - b * 10
  print spread(a, b)
  set a = a - b * 10
  says a
  if a - b * 10 > 0
    says "pos"
  else
    says "neg"
  end
  let i = 0
  while i < 2
    set i = i + 1
  end
  says i
end
HEY
cat > "$work/kinds_deco.jyt" <<'HEY'
fn spread(a, b) # a decorated fn header
  return a - b * 10 # a decorated return
end

program
  let a = 25 # a decorated let
  let b = 2 # another
  says a - b * 10 # a decorated says
  print spread(a, b) # a decorated print
  set a = a - b * 10 # a decorated set
  says a # plain
  if a - b * 10 > 0 # a decorated if
    says "pos" # inside the then arm
  else # a decorated else
    says "neg" # inside the else arm
  end # a decorated end
  let i = 0 # zero
  while i < 2 # a decorated while
    set i = i + 1 # a decorated increment
  end # a decorated loop end
  says i # done
end
HEY
same_ir kinds "$work/kinds_bare.jyt" "$work/kinds_deco.jyt"

# `kinds_deco` holds no string literal containing a `#`, so a single `#` anywhere in its IR is a leak.
for f in "$work/kinds.deco.hir" "$work/kinds.deco.mir"; do
  if grep -q '#' "$f"; then
    echo "COMMENT TEXT LEAKED INTO $f:" >&2
    grep -n '#' "$f" >&2
    exit 1
  fi
done

# Assert the narrowing POSITIVELY: without it this file could pass by fail-closed on both sides.
grep -q '^  say i64 a - b \* 10$' "$work/kinds.deco.mir" || {
  echo 'the decorated says no longer lowers as i64; this file could pass by fail-closed' >&2
  exit 1
}
grep -q '^  store a:i64 = a - b \* 10$' "$work/kinds.deco.mir" || {
  echo 'the decorated set no longer lowers as i64' >&2
  exit 1
}
grep -q '^  ret i64 a - b \* 10$' "$work/kinds.deco.mir" || {
  echo 'the decorated return no longer lowers as i64' >&2
  exit 1
}

# (2) Leading-dot chain continuations: comments on the head, on the continuations, and on BOTH must each produce the bare IR (a head comment used to silently drop the continuation lines).
cat > "$work/chain_bare.jyt" <<'HEY'
import 'stdlib:Streams'

fn dbl(v)
  return v * 2
end

program
  let vals = [1, 2, 3, 4]
    .map(dbl, workers: 2)
    .collect()
  says join(vals, ',')
end
HEY
sed -e 's/^  let vals = \[1, 2, 3, 4\]$/  let vals = [1, 2, 3, 4] # m/' \
    "$work/chain_bare.jyt" > "$work/chain_head.jyt"
sed -e 's/^    \.map(dbl, workers: 2)$/    .map(dbl, workers: 2) # m/' \
    -e 's/^    \.collect()$/    .collect() # m/' \
    "$work/chain_bare.jyt" > "$work/chain_cont.jyt"
sed -e 's/^  let vals = \[1, 2, 3, 4\]$/  let vals = [1, 2, 3, 4] # m/' \
    -e 's/^    \.map(dbl, workers: 2)$/    .map(dbl, workers: 2) # m/' \
    -e 's/^    \.collect()$/    .collect() # m/' \
    "$work/chain_bare.jyt" > "$work/chain_both.jyt"
for variant in head cont both; do
  same_ir "chain_$variant" "$work/chain_bare.jyt" "$work/chain_$variant.jyt"
done

# (3) A `#` inside any string form is CONTENT and must survive, while a trailing comment after such a string must still be removed; the interpreter is the oracle.
cat > "$work/content.jyt" <<'HEY'
program
  says 'a#b'
  says "c#d"
  says %q(e#f)
  says 'it\'s #1'
  says "hash # inside" # a real trailing comment after a hash-bearing string
  let doc = <<~TEXT
    body # keep
    # also keep
  TEXT
  says doc
  let tri = """
g # h
"""
  says tri
  says "a" + "#" + "b" # concatenated hashes
end
HEY
./bin/jayotee "$work/content.jyt" > "$work/content.interp" 2>&1
./bin/jayotee build "$work/content.jyt" -o "$work/content.bin" >"$work/content.build.log" 2>&1 || {
  echo 'the product compiler (hey build) refused the string-content program' >&2
  cat "$work/content.build.log" >&2; exit 1
}
"$work/content.bin" > "$work/content.out" 2>&1
cmp -s "$work/content.interp" "$work/content.out" || {
  echo 'A HASH INSIDE A STRING WAS NOT TREATED AS CONTENT:' >&2
  echo '--- interpreter ---' >&2; cat "$work/content.interp" >&2
  echo '--- hey build ---' >&2; cat "$work/content.out" >&2
  exit 1
}
grep -q 'a#b' "$work/content.interp" || {
  echo 'the oracle output no longer contains the hash-bearing string' >&2; exit 1
}

# (4) The golden anchor must still CARRY decoration while its goldens carry none -- the golden set was otherwise blind to this class.
anchor=test/fixtures/compiler/trailing_comment_decorated.jyt
grep -q '^  says a - b \* 10 # ' "$anchor" || {
  echo "the golden anchor $anchor no longer carries a decorated says" >&2; exit 1
}
grep -q '^  say i64 a - b \* 10$' specs/mir/240_trailing_comment_decorated.mir || {
  echo 'the anchor MIR golden no longer records the narrowed i64 type' >&2; exit 1
}
if grep -v 'a#b\|hash # inside\|keep this hash' specs/hir/240_trailing_comment_decorated.hir | grep -q '#'; then
  echo 'comment text is back in the anchor HIR golden:' >&2
  grep -v 'a#b\|hash # inside\|keep this hash' specs/hir/240_trailing_comment_decorated.hir | grep -n '#' >&2
  exit 1
fi

# (5) Whole-line comments are unaffected: a `#` in column one is skipped as before.
cat > "$work/wholeline.jyt" <<'HEY'
# a leading comment
program
  # an indented comment
  says 1
  #
  says 2
end
HEY
./bin/jayotee "$work/wholeline.jyt" > "$work/wholeline.interp" 2>&1
resolved_ir "$work/wholeline.jyt" "$work/wholeline" >/dev/null 2>&1
grep -q '#' "$work/wholeline.hir" && {
  echo 'a whole-line comment leaked into HIR' >&2; exit 1
}
printf '1\n2\n' > "$work/wholeline.want"
cmp -s "$work/wholeline.want" "$work/wholeline.interp"

printf 'frontend comment strip ok kinds=says,print,return,let,set,if,while ir=hir+mir+llvm-byte-identical chain=head,cont,both string_hash=content whole_line=unchanged type_narrowing=i64-pinned golden_anchor=240\n'
