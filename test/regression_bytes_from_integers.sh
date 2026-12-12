#!/bin/sh
# Every acceptance case runs in all THREE lanes (interpreter, `` oracle, compiled binary) with byte-identical stdout and identical rc; no exit code is read through a pipe and stderr always goes to a log, never /dev/null.
set -u
cd "$(dirname "$0")/.."
ROOT=$(pwd)
OUT="${JYT_COMPILER_BUILD_DIR:-$ROOT/build}/regression-bytes-from-integers"
rm -rf "$OUT"; mkdir -p "$OUT"
FAIL=0
note() { echo "$*"; }
# FAIL is a COUNTER, not a flag: with a flag every per-program comparison below reads true after the first failure anywhere.
bad() { echo "FAIL: $*"; FAIL=$((FAIL + 1)); }

# The acceptance programs: each prints a fixed transcript all three lanes must match byte for byte.
cat > "$OUT/report_probe.jyt" <<'HEY'
import 'stdlib:Bytes'

program
  let b = Bytes.from_text('é', 'utf-8')
  says Bytes.at(b, 0)
  says Bytes.at(b, 1)
  let built = [195, 169]
  let round = Bytes.decode(built, 'utf-8')
  says round
  says round == 'é'
end
HEY
cat > "$OUT/report_probe.expected" <<'TXT'
195
169
é
true
TXT

cat > "$OUT/ownership.jyt" <<'HEY'
import 'stdlib:Bytes'

program
  let built = [195, 169]
  let first = Bytes.decode(built, 'utf-8')
  says first
  says len(built)
  says built[0]
  says built[1]
  says Bytes.decode(built, 'utf-8') == first
end
HEY
cat > "$OUT/ownership.expected" <<'TXT'
é
2
195
169
true
TXT

cat > "$OUT/roundtrip.jyt" <<'HEY'
import 'stdlib:Bytes'

fn rebuild(value)
  let source = Bytes.from_text(value, 'utf-8')
  let count = len(source)
  let out = []
  let index = 0
  while index < count
    set out = push(out, Bytes.at(source, index))
    set index = index + 1
  end
  return Bytes.decode(out, 'utf-8')
end

program
  says rebuild('hello world') == 'hello world'
  says rebuild('café') == 'café'
  says rebuild('日本語') == '日本語'
  says rebuild('🎉') == '🎉'
  says rebuild('a é 日 🎉 z') == 'a é 日 🎉 z'
  says '[' + Bytes.decode([], 'utf-8') + ']'
  says Bytes.decode([104, 105], 'ascii')
end
HEY
cat > "$OUT/roundtrip.expected" <<'TXT'
true
true
true
true
true
[]
hi
TXT

cat > "$OUT/percent.jyt" <<'HEY'
import 'stdlib:Bytes'

fn hex_digit_value(byte_value)
  if byte_value >= 48 and byte_value <= 57
    return byte_value - 48
  end
  if byte_value >= 97 and byte_value <= 102
    return byte_value - 87
  end
  if byte_value >= 65 and byte_value <= 70
    return byte_value - 55
  end
  return -1
end

fn percent_decode(value)
  let source = Bytes.from_text(value, 'utf-8')
  let count = len(source)
  let out = []
  let index = 0
  while index < count
    let byte_value = Bytes.at(source, index)
    if byte_value == 37
      let high = hex_digit_value(Bytes.at(source, index + 1))
      let low = hex_digit_value(Bytes.at(source, index + 2))
      set out = push(out, high * 16 + low)
      set index = index + 3
    else
      if byte_value == 43
        set out = push(out, 32)
      else
        set out = push(out, byte_value)
      end
      set index = index + 1
    end
  end
  return Bytes.decode(out, 'utf-8')
end

program
  says percent_decode('Cellules%20V%C3%A9g%C3%A9tales')
  says percent_decode('a+b%2Bc')
  says percent_decode('%E6%97%A5%E6%9C%AC%E8%AA%9E')
end
HEY
cat > "$OUT/percent.expected" <<'TXT'
Cellules Végétales
a b+c
日本語
TXT

# Existing-surface CONTROL, also the negative control for the red arm; two pre-existing classifier gaps shape it: NESTED calls in a `says` argument cannot lower (so every receiver is bound to a local first) and `text(<string>)` cannot lower in any spelling (so it is asserted oracle-only below).
cat > "$OUT/control.jyt" <<'HEY'
import 'stdlib:Bytes'

program
  let b = Bytes.from_text('café', 'utf-8')
  says Bytes.decode(b, 'utf-8')
  let head = Bytes.slice(b, 0, 3)
  says Bytes.decode(head, 'utf-8')
  says Bytes.at(b, 3)
  says len(b)
  let ascii = Bytes.from_text('hi', 'ascii')
  says Bytes.decode(ascii, 'ascii')
end
HEY
cat > "$OUT/control.expected" <<'TXT'
café
caf
195
5
hi
TXT

cat > "$OUT/control_string.jyt" <<'HEY'
import 'stdlib:Bytes'

program
  let literal = 'already text'
  says text(literal)
  says text(literal, 'utf-8')
  says text('inline literal')
end
HEY
cat > "$OUT/control_string.expected" <<'TXT'
already text
already text
inline literal
TXT

PROGRAMS="report_probe ownership roundtrip percent control"

# GREEN ARM: all three lanes agree with the expected transcript, rc=0.
note "---- green arm: three lanes on every acceptance program ----"
for p in $PROGRAMS; do
  src="$OUT/$p.jyt"
  before=$FAIL

  ./bin/jayotee "$src" > "$OUT/$p.interp.out" 2> "$OUT/$p.interp.err"; rc=$?
  [ "$rc" -eq 0 ] || bad "$p interpreter rc=$rc (see $OUT/$p.interp.err)"
  cmp -s "$OUT/$p.interp.out" "$OUT/$p.expected" || bad "$p interpreter stdout differs from expected"

  ./bin/jayotee "$src" > "$OUT/$p.oracle.out" 2> "$OUT/$p.oracle.err"; rc=$?
  [ "$rc" -eq 0 ] || bad "$p oracle rc=$rc (see $OUT/$p.oracle.err)"
  cmp -s "$OUT/$p.oracle.out" "$OUT/$p.expected" || bad "$p oracle stdout differs from expected"

  ./bin/jayotee build "$src" -o "$OUT/$p.bin" > "$OUT/$p.build.log" 2>&1; rc=$?
  if [ "$rc" -ne 0 ]; then
    bad "$p compiled build rc=$rc (see $OUT/$p.build.log)"
  else
    "$OUT/$p.bin" > "$OUT/$p.compiled.out" 2> "$OUT/$p.compiled.err"; rc=$?
    [ "$rc" -eq 0 ] || bad "$p compiled rc=$rc (see $OUT/$p.compiled.err)"
    cmp -s "$OUT/$p.compiled.out" "$OUT/$p.expected" || bad "$p compiled stdout differs from expected"
  fi

  # Only claim agreement when nothing above this line failed; never narrate a verdict not reached.
  if [ "$FAIL" -eq "$before" ]; then note "  $p: three lanes agree"; else note "  $p: THREE-LANE CHECK FAILED (see above)"; fi
done

# ORACLE-ONLY on purpose: the identity direction text(<string>) cannot be built by the other two lanes, which predates this slice.
./bin/jayotee "$OUT/control_string.jyt" > "$OUT/control_string.oracle.out" 2> "$OUT/control_string.oracle.err"; rc=$?
[ "$rc" -eq 0 ] || bad "control_string oracle rc=$rc (see $OUT/control_string.oracle.err)"
cmp -s "$OUT/control_string.oracle.out" "$OUT/control_string.expected" \
  || bad "text(<string>) moved: the widened boundary must not touch the identity direction"
note "  control_string: text(<string>) unchanged on the oracle"

# FAIL-CLOSED ARM: every bad shape refuses loudly in every lane with the same first diagnostic line, and the array shape's refusal is byte-identical to the bytes path's.
note "---- fail-closed arm: refusals agree across lanes, and with the bytes path ----"
# Never call this helper inside `$(...)`: a command substitution is a SUBSHELL and its FAIL increments are discarded, so it writes the diagnostic to a file instead.
refusal() { # $1=lane $2=fixture-basename -> $OUT/$2.$1.{out,err,diag}
  _f="test/fixtures/compiler/$2.jyt"
  : > "$OUT/$2.$1.diag"
  case "$1" in
    interp)   ./bin/jayotee "$_f" > "$OUT/$2.$1.out" 2> "$OUT/$2.$1.err"; _rc=$? ;;
    oracle)   ./bin/jayotee "$_f" > "$OUT/$2.$1.out" 2> "$OUT/$2.$1.err"; _rc=$? ;;
    compiled) ./bin/jayotee build "$_f" -o "$OUT/$2.bin" > "$OUT/$2.build.log" 2>&1; _brc=$?
              if [ "$_brc" -ne 0 ]; then bad "$2 compiled build rc=$_brc (see $OUT/$2.build.log)"; return; fi
              "$OUT/$2.bin" > "$OUT/$2.$1.out" 2> "$OUT/$2.$1.err"; _rc=$? ;;
  esac
  [ "$_rc" -eq 0 ] && bad "$2 [$1] exited zero; a bad byte array must fail closed"
  grep -q 'BEFORE' "$OUT/$2.$1.out" || bad "$2 [$1] never reached the decode (no BEFORE marker)"
  grep -q 'AFTER' "$OUT/$2.$1.out" && bad "$2 [$1] continued past a refused decode"
  grep -m1 '^hey error:' "$OUT/$2.$1.err" > "$OUT/$2.$1.diag" 2>> "$OUT/$2.$1.err"
  [ -s "$OUT/$2.$1.diag" ] || bad "$2 [$1] produced no hey error line"
}

for fx in bytes_from_ints_over_255 bytes_from_ints_negative \
          bytes_from_ints_float_element bytes_from_ints_string_element \
          bytes_from_ints_partial_prefix \
          bytes_from_ints_truncated_utf8 bytes_from_ints_truncated_utf8_control \
          bytes_from_ints_non_ascii_for_ascii bytes_from_ints_non_ascii_for_ascii_control; do
  refusal interp "$fx"
  refusal oracle "$fx"
  refusal compiled "$fx"
  cmp -s "$OUT/$fx.interp.diag" "$OUT/$fx.oracle.diag" || bad "$fx interpreter/oracle diagnostics differ"
  cmp -s "$OUT/$fx.interp.diag" "$OUT/$fx.compiled.diag" || bad "$fx interpreter/compiled diagnostics differ"
  note "  $fx: $(cat "$OUT/$fx.interp.diag")"
done

# NO PARTIAL STRING: 72 105 are a valid 'Hi'; nothing of it may escape.
for lane in interp oracle compiled; do
  if grep -q 'Hi' "$OUT/bytes_from_ints_partial_prefix.$lane.out" 2>/dev/null; then
    bad "partial-prefix fixture [$lane] emitted its valid prefix before refusing"
  fi
done

# ONE DECODER, TWO ENTRY SHAPES: compare the refusal TEXT, since a second decoder would still refuse -- just in different words -- and a value assertion could not see it.
cmp -s "$OUT/bytes_from_ints_truncated_utf8.oracle.diag" \
       "$OUT/bytes_from_ints_truncated_utf8_control.oracle.diag" \
  || bad "truncated utf-8: array shape and bytes shape gave different diagnostics"
grep -qx 'hey error: text expects UTF-8 bytes' "$OUT/bytes_from_ints_truncated_utf8.oracle.diag" \
  || bad "truncated utf-8 diagnostic drifted: $(cat "$OUT/bytes_from_ints_truncated_utf8.oracle.diag")"
cmp -s "$OUT/bytes_from_ints_non_ascii_for_ascii.oracle.diag" \
       "$OUT/bytes_from_ints_non_ascii_for_ascii_control.oracle.diag" \
  || bad "ascii refusal: array shape and bytes shape gave different diagnostics"
grep -qx 'hey error: text ascii decoding expects ASCII bytes' "$OUT/bytes_from_ints_non_ascii_for_ascii.oracle.diag" \
  || bad "ascii refusal diagnostic drifted: $(cat "$OUT/bytes_from_ints_non_ascii_for_ascii.oracle.diag")"
note "  one-decoder parity holds for both utf-8 and ascii"

# RED ARM: everything above must INVERT under the falsification hook, on this same binary.
note "---- red arm: JYT_FALSIFY_BYTES_FROM_INTS=1 must break every positive ----"
for p in report_probe ownership roundtrip percent; do
  before=$FAIL
  JYT_FALSIFY_BYTES_FROM_INTS=1 ./bin/jayotee "$OUT/$p.jyt" > "$OUT/$p.red.interp.out" 2> "$OUT/$p.red.interp.err"; rc=$?
  [ "$rc" -eq 0 ] && bad "RED ARM: $p still succeeded interpreted under falsification"
  JYT_FALSIFY_BYTES_FROM_INTS=1 ./bin/jayotee "$OUT/$p.jyt" > "$OUT/$p.red.oracle.out" 2> "$OUT/$p.red.oracle.err"; rc=$?
  [ "$rc" -eq 0 ] && bad "RED ARM: $p still succeeded on the oracle under falsification"
  if [ -x "$OUT/$p.bin" ]; then
    JYT_FALSIFY_BYTES_FROM_INTS=1 "$OUT/$p.bin" > "$OUT/$p.red.compiled.out" 2> "$OUT/$p.red.compiled.err"; rc=$?
    [ "$rc" -eq 0 ] && bad "RED ARM: $p still succeeded compiled under falsification"
  else
    bad "RED ARM: $p has no compiled binary to falsify; the compiled lane was not exercised"
  fi
  grep -q 'text expects a string' "$OUT/$p.red.oracle.err" || bad "RED ARM: $p did not reproduce the reported rejection"
  # Same narration rule as the green arm: do not claim an inversion that was not observed.
  if [ "$FAIL" -eq "$before" ]; then note "  $p inverted in all three lanes"; else note "  $p RED ARM FAILED (see above)"; fi
done

# The CONTROL must NOT invert: if it does, the hook is too broad and the red arm proves nothing about arrays specifically.
JYT_FALSIFY_BYTES_FROM_INTS=1 ./bin/jayotee "$OUT/control.jyt" > "$OUT/control.red.out" 2> "$OUT/control.red.err"; rc=$?
[ "$rc" -eq 0 ] || bad "RED ARM: the falsification hook also broke text(<string>)/text(<bytes>) (rc=$rc)"
cmp -s "$OUT/control.red.out" "$OUT/control.expected" || bad "RED ARM: existing surface moved under falsification; the hook is too broad"
note "  control unaffected by the hook (it is array-shape-only)"

if [ "$FAIL" -eq 0 ]; then
  echo "PASS regression_bytes_from_integers: three lanes, fail-closed set, one-decoder parity, red arm"
  exit 0
fi
echo "regression_bytes_from_integers FAILED (logs under $OUT)"
exit 1
