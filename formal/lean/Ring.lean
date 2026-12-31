/- platform/spsc_ring.hpp for every capacity, any data and any number of messages. The same steps as SpscRing.tla,
   which checks a few small capacities only. Indices are natural numbers here; that size_t may wrap is checked there. -/
inductive P | idle | refresh | write | writing | publish deriving DecidableEq
inductive C | idle | read | reading | free deriving DecidableEq

structure St (α : Type) where
  head : Nat := 0
  tail : Nat := 0
  cTail : Nat := 0
  cHead : Nat := 0
  buf : Nat → Option α := fun _ => none
  p : P := .idle
  c : C := .idle
  got : List (Option α) := []

variable {α : Type}

def putAt (f : Nat → Option α) (i : Nat) (v : Option α) : Nat → Option α := fun j => if j = i then v else f j

/-- `x n` is the n-th message the producer wants to send. -/
inductive Step (cap : Nat) (x : Nat → α) : St α → St α → Prop
  | push (s) : s.p = .idle → Step cap x s { s with p := if s.head - s.cTail = cap then .refresh else .write }
  | refresh (s) : s.p = .refresh → Step cap x s { s with cTail := s.tail, p := if s.head - s.tail = cap then .idle else .write }
  | writeBegin (s) : s.p = .write → Step cap x s { s with p := .writing }
  | writeEnd (s) : s.p = .writing → Step cap x s { s with buf := putAt s.buf (s.head % cap) (some (x s.head)), p := .publish }
  | publish (s) : s.p = .publish → Step cap x s { s with head := s.head + 1, p := .idle }
  | pop (s) : s.c = .idle → s.cHead ≠ s.tail → Step cap x s { s with c := .read }
  | popRefresh (s) : s.c = .idle → s.cHead = s.tail →
      Step cap x s { s with cHead := s.head, c := if s.head = s.tail then .idle else .read }
  | readBegin (s) : s.c = .read → Step cap x s { s with c := .reading }
  | readEnd (s) : s.c = .reading → Step cap x s { s with got := s.got ++ [s.buf (s.tail % cap)], c := .free }
  | release (s) : s.c = .free → Step cap x s { s with tail := s.tail + 1, c := .idle }

inductive Reach (cap : Nat) (x : Nat → α) : St α → Prop
  | init : Reach cap x {}
  | step {s t} : Reach cap x s → Step cap x s t → Reach cap x t

def taken (s : St α) : Nat := if s.c = .free then s.tail + 1 else s.tail

structure Safe (cap : Nat) (x : Nat → α) (s : St α) : Prop where
  order : s.cTail ≤ s.tail ∧ s.tail ≤ s.cHead ∧ s.cHead ≤ s.head ∧ s.head ≤ s.cTail + cap
  room  : s.p = .write ∨ s.p = .writing ∨ s.p = .publish → s.head < s.cTail + cap
  some_ : s.c = .read ∨ s.c = .reading ∨ s.c = .free → s.tail < s.cHead
  data  : ∀ i, s.tail ≤ i → i < s.head → s.buf (i % cap) = some (x i)
  fresh : s.p = .publish → s.buf (s.head % cap) = some (x s.head)
  got   : s.got = (List.range (taken s)).map (fun i => some (x i))

theorem slots_differ {a b cap : Nat} (h1 : a < b) (h2 : b < a + cap) : a % cap ≠ b % cap := by
  intro h
  have h3 : (b - a) % cap = 0 := Nat.sub_mod_eq_zero_of_mod_eq h.symm
  rw [Nat.mod_eq_of_lt (by omega)] at h3
  omega

theorem inv_step {cap : Nat} {x : Nat → α} {s t : St α} (h : Safe cap x s) (st : Step cap x s t) : Safe cap x t := by
  obtain ⟨order, room, some_, data, fresh, got⟩ := h
  cases st with
  | push hp =>
    refine ⟨order, ?_, some_, data, ?_, got⟩
    · intro _; simp only at *; split at * <;> simp_all <;> omega
    · intro h; simp only at h; split at h <;> cases h
  | refresh hp =>
    refine ⟨by simp only; omega, ?_, some_, data, ?_, got⟩
    · intro _; simp only at *; split at * <;> simp_all <;> omega
    · intro h; simp only at h; split at h <;> cases h
  | writeBegin hp => exact ⟨order, fun _ => room (.inl hp), some_, data, by simp, got⟩
  | writeEnd hp =>
    have r := room (.inr (.inl hp))
    refine ⟨order, fun _ => r, some_, ?_, by simp [putAt], got⟩
    intro i h1 h2
    have : i % cap ≠ s.head % cap := slots_differ h2 (by simp only at h1; omega)
    simp only [putAt, if_neg this]
    exact data i h1 h2
  | publish hp =>
    have r := room (.inr (.inr hp))
    refine ⟨by simp only; omega, by simp, some_, ?_, by simp, got⟩
    intro i h1 h2
    by_cases e : i = s.head
    · subst e; exact fresh hp
    · exact data i h1 (by simp only at h2; omega)
  | pop hc hn => exact ⟨order, room, fun _ => by simp only; omega, data, fresh, by simp_all [taken]⟩
  | popRefresh hc he =>
    refine ⟨by simp only; omega, room, ?_, data, fresh, ?_⟩
    · intro _; simp only at *; split at * <;> simp_all <;> omega
    · simp only [taken] at *; split <;> simp_all
  | readBegin hc => exact ⟨order, room, fun _ => some_ (.inl hc), data, fresh, by simp_all [taken]⟩
  | readEnd hc =>
    have r := some_ (.inr (.inl hc))
    refine ⟨order, room, fun _ => r, data, fresh, ?_⟩
    have d := data s.tail (Nat.le_refl _) (by omega)
    simp_all [taken, List.range_succ]
  | release hc =>
    have r := some_ (.inr (.inr hc))
    refine ⟨by simp only; omega, room, by simp, ?_, fresh, by simp_all [taken]⟩
    intro i h1 h2
    exact data i (by simp only at h1; omega) h2

theorem inv {cap : Nat} {x : Nat → α} {s : St α} (h : Reach cap x s) : Safe cap x s := by
  induction h with
  | init => exact ⟨by simp, by simp, by simp, by simp, by simp, by simp [taken]⟩
  | step _ st ih => exact inv_step ih st

/-- What comes out is what went in: nothing lost, repeated, reordered or half-written. -/
theorem fifo {cap : Nat} {x : Nat → α} {s : St α} (h : Reach cap x s) :
    ∃ n, n ≤ s.head ∧ s.got = (List.range n).map (fun i => some (x i)) := by
  refine ⟨taken s, ?_, (inv h).got⟩
  have := (inv h).order; have := (inv h).some_
  unfold taken; split
  · rename_i e; have := (inv h).some_ (.inr (.inr e)); omega
  · omega

/-- The two threads are never in the same slot at the same time. -/
theorem no_race {cap : Nat} {x : Nat → α} {s : St α} (h : Reach cap x s) (w : s.p = .writing) (r : s.c = .reading) :
    s.head % cap ≠ s.tail % cap := by
  have i := inv h
  have := i.order; have := i.room (.inr (.inl w)); have := i.some_ (.inr (.inl r))
  exact fun e => slots_differ (a := s.tail) (b := s.head) (by omega) (by omega) e.symm

theorem bounded {cap : Nat} {x : Nat → α} {s : St α} (h : Reach cap x s) : s.head - s.tail ≤ cap := by
  have := (inv h).order; omega
