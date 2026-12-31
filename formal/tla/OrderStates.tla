---------------------------- MODULE OrderStates ----------------------------
(* The order state machine of domain/orders/order.hpp (can_transition).
   formal/check.py compares this table with the one the C++ code prints. *)
States == {"Idle", "PendingNew", "Live", "PartiallyFilled", "PendingReplace",
           "PendingCancel", "Filled", "Cancelled", "Rejected"}

Next_(from) ==
  CASE from = "Idle"            -> {"PendingNew"}
    [] from = "PendingNew"      -> {"Live", "Rejected", "PartiallyFilled", "Filled", "Cancelled"}
    [] from \in {"Live", "PartiallyFilled"}
                                -> {"PartiallyFilled", "Filled", "PendingCancel", "PendingReplace", "Cancelled"}
    [] from = "PendingReplace"  -> {"Live", "PartiallyFilled", "Filled", "Rejected", "PendingReplace"}
    [] from = "PendingCancel"   -> {"Cancelled", "PartiallyFilled", "Filled"}
    [] OTHER                    -> {"PendingNew"}

Can(from, to) == to \in Next_(from)
Terminal(s) == s \in {"Filled", "Cancelled", "Rejected"}
Working(s)  == s \in {"Live", "PartiallyFilled"}
Free(s)     == s = "Idle" \/ Terminal(s)
InFlight(s) == s \in {"PendingNew", "PendingReplace", "PendingCancel"}
=============================================================================
