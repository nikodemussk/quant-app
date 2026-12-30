/- Exact prices of futures contracts: domain/instruments/contract_spec.hpp. C++ division truncates towards zero and
   Lean's Int division does not, so the model is in natural numbers, where they agree: the code refuses anything that is
   not positive before it divides. -/
structure Spec where
  root : String
  pointValue : Nat      -- USD per point
  perPoint : Nat        -- ticks per point

def nanosPerPoint : Nat := 1_000_000_000
def maxPoints : Nat := 1_000

namespace Spec
def tick (s : Spec) : Nat := s.pointValue * 10_000 / s.perPoint
def tickNanos (s : Spec) : Nat := nanosPerPoint / s.perPoint
def exact (s : Spec) : Bool :=
  0 < s.pointValue && 0 < s.perPoint && s.perPoint % 32 == 0 &&
  s.pointValue * 10_000 % s.perPoint == 0 && nanosPerPoint % s.perPoint == 0

def priceFromTicks (s : Spec) (t : Nat) : Option Nat :=
  if t = 0 ∨ t > maxPoints * s.perPoint then none else some (t * s.tick)
def ticksOf (s : Spec) (p : Nat) : Option Nat := if p = 0 ∨ p % s.tick ≠ 0 then none else some (p / s.tick)
def priceFromNanos (s : Spec) (n : Nat) : Option Nat :=
  if n = 0 ∨ n % s.tickNanos ≠ 0 then none else s.priceFromTicks (n / s.tickNanos)
def nanosFromPrice (s : Spec) (p : Nat) : Option Nat :=
  match s.ticksOf p with
  | some t => if t > maxPoints * s.perPoint then none else some (t * s.tickNanos)
  | none => none
end Spec

/-- The table in contract_spec.hpp; formal/check.py compares the two. -/
def contracts : List Spec :=
  [⟨"ZT", 2000, 256⟩, ⟨"ZF", 1000, 128⟩, ⟨"ZN", 1000, 64⟩, ⟨"TN", 1000, 64⟩, ⟨"ZB", 1000, 32⟩, ⟨"UB", 1000, 32⟩] ++
  ["20U", "25U", "30U", "35U", "40U", "45U", "50U", "55U", "60U", "65U", "70U"].map (⟨·, 1000, 128⟩)

theorem every_contract_is_exact : ∀ s ∈ contracts, s.exact := by decide

theorem mul_div_pos {a b : Nat} (hb : 0 < b) (ha : 0 < a) (h : a % b = 0) : 0 < a / b :=
  Nat.div_pos (Nat.le_of_dvd ha (Nat.dvd_of_mod_eq_zero h)) hb

theorem tick_pos {s : Spec} (e : s.exact) : 0 < s.tick ∧ 0 < s.tickNanos := by
  simp only [Spec.exact, Bool.and_eq_true, decide_eq_true_eq, beq_iff_eq] at e
  exact ⟨mul_div_pos e.1.1.1.2 (by omega) e.1.2, mul_div_pos e.1.1.1.2 (by decide) e.2⟩

/-- A whole tick is worth exactly its share of the point: the conversion loses nothing. -/
theorem tick_is_exact {s : Spec} (e : s.exact) : s.tick * s.perPoint = s.pointValue * 10_000 := by
  simp only [Spec.exact, Bool.and_eq_true, decide_eq_true_eq, beq_iff_eq] at e
  exact Nat.div_mul_cancel (Nat.dvd_of_mod_eq_zero e.1.2)

/-- ticks -> price -> ticks gives back the ticks. -/
theorem ticks_round_trip {s : Spec} (e : s.exact) {t p : Nat} (h : s.priceFromTicks t = some p) : s.ticksOf p = some t := by
  have tp := (tick_pos e).1
  simp only [Spec.priceFromTicks] at h
  split at h
  · cases h
  · rename_i n
    simp only [Option.some.injEq] at h; subst h
    have : t * s.tick ≠ 0 := Nat.mul_ne_zero (by omega) (by omega)
    simp [Spec.ticksOf, this, Nat.mul_div_cancel _ tp]

/-- A market-data quote -> price -> quote gives back the quote, to the billionth. -/
theorem nanos_round_trip {s : Spec} (e : s.exact) {n p : Nat} (h : s.priceFromNanos n = some p) : s.nanosFromPrice p = some n := by
  simp only [Spec.priceFromNanos] at h
  split at h
  · cases h
  · rename_i c
    have back := ticks_round_trip e h
    have small : ¬ n / s.tickNanos > maxPoints * s.perPoint := by
      intro big; simp [Spec.priceFromTicks, big] at h
    simp only [Spec.nanosFromPrice, back, if_neg small, Option.some.injEq]
    exact Nat.div_mul_cancel (Nat.dvd_of_mod_eq_zero (by omega))

/-- Two different quotes never become the same price. -/
theorem nanos_injective {s : Spec} (e : s.exact) {a b p : Nat} (ha : s.priceFromNanos a = some p)
    (hb : s.priceFromNanos b = some p) : a = b := by
  have := (nanos_round_trip e ha).symm.trans (nanos_round_trip e hb)
  simpa using this

/-- Prices stay far inside 64 bits. -/
theorem price_bound {s : Spec} (e : s.exact) (v : s.pointValue ≤ 2000) {t p : Nat} (h : s.priceFromTicks t = some p) :
    p ≤ 20_000_000_000 := by
  simp only [Spec.priceFromTicks] at h
  split at h
  · cases h
  · simp only [Option.some.injEq] at h; subst h
    calc t * s.tick ≤ (maxPoints * s.perPoint) * s.tick := Nat.mul_le_mul_right _ (by omega)
      _ = maxPoints * (s.pointValue * 10_000) := by rw [← tick_is_exact e, Nat.mul_assoc, Nat.mul_comm s.perPoint]
      _ ≤ 20_000_000_000 := by simp only [maxPoints]; omega

/-- With the argument "prices", reads "root nanos" lines and prints the price and the way back; else the table. -/
partial def loop (h : IO.FS.Stream) : IO Unit := do
  let l ← h.getLine
  if l.isEmpty then return
  match l.trimAscii.toString.splitOn " " with
  | [root, n] =>
    let p := do
      let s ← contracts.find? (fun c : Spec => c.root == root)
      let p ← s.priceFromNanos (← n.toNat?)
      return s!"{p} {(s.nanosFromPrice p).getD 0}"
    IO.println (p.getD "none")
    loop h
  | _ => throw (IO.userError s!"bad line: {l}")

def main (args : List String) : IO Unit := do
  if args == ["prices"] then loop (← IO.getStdin)
  else for s in contracts do IO.println s!"{s.root} {s.pointValue} {s.perPoint} {s.tick} {s.tickNanos}"
