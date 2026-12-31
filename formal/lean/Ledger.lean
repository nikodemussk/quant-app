/- The books: domain/position/position.hpp (on_fill) and SymbolState::apply in the engine journal, over unbounded
   integers, and the bound under which 64 bits are enough. -/
structure Fill where
  buy : Bool
  px  : Int
  qty : Int
  fee : Int
  deriving Repr

@[ext] structure Book where
  shares : Int := 0
  cash   : Int := 0
  fees   : Int := 0
  volume : Int := 0
  deriving Repr, DecidableEq

def sgn (f : Fill) : Int := if f.buy then 1 else -1

def Book.onFill (b : Book) (f : Fill) : Book :=
  { shares := b.shares + sgn f * f.qty
    cash   := b.cash - sgn f * f.px * f.qty
    fees   := b.fees + f.fee * f.qty
    volume := b.volume + f.qty }

def replay (b : Book) (fs : List Fill) : Book := fs.foldl Book.onFill b

/-- A crash changes nothing: replaying what was journalled and carrying on gives the books of a run without one. -/
theorem crash_is_invisible (before after : List Fill) :
    replay {} (before ++ after) = replay (replay {} before) after := by
  simp [replay, List.foldl_append]

theorem onFill_comm (b : Book) (f g : Fill) : (b.onFill f).onFill g = (b.onFill g).onFill f := by
  ext <;> simp only [Book.onFill] <;> omega

/-- The books do not depend on the order in which fills are booked. -/
theorem order_does_not_matter {xs ys : List Fill} (h : xs.Perm ys) : ∀ b, replay b xs = replay b ys := by
  induction h with
  | nil => intro b; rfl
  | cons f _ ih => intro b; exact ih (b.onFill f)
  | swap f g l => intro b; simp only [replay, List.foldl_cons, onFill_comm]
  | trans _ _ h1 h2 => intro b; exact (h1 b).trans (h2 b)

/-- What one fill has earned when the market is at `m`. -/
def gain (m : Int) (f : Fill) : Int := sgn f * f.qty * (m - f.px)

/-- Cash plus shares at the mark is exactly the sum of what every fill earned: nothing is lost to rounding. -/
theorem pnl_is_the_sum_of_gains (m : Int) (fs : List Fill) : ∀ b : Book,
    (replay b fs).cash + (replay b fs).shares * m = b.cash + b.shares * m + (fs.map (gain m)).sum := by
  induction fs with
  | nil => intro b; simp [replay]
  | cons f l ih =>
    intro b
    have h := ih (b.onFill f)
    simp only [replay, List.foldl_cons, List.map_cons, List.sum_cons] at h ⊢
    rw [h]
    simp only [Book.onFill, gain, Int.mul_sub, Int.add_mul]
    have : sgn f * f.px * f.qty = sgn f * f.qty * f.px := by rw [Int.mul_assoc, Int.mul_comm f.px, ← Int.mul_assoc]
    omega

/-- Once flat, the mark no longer matters: profit is cash. -/
theorem flat_means_cash (m : Int) (fs : List Fill) (flat : (replay {} fs).shares = 0) :
    (replay {} fs).cash = (fs.map (gain m)).sum := by
  have h := pnl_is_the_sum_of_gains m fs {}
  simp [flat] at h
  exact h

/-- Cash cannot overflow: if no fill is worth more than `N`, after `n` fills it is within n * N. -/
theorem cash_bound (N : Int) (fs : List Fill) : ∀ b : Book,
    (∀ f ∈ fs, -N ≤ sgn f * f.px * f.qty ∧ sgn f * f.px * f.qty ≤ N) →
    b.cash - fs.length * N ≤ (replay b fs).cash ∧ (replay b fs).cash ≤ b.cash + fs.length * N := by
  induction fs with
  | nil => intro b _; simp [replay]
  | cons f l ih =>
    intro b h
    have hf := h f (by simp)
    have hl := ih (b.onFill f) (fun g hg => h g (by simp [hg]))
    simp only [replay, List.foldl_cons, List.length_cons] at hl ⊢
    simp only [Book.onFill] at hl ⊢
    have : ((l.length + 1 : Nat) : Int) * N = l.length * N + N := by
      rw [Int.natCast_add, Int.add_mul]; simp
    omega

/-- With the default limit of USD 500,000 an order, 64 bits last for more than 1.8 billion fills. -/
theorem cash_fits_in_64_bits (fs : List Fill) (n : fs.length ≤ 1_800_000_000)
    (h : ∀ f ∈ fs, -5_000_000_000 ≤ sgn f * f.px * f.qty ∧ sgn f * f.px * f.qty ≤ 5_000_000_000) :
    -(2 ^ 63) ≤ (replay {} fs).cash ∧ (replay {} fs).cash < 2 ^ 63 := by
  have b := cash_bound 5_000_000_000 fs {} h
  simp only at b
  omega

/-- `lean --run Ledger.lean` reads "buy px qty fee" lines and prints the books after every fill; formal/check.py
    compares them with what the C++ Position prints for the same fills. -/
partial def loop (h : IO.FS.Stream) (b : Book) : IO Unit := do
  let l ← h.getLine
  if l.isEmpty then return
  match (l.trimAscii.toString.splitOn " ").map String.toInt? with
  | [some s, some p, some q, some f] =>
    let b := b.onFill ⟨s == 1, p, q, f⟩
    IO.println s!"{b.shares} {b.cash} {b.fees} {b.volume}"
    loop h b
  | _ => throw (IO.userError s!"bad line: {l}")

def main : IO Unit := do loop (← IO.getStdin) {}
