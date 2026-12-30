/- The order state machine of domain/orders/order.hpp. `lean --run` prints the table for formal/check.py, which
   compares it with the one the C++ code prints. -/
inductive S | Idle | PendingNew | Live | PartiallyFilled | PendingReplace | PendingCancel | Filled | Cancelled | Rejected
  deriving DecidableEq, Repr

def all : List S := [.Idle, .PendingNew, .Live, .PartiallyFilled, .PendingReplace, .PendingCancel, .Filled, .Cancelled, .Rejected]

def can : S → S → Bool
  | .Idle, t => t == .PendingNew
  | .PendingNew, t => t == .Live || t == .Rejected || t == .PartiallyFilled || t == .Filled || t == .Cancelled
  | .Live, t | .PartiallyFilled, t =>
      t == .PartiallyFilled || t == .Filled || t == .PendingCancel || t == .PendingReplace || t == .Cancelled
  | .PendingReplace, t => t == .Live || t == .PartiallyFilled || t == .Filled || t == .Rejected || t == .PendingReplace
  | .PendingCancel, t => t == .Cancelled || t == .PartiallyFilled || t == .Filled
  | .Filled, t | .Cancelled, t | .Rejected, t => t == .PendingNew

def terminal (s : S) : Bool := s == .Filled || s == .Cancelled || s == .Rejected
def working (s : S) : Bool := s == .Live || s == .PartiallyFilled

theorem all_complete (s : S) : s ∈ all := by cases s <;> decide

/-- A finished order is never revived: the slot starts again as a new order. -/
theorem finished_only_restarts (s t : S) (h : terminal s) (c : can s t) : t = .PendingNew := by
  cases s <;> cases t <;> simp_all [terminal, can]

/-- Every state that is not finished can still finish, so no order can get stuck for good. -/
theorem always_a_way_out (s : S) (h : s ≠ .Idle) (n : terminal s = false) : ∃ t, can s t ∧ terminal t := by
  cases s <;> first | contradiction | exact ⟨.Filled, by decide, by decide⟩

/-- A cancel can be sent only for a working order, and nothing but the end or a fill follows it. -/
theorem cancel_is_final (s t : S) (c : can .PendingCancel t) (_ : can s .PendingCancel) :
    working s ∧ (terminal t ∨ t = .PartiallyFilled) := by
  cases s <;> cases t <;> simp_all [terminal, can, working]

/-- The venue may cancel an order on its own while a replace is on its way. This machine forbids it. -/
theorem no_cancel_during_replace : can .PendingReplace .Cancelled = false := by decide

def main : IO Unit := do
  for a in all do for b in all do if can a b then IO.println s!"{(repr a).pretty.drop 2} {(repr b).pretty.drop 2}"
