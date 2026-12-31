/-
  Heyon.IntRanges — Machine-Checked L5 Interval Algebra Formalization (Decision D78-a)
  Exported automatically by stdlib/HeyLeanExport.hey from stdlib/HeyIntRanges.hey.
  Zero `sorry`, zero custom `axiom`, core Lean 4 only (compatible with `omega` / `grind`).
-/

namespace Heyon.IntRanges

def i64Min : Int := -9223372036854775808
def i64Max : Int := 9223372036854775807

structure IntRange where
  isEmpty : Bool
  lo : Option Int
  hi : Option Int
  deriving Repr, DecidableEq

def Mem (x : Int) (r : IntRange) : Prop :=
  r.isEmpty = false ∧
  (match r.lo with | none => True | some l => l ≤ x) ∧
  (match r.hi with | none => True | some u => x ≤ u)

def minBound (a b : Option Int) : Option Int :=
  match a, b with
  | some x, some y => some (if x < y then x else y)
  | _, _ => none

def maxBound (a b : Option Int) : Option Int :=
  match a, b with
  | some x, some y => some (if x > y then x else y)
  | _, _ => none

def make (lo hi : Option Int) : IntRange :=
  { isEmpty := false, lo := lo, hi := hi }

def empty : IntRange :=
  { isEmpty := true, lo := none, hi := none }

def unbounded : IntRange :=
  { isEmpty := false, lo := none, hi := none }

def constant (v : Int) : IntRange :=
  { isEmpty := false, lo := some v, hi := some v }

def i64Range : IntRange :=
  { isEmpty := false, lo := some i64Min, hi := some i64Max }

def fitsI64 (r : IntRange) : Bool :=
  match r.isEmpty, r.lo, r.hi with
  | false, some l, some u => decide (i64Min ≤ l ∧ u ≤ i64Max)
  | _, _, _ => false

def join (a b : IntRange) : IntRange :=
  if a.isEmpty then b
  else if b.isEmpty then a
  else { isEmpty := false, lo := minBound a.lo b.lo, hi := maxBound a.hi b.hi }

def intersectStrict (a b : IntRange) : IntRange :=
  if a.isEmpty || b.isEmpty then empty
  else
    let lo := match a.lo, b.lo with
      | none, y => y
      | x, none => x
      | some x, some y => some (if y > x then y else x)
    let hi := match a.hi, b.hi with
      | none, y => y
      | x, none => x
      | some x, some y => some (if y < x then y else x)
    match lo, hi with
    | some l, some u => if l > u then empty else { isEmpty := false, lo := some l, hi := some u }
    | _, _ => { isEmpty := false, lo := lo, hi := hi }

def negate (r : IntRange) : IntRange :=
  if r.isEmpty then r
  else
    let lo := match r.hi with | none => none | some u => some (0 - u)
    let hi := match r.lo with | none => none | some l => some (0 - l)
    { isEmpty := false, lo := lo, hi := hi }

def add (a b : IntRange) : IntRange :=
  if a.isEmpty || b.isEmpty then empty
  else
    let lo := match a.lo, b.lo with
      | some x, some y => some (x + y)
      | _, _ => none
    let hi := match a.hi, b.hi with
      | some x, some y => some (x + y)
      | _, _ => none
    { isEmpty := false, lo := lo, hi := hi }

def subtract (a b : IntRange) : IntRange :=
  add a (negate b)

def divSafe (r : IntRange) : Bool :=
  if r.isEmpty then true
  else
    (match r.lo with | some l => decide (1 ≤ l) | none => false) ||
    (match r.hi with | some u => decide (u ≤ -1) | none => false)

theorem join_sound (x : Int) (a b : IntRange) (h : Mem x a ∨ Mem x b) :
    Mem x (join a b) := by
  rcases a with ⟨ae, al, ah⟩
  rcases b with ⟨be, bl, bh⟩
  cases ae <;> cases be <;> simp [Mem, join, minBound, maxBound] at h ⊢
  rcases h with ⟨hl, hu⟩ | ⟨hl, hu⟩
  · constructor
    · cases al <;> cases bl <;> simp_all <;> try (split <;> omega)
    · cases ah <;> cases bh <;> simp_all <;> try (split <;> omega)
  · constructor
    · cases al <;> cases bl <;> simp_all <;> try (split <;> omega)
    · cases ah <;> cases bh <;> simp_all <;> try (split <;> omega)

theorem intersect_strict_sound (x : Int) (a b : IntRange)
    (ha : Mem x a) (hb : Mem x b) : Mem x (intersectStrict a b) := by
  rcases a with ⟨ae, al, ah⟩
  rcases b with ⟨be, bl, bh⟩
  cases ae <;> cases be <;> simp [Mem, intersectStrict, empty] at ha hb ⊢
  rcases ha with ⟨hal, hah⟩
  rcases hb with ⟨hbl, hbh⟩
  cases al <;> cases bl <;> cases ah <;> cases bh <;> simp_all <;>
    (try split) <;> (try split) <;> (try split) <;> simp_all [Mem, empty] <;> omega

theorem add_sound (x y : Int) (a b : IntRange)
    (ha : Mem x a) (hb : Mem y b) : Mem (x + y) (add a b) := by
  rcases a with ⟨ae, al, ah⟩
  rcases b with ⟨be, bl, bh⟩
  cases ae <;> cases be <;> simp [Mem, add, empty] at ha hb ⊢
  rcases ha with ⟨hal, hah⟩
  rcases hb with ⟨hbl, hbh⟩
  constructor
  · cases al <;> cases bl <;> simp_all <;> omega
  · cases ah <;> cases bh <;> simp_all <;> omega

theorem negate_sound (x : Int) (r : IntRange) (h : Mem x r) :
    Mem (-x) (negate r) := by
  rcases r with ⟨re, rl, rh⟩
  cases re <;> simp [Mem, negate] at h ⊢
  rcases h with ⟨hl, hu⟩
  constructor
  · cases rh <;> simp_all <;> omega
  · cases rl <;> simp_all <;> omega

theorem subtract_sound (x y : Int) (a b : IntRange)
    (ha : Mem x a) (hb : Mem y b) : Mem (x - y) (subtract a b) := by
  have hneg : Mem (-y) (negate b) := negate_sound y b hb
  have hadd : Mem (x + -y) (add a (negate b)) := add_sound x (-y) a (negate b) ha hneg
  simpa [subtract, Int.sub_eq_add_neg] using hadd

theorem fits_i64_sound (x : Int) (r : IntRange)
    (hmem : Mem x r) (hfits : fitsI64 r = true) : i64Min ≤ x ∧ x ≤ i64Max := by
  rcases r with ⟨re, rl, rh⟩
  cases re <;> cases rl <;> cases rh <;> simp [Mem, fitsI64, i64Min, i64Max] at hmem hfits ⊢
  omega

theorem div_safe_sound (y : Int) (r : IntRange)
    (hmem : Mem y r) (hsafe : divSafe r = true) : y ≠ 0 := by
  rcases r with ⟨re, rl, rh⟩
  cases re <;> cases rl <;> cases rh <;> simp [Mem, divSafe] at hmem hsafe ⊢ <;> omega

end Heyon.IntRanges
