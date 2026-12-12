#!/usr/bin/env sh
# THE CARRIED FACT AN ARRAY PARAMETER LOSES WHEN IT IS PASSED ON.
#
# `hey_hir_i64_param_marks` (stdlib/JytHir.jyt) publishes `@i64param:<fn>#<idx>` for a
# parameter that is read-only-array-shaped AND is handed a proven-i64-element array at every
# call site. When it fires, the callee's `a[i]` types Int and the whole boxed element/compare
# tower disappears. It DOES fire when the caller owns the array itself -- that is the first
# positive control below, and it passes today.
#
# It CANNOT fire across one more hop, which is the entire w12 nqueens shape:
#
#     main   let col = []            <- proven i64-element here
#            push(col, 0) ...
#            solve(col, 0)
#     solve(col, r)                  <- col is a PARAMETER
#            ok(col, r, c)           <- the proof does not reach this argument
#            set col = put(col,r,c)  <- and this self-op rebind disqualifies solve#0 outright
#     ok(col, r, c)   let ci = col[i]
#
# Two things stop it, and this gate pins BOTH:
#   (1) `hey_hir_callsite_int_array_cache` proves only a caller's OWN LOCALS. A caller passing
#       its own already-proven PARAMETER is not admitted, so the fact dies at the first hop.
#   (2) `hey_hir_param_i64_read_shape?` refuses any parameter the body rebinds -- including
#       `set col = put(col, r, c)`, the self-op the LOCAL classifier
#       (`hey_hir_stmt_array_safe?`) has always permitted. So the intermediary can never carry
#       the fact even if (1) were fixed.
#
# WHAT CARRYING THE FACT BUYS, IN SHAPE -- no ratio is quoted here on purpose. A number in a
# comment is a number nobody re-measures; it rots silently and the next reader trusts it. The
# ratios live in the lane's bench receipt, which is dated and re-derivable.
#
# The shape: once `ci` types Int, the element's three comparisons stop boxing `c`, `(c - r)` and
# `(c + r)` into JytValues to call value_eq_i64, and lower to bare `icmp eq i64`. That is what
# this gate asserts, and it asserts it as a TYPE, not as a speed.
#
# TWO THINGS THIS DOES NOT REACH, so nobody reads a win here as the whole story:
#   * the element READ still goes through json_get_index_value + value_to_i64 + release -- a box
#     allocated and immediately torn down, per element. `col` is still a boxed JytJsonArray;
#     making it a raw HeyI64Arr across the call needs an i64arr PARAMETER ABI, which NEITHER
#     emitter has (agent30_hey_llvm_fn_header_value refuses any param type outside
#     i64/f64/boxed/callable/str/bool; runtime/heyc.c renders only i64 or ptr, and its
#     i64arr_locals is written at exactly one site, the `let`-construction arm).
#   * `solve` still returns boxed and accumulates boxed.
#
# THE NEGATIVE CONTROLS ARE THE POINT. This fact refines an ELEMENT TYPE; it must never be
# manufactured from a chain that could put a non-Int in the array, and it must never be
# confused with the FLAT-STORAGE licence, whose escape rule is strictly stronger.
set -eu

ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"

work="build/array-element-param-chain-gate"
rm -rf "$work"
mkdir -p "$work"

emit() { # $1=label
  ./bin/jayotee tools/jyt_selfc_pipeline.jyt emit-hir "$work/$1.jyt" "$work/$1.hir" \
    > "$work/$1.log" 2>&1 || {
      echo "array-element-param-chain gate: emit-hir refused fixture '$1'" >&2
      tail -5 "$work/$1.log" >&2
      exit 1
    }
}

# ---------------------------------------------------------------- POSITIVE CONTROL 0
# One hop. The caller owns the array. This ALREADY passes -- it is here so that deleting or
# disabling hey_hir_i64_param_marks outright fails this gate instead of quietly satisfying it.
cat > "$work/pos0.jyt" <<'HEY'
fn rd(a, n)
  let t = 0
  let i = 0
  while i < n
    let v = a[i]
    set t = t + v
    set i = i + 1
  end
  return t
end
program
  let a = []
  let j = 0
  while j < 4
    set a = push(a, j)
    set j = j + 1
  end
  says rd(a, 4)
end
HEY
emit pos0
grep -Eq 'local b[0-9]+ v:Int = a\[i\]' "$work/pos0.hir" || {
  echo "array-element-param-chain gate: the ONE-HOP param element fact is gone" >&2
  grep -E 'v:' "$work/pos0.hir" >&2
  exit 1
}

# ---------------------------------------------------------------- POSITIVE CONTROL 1
# Two hops, w12's exact shape: the intermediary takes the array as a parameter, rebinds it
# ONLY through the self-op `put(col, ...)` with an Int value, and passes it on to a reader.
# The reader's element MUST be Int.
cat > "$work/pos1.jyt" <<'HEY'
fn rd(col, r)
  let i = 0
  let t = 0
  while i < r
    let ci = col[i]
    set t = t + ci
    set i = i + 1
  end
  return t
end
fn step(col, r)
  if r == 4
    return 0
  end
  set col = put(col, r, r)
  return rd(col, r) + step(col, r + 1)
end
program
  let col = []
  let i = 0
  while i < 4
    set col = push(col, 0)
    set i = i + 1
  end
  says step(col, 0)
end
HEY
emit pos1
grep -Eq 'local b[0-9]+ ci:Int = col\[i\]' "$work/pos1.hir" || {
  echo "array-element-param-chain gate: the TWO-HOP param element fact is NOT carried." >&2
  echo "  A caller passing its own proven-i64-element PARAMETER must keep the proof." >&2
  grep -E 'ci:|^fn ' "$work/pos1.hir" >&2
  exit 1
}

# ---------------------------------------------------------------- NEGATIVE CONTROL A
# The intermediary rebinds the array to something that is NOT a self-op on itself. Nothing is
# known about what it holds afterwards, so the fact must NOT travel. Typing the element Int
# here would read a string as an integer.
cat > "$work/negA.jyt" <<'HEY'
fn rd(col, r)
  let i = 0
  let t = 0
  while i < r
    let ci = col[i]
    set t = t + ci
    set i = i + 1
  end
  return t
end
fn step(col, other, r)
  set col = other
  return rd(col, r)
end
program
  let col = []
  let i = 0
  while i < 4
    set col = push(col, 0)
    set i = i + 1
  end
  says step(col, ['a', 'b', 'c', 'd'], 4)
end
HEY
emit negA
if grep -Eq 'local b[0-9]+ ci:Int = col\[i\]' "$work/negA.hir"; then
  echo "array-element-param-chain gate: UNSOUND -- a parameter REBOUND to an unrelated array" >&2
  echo "  still carried the i64-element fact. Its elements are strings." >&2
  grep -E 'ci:|^fn ' "$work/negA.hir" >&2
  exit 1
fi

# ---------------------------------------------------------------- NEGATIVE CONTROL B
# One call site out of two passes a STRING array. `hey_hir_validate_calls` is fail-closed over
# ALL call sites, and adding a hop must not turn that into an any-site rule.
cat > "$work/negB.jyt" <<'HEY'
fn rd(col, r)
  let i = 0
  let t = 0
  while i < r
    let ci = col[i]
    set t = t + ci
    set i = i + 1
  end
  return t
end
fn step(col, r)
  return rd(col, r)
end
program
  let col = []
  let i = 0
  while i < 4
    set col = push(col, 0)
    set i = i + 1
  end
  let words = ['a', 'b', 'c', 'd']
  says step(col, 4) + step(words, 4)
end
HEY
emit negB
if grep -Eq 'local b[0-9]+ ci:Int = col\[i\]' "$work/negB.hir"; then
  echo "array-element-param-chain gate: UNSOUND -- one string-array call site did not veto" >&2
  grep -E 'ci:|^fn ' "$work/negB.hir" >&2
  exit 1
fi

# ---------------------------------------------------------------- NEGATIVE CONTROL D
# THE CARRIER MUST BE GROUNDED, NOT MERELY UNTOUCHED. `fwd` neither reads nor writes `xs`; it
# only passes it on. "This body never puts a non-Int in it" is trivially true of a parameter a
# body never touches, so that alone must NOT make it a carrier -- otherwise a STRING array
# travels the chain and `rd` reads its elements as integers.
#
# What stops it is that a carrier is only kept when EVERY call site hands it something already
# proven, and the only things ever proven from nothing are a caller's own LOCALS
# (hey_hir_int_element_arrays, which is fail-closed on a string literal). So every surviving
# carrier traces back to a real local proof. This control is that induction's base case; if
# anyone later loosens the local proof, this fails here rather than in a user's program.
cat > "$work/negD.jyt" <<'HEY'
fn rd(col, r)
  let i = 0
  let t = 0
  while i < r
    let ci = col[i]
    set t = t + ci
    set i = i + 1
  end
  return t
end
fn fwd(xs, r)
  return rd(xs, r)
end
program
  let words = ['a', 'b', 'c', 'd']
  says fwd(words, 4)
end
HEY
emit negD
if grep -Eq 'local b[0-9]+ ci:Int = col\[i\]' "$work/negD.hir"; then
  echo "array-element-param-chain gate: UNSOUND -- an UNTOUCHED parameter carried the proof" >&2
  echo "  for a STRING array. A carrier must be grounded in a real local proof." >&2
  grep -E 'ci:|^fn ' "$work/negD.hir" >&2
  exit 1
fi

# ---------------------------------------------------------------- NEGATIVE CONTROL C
# THE FLAT-STORAGE LICENCE IS A DIFFERENT, STRONGER QUESTION AND MUST NOT MOVE.
# `IntArray` is the HIR spelling that makes the emitter back a local with a raw HeyI64Arr
# buffer instead of a boxed JytJsonArray. A local that is handed to a function RETAINS a
# reference the escape analysis cannot see past, so it must stay a boxed `Value` local --
# a borrowed raw buffer whose callee keeps it is a use-after-free, not a slow program.
# Element typing above refines a TYPE; this one changes a REPRESENTATION, and relaxing the
# first must not relax the second.
cat > "$work/negC.jyt" <<'HEY'
fn keep(a)
  return a
end
program
  let xs = []
  let i = 0
  while i < 4
    set xs = push(xs, i)
    set i = i + 1
  end
  let held = keep(xs)
  says held[0]
end
HEY
emit negC
if grep -Eq 'local b[0-9]+ xs:IntArray' "$work/negC.hir"; then
  echo "array-element-param-chain gate: UNSOUND -- a local array handed to a function that" >&2
  echo "  RETAINS it was given flat HeyI64Arr storage. That is a use-after-free." >&2
  grep -E 'xs:' "$work/negC.hir" >&2
  exit 1
fi
# ...and the positive half of the same rule: a local that never leaves IS flat.
cat > "$work/negC2.jyt" <<'HEY'
program
  let xs = []
  let i = 0
  while i < 4
    set xs = push(xs, i)
    set i = i + 1
  end
  says xs[0]
end
HEY
emit negC2
grep -Eq 'local b[0-9]+ xs:IntArray' "$work/negC2.hir" || {
  echo "array-element-param-chain gate: the FLAT-STORAGE rule itself is gone -- a" >&2
  echo "  non-escaping local i64 array is no longer IntArray, so negative control C proves nothing." >&2
  grep -E 'xs:' "$work/negC2.hir" >&2
  exit 1
}

echo "array-element-param-chain gate: ok"
