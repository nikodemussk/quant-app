/- The position limit. PreTradeRisk::check looks at the position and the orders in a working state. TLC shows that this
   is not enough (formal/tla/OrderFlow.tla, PositionLimit); here is the proof that counting everything that may still
   fill is enough, for any number of orders, any sizes and any order of events. One side; the other is its mirror. -/

/-- For each of our buy orders: the most it may still buy. A replace in flight adds its new size to what is left. -/
structure Side where
  pos  : Int := 0
  may  : List Int := []
  deriving Repr

def Side.worst (s : Side) : Int := s.pos + s.may.sum

inductive Step (limit : Int) : Side → Side → Prop
  /-- a new order, or a replace of an order: `q` more may be bought. The check. -/
  | send (s : Side) (q : Int) : 0 ≤ q → s.worst + q ≤ limit → Step limit s { s with may := q :: s.may }
  /-- `f` of what may be bought is bought -/
  | fill (s : Side) (a b : List Int) (m f : Int) : s.may = a ++ m :: b → 0 ≤ f → f ≤ m →
      Step limit s { pos := s.pos + f, may := a ++ (m - f) :: b }
  /-- an order, or the rest of one, is certainly gone -/
  | gone (s : Side) (a b : List Int) (m : Int) : s.may = a ++ m :: b → Step limit s { s with may := a ++ b }
  /-- a sale -/
  | sell (s : Side) (f : Int) : 0 ≤ f → Step limit s { s with pos := s.pos - f }

def Ok (limit : Int) (s : Side) : Prop := s.worst ≤ limit ∧ ∀ m ∈ s.may, 0 ≤ m

theorem step_ok {limit : Int} {s t : Side} (h : Ok limit s) (st : Step limit s t) : Ok limit t := by
  obtain ⟨w, n⟩ := h
  cases st with
  | send q h0 h1 => exact ⟨by simp only [Side.worst, List.sum_cons] at *; omega, by simpa [h0] using n⟩
  | fill a b m f e h0 h1 =>
    rw [e] at n
    refine ⟨by simp only [Side.worst, e, List.sum_append, List.sum_cons] at *; omega, ?_⟩
    intro y hy
    simp only [List.mem_append, List.mem_cons] at hy n
    rcases hy with hy | hy | hy
    · exact n y (.inl hy)
    · omega
    · exact n y (.inr (.inr hy))
  | gone a b m e =>
    rw [e] at n
    have := n m (by simp)
    refine ⟨by simp only [Side.worst, e, List.sum_append, List.sum_cons] at *; omega, ?_⟩
    intro y hy
    simp only [List.mem_append, List.mem_cons] at hy n
    rcases hy with hy | hy
    · exact n y (.inl hy)
    · exact n y (.inr (.inr hy))
  | sell f h0 => exact ⟨by simp only [Side.worst] at *; omega, n⟩

theorem sum_nonneg (l : List Int) (h : ∀ m ∈ l, 0 ≤ m) : 0 ≤ l.sum := by
  induction l with
  | nil => simp
  | cons a l ih =>
    have := h a (by simp); have := ih (fun m hm => h m (by simp [hm]))
    simp only [List.sum_cons]; omega

inductive Reach (limit : Int) : Side → Prop
  | init (p : Int) : p ≤ limit → Reach limit { pos := p }
  | step {s t} : Reach limit s → Step limit s t → Reach limit t

/-- However the fills fall, the position stays inside the limit. -/
theorem position_limit {limit : Int} {s : Side} (h : Reach limit s) : s.pos ≤ limit := by
  have ok : Ok limit s := by
    induction h with
    | init p hp => exact ⟨by simpa [Side.worst] using hp, by simp⟩
    | step _ st ih => exact step_ok ih st
  have := sum_nonneg s.may ok.2
  have := ok.1
  simp only [Side.worst] at this
  omega

/-- The check as it is in the code: position plus the new size, whatever the order being replaced may still fill. -/
theorem the_code's_check_is_not_enough :
    ∃ pos resting new limit : Int, 0 ≤ resting ∧ 0 ≤ new ∧ pos + new ≤ limit ∧ limit < pos + resting + new :=
  ⟨1800, 200, 200, 2000, by decide⟩
