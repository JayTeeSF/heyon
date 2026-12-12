#!/usr/bin/env sh
# THE CONTRACT, in one sentence: the Hey LLVM emitter lowers `split`/`Text.split`, `Text.lines`,
# `len(<expr>)` and `for <v> in <expr>` by DELEGATING to its one boxed evaluator, exactly as native
# does, instead of re-enumerating which operand shapes each consuming position happens to accept.
#
# WHY THIS GATE EXISTS. Four sites refused four different ways on one program, so it read as four bugs:
#
#   let parts = split(name, '.')        boxed receiver + literal separator matched NEITHER sub-arm
#   let parts = Text.split(path, '/')   a literal-only facade arm RETURNED {ok:false} and shadowed the
#                                       general split( arm 2100 lines earlier
#   for line in Text.lines(document)    the for-target chain listed three shapes and never called
#                                       hey_llvm_boxed_expr_value -- `for x in f(y)` refused for EVERY f
#   return len(split(name, '.'))        the len( arm hand-listed nine operand shapes, none a builtin
#
# THE ORACLE IS THE INTERPRETER, never another lowering. A narrow patch is not a semantic reference
# merely because it compiles the reported program: it can get iteration order or the collection's
# lifetime wrong, and then the general lowering inherits the error. So every fixture's emitted binary
# is required to reproduce the INTERPRETER's output for the same program, byte for byte.
#
# `arbitrary_for_target` iterates over `rows`, an ordinary in-unit function with no special status anywhere
# in the emitter, so a Text-shaped arm bolted onto the target chain cannot satisfy it.
set -eu

REPO="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$REPO"
. ./libexec/htgz-env.sh
export JYT_NO_RUNTIME_OBJECT_CACHE=1

HEY="$REPO/bin/jayotee"
HEY_RUN="$REPO/bin/jayotee"
# A missing product tool is a failure, never a skip.
for _tool in build/jyt-selfc build/jayotee; do
  [ -x "$REPO/$_tool" ] || { printf 'llvm-text-primitives: RED: %s missing (make %s)\n' "$_tool" "$_tool" >&2; exit 1; }
done

TMP="build/llvm-text-primitives"
rm -rf "$TMP"; mkdir -p "$TMP"
fail() { printf 'llvm-text-primitives: %s\n' "$1" >&2; exit 1; }

# ---- fixtures -------------------------------------------------------------------------------------
# Every receiver is an UNTYPED param, i.e. a BOXED local, because that is what the reporting
# application passes. A str/pstr receiver took the literal-separator sub-arm and built even unrepaired,
# so a str fixture would have caught none of this -- `str_split` is here to pin exactly that.

cat > "$TMP/boxed_split.jyt" <<'HEY'
private fn segs(name)
  let parts = split(name, '.')
  says len(parts)
end
program
  segs('a.b.c')
end
HEY

cat > "$TMP/str_split.jyt" <<'HEY'
program
  let name = 'a.b.c'
  let parts = split(name, '.')
  says len(parts)
end
HEY

cat > "$TMP/text_split.jyt" <<'HEY'
import 'stdlib:Text'

private fn segs(path)
  let parts = Text.split(path, '/')
  says len(parts)
end
program
  segs('a/b/c')
end
HEY

cat > "$TMP/text_split_literals.jyt" <<'HEY'
import 'stdlib:Text'

program
  let parts = Text.split('a/b/c', '/')
  says len(parts)
end
HEY

# A boxed PATH receiver. hey_llvm_str_part_value resolves whole locals only and cannot see this, so
# dropping the `formatted` guard alone would NOT have fixed it -- and the application spells six of its
# call sites exactly this way (Text.split(entry.path, '/')).
cat > "$TMP/path_receiver.jyt" <<'HEY'
import 'stdlib:Text'

private fn seg(entry)
  let parts = Text.split(entry.path, '/')
  says len(parts)
end
program
  seg({path: 'a/b/c'})
end
HEY

cat > "$TMP/text_lines.jyt" <<'HEY'
import 'stdlib:Text'

private fn count(document)
  let ls = Text.lines(document)
  says len(ls)
end
program
  count("one two\nthree four\nfive")
end
HEY

cat > "$TMP/len_inline.jyt" <<'HEY'
private fn nsegs(name)
  return len(split(name, '.'))
end
program
  says nsegs('a.b.c')
end
HEY

cat > "$TMP/nontext_for_target.jyt" <<'HEY'
private fn mk(s)
  return split(s, ',')
end
program
  for part in mk('a,b,c')
    says part
  end
end
HEY

# A for-target containing a SPACE. The 4-token `split(for_body, ' ')` reparse killed this one line
# before the target chain could look at it, with a DIFFERENT diagnostic ("unsupported for record").
cat > "$TMP/spaced_for_target.jyt" <<'HEY'
private fn mk2(a, b)
  return split(a, b)
end
program
  for part in mk2('a,b,c', ',')
    says part
  end
end
HEY

cat > "$TMP/lines_for_target.jyt" <<'HEY'
import 'stdlib:Text'

private fn each(document)
  for line in Text.lines(document)
    says line
  end
end
program
  each("one\ntwo\nthree")
end
HEY

# SEMANTICS, not "does it compile": iteration ORDER, iteration COUNT, element VALUES, and the
# collection AFTERWARDS -- the target expression is evaluated three separate times, so a lowering that
# consumed, corrupted or mis-owned the collection changes the second and third answers. The `len(...)`
# in the middle is the same expression read in a different consuming position.
cat > "$TMP/lines_semantics.jyt" <<'HEY'
import 'stdlib:Text'

private fn each(document)
  for line in Text.lines(document)
    says line
  end
  says len(Text.lines(document))
  for line in Text.lines(document)
    says line
  end
end
program
  each("one\ntwo\nthree")
end
HEY

# THE ARCHITECTURE FALSIFIER. `rows` is an arbitrary in-unit function returning a list literal: not a
# builtin, not Text, not on hey_llvm_native_facade_module?.
cat > "$TMP/arbitrary_for_target.jyt" <<'HEY'
private fn rows(a, b)
  return [a, b, 'z']
end
program
  for r in rows('x', 'y')
    says r
  end
end
HEY

FIXTURES="boxed_split str_split text_split text_split_literals path_receiver text_lines len_inline nontext_for_target spaced_for_target lines_for_target lines_semantics arbitrary_for_target"

# ---- GREEN: the HEY emitter owns every build AND reproduces the interpreter ------------------------
printf 'green (oracle = the interpreter):\n'
for f in $FIXTURES; do
  "$HEY_RUN" "$TMP/$f.jyt" >"$TMP/$f.oracle" 2>&1 \
    || fail "$f: the INTERPRETER could not run this fixture: $(cat "$TMP/$f.oracle")"

  "$HEY" build --receipt "$TMP/$f.jyt" -o "$TMP/$f.bin" >"$TMP/$f.log" 2>&1 \
    || fail "$f: llvm build failed; see $TMP/$f.log"
  # Correct output through the LEGACY consumer would look identical, so assert the Hey emitter answered.
  ! grep -q 'MIR-to-LLVM emission failed' "$TMP/$f.log" \
    || fail "$f: the Hey emitter DECLINED and the legacy consumer answered: $(grep -m1 'MIR-to-LLVM emission failed' "$TMP/$f.log")"

  "$TMP/$f.bin" >"$TMP/$f.actual" 2>&1
  cmp -s "$TMP/$f.actual" "$TMP/$f.oracle" || fail "$f: the lowering DISAGREES WITH THE INTERPRETER
--- interpreter (oracle) ---
$(cat "$TMP/$f.oracle")
--- lowered ---
$(cat "$TMP/$f.actual")"
  printf '  %-22s ok (%s)\n' "$f" "$(tr '\n' '|' <"$TMP/$f.oracle")"
done

printf 'PASS: text primitives lower in local, inline and for-target positions, and every lowering reproduces the interpreter\n'
