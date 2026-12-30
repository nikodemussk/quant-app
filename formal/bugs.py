"""Bugs planted by eval.py. The list was fixed and committed before the first run; after it the checks were improved, not
the bugs (docs/FORMAL.md has both results).

Each bug is a plausible slip. Where it makes sense it is planted in the TLA+ model, in the Lean model and in the C++ code,
as an exact piece of text and its replacement. `claim` names the TLA+ claims (models.py) that are asked again."""
from __future__ import annotations

from dataclasses import dataclass

Edit = tuple[str, str, str]  # file, old text, new text


@dataclass(frozen=True)
class Bug:
    name: str
    what: str
    claims: tuple[str, ...] = ()
    tla: Edit | None = None
    lean: Edit | None = None
    cpp: tuple[Edit, ...] = ()


MM, RING, SHM, EJ = "application/market_maker.hpp", "platform/spsc_ring.hpp", "platform/shm_ring.hpp", "adapters/outbound/journal/engine_journal.hpp"
SPEC, POS, ORD, DOG = "domain/instruments/contract_spec.hpp", "domain/position/position.hpp", "domain/orders/order.hpp", "apps/mm_engine/warm_watchdog.hpp"
LIFE = ("orders-prices", "orders-sizes", "orders-both")

BUGS = [
    # ---- rings
    Bug("ring-one-too-many", "the ring takes one element more than it has room for", ("spsc-2",),
        ("SpscRing.tla", "Full(t) == (head - t) % W = Cap", "Full(t) == (head - t) % W = Cap + 1"),
        ("Ring.lean", "p := if s.head - s.cTail = cap then", "p := if s.head - s.cTail = cap + 1 then"),
        ((RING, "if (head - cached_tail_ == Capacity) {", "if (head - cached_tail_ == Capacity + 1) {"),)),
    Bug("ring-no-recheck", "after re-reading the consumer's index, a full ring is written anyway", ("spsc-2",),
        ("SpscRing.tla", 'IF Full(tail) THEN "idle" ELSE IF StoreBuffer', "IF StoreBuffer"),
        ("Ring.lean", "p := if s.head - s.tail = cap then .idle else .write", "p := .write"),
        ((RING, "            if (head - cached_tail_ == Capacity) return false;\n", ""),)),
    Bug("ring-frees-early", "the consumer gives the slot back before it has read it", ("spsc-2",),
        ("SpscRing.tla", 'Release == /\\ c = "free"', 'Release == /\\ c \\in {"reading", "free"}'),
        ("Ring.lean", "| release (s) : s.c = .free →", "| release (s) : s.c = .reading ∨ s.c = .free →"),
        ((RING, "        out = buf_[tail & (Capacity - 1)];\n        tail_.store(tail + 1, std::memory_order_release);\n",
                "        tail_.store(tail + 1, std::memory_order_release);\n        out = buf_[tail & (Capacity - 1)];\n"),)),
    Bug("ring-relaxed", "the producer's index may become visible before the data (relaxed instead of release)", ("spsc-2",),
        ("SpscRing.tla", 'THEN "early" ELSE "write"\n        /\\ UNCHANGED', 'THEN "early" ELSE "early"\n        /\\ UNCHANGED'),
        None, ((RING, "head_.store(head + 1, std::memory_order_release)", "head_.store(head + 1, std::memory_order_relaxed)"),)),
    Bug("shm-forgets-padding", "the space check forgets the padding at the end of the file", ("shm-8", "shm-crashes"),
        ("ShmRing.tla", "ELSE ToEnd + p.len\n", "ELSE p.len\n"), None,
        ((SHM, "need <= to_end ? need : to_end + need;", "need;"),)),
    Bug("shm-tail-without-padding", "the published position leaves the padding out", ("shm-8", "shm-crashes"),
        ("ShmRing.tla", "tail' = tail + p.i + p.len", "tail' = tail + p.len"), None,
        ((SHM, "            tail += to_end;\n", ""),)),
    Bug("shm-frees-early", "the reader frees the batch before it has worked through it", ("shm-8", "shm-crashes"),
        ("ShmRing.tla", "c' = [CIdle EXCEPT !.at = \"next\", !.h = head, !.t = tail]\n         /\\ head < tail\n         /\\ UNCHANGED <<mem, head, ",
         "c' = [CIdle EXCEPT !.at = \"next\", !.h = head, !.t = tail]\n         /\\ head < tail /\\ head' = tail\n         /\\ UNCHANGED <<mem, "), None,
        ((SHM, "        std::size_t n = 0;\n        auto* d", "        std::size_t n = 0;\n        head_ref().store(tail, std::memory_order_release);\n        auto* d"),)),
    # ---- journal and recovery
    Bug("journal-keeps-torn-tail", "a restart writes behind the half-written record instead of cutting it off", ("journal",),
        ("Journal.tla", "Cut(f) == Valid(f)", "Cut(f) == f"), None,
        ((EJ, "cut(r.valid_bytes); seq_", "cut(r.valid_bytes + r.torn_bytes); seq_"),)),
    Bug("journal-forgets-last-id", "a restart starts again at order id 1", ("journal",),
        ("Journal.tla", "IF ClockIds /\\ deaths * 10 > MaxId(Sent(v)) THEN deaths * 10 ELSE", "IF TRUE THEN 0 ELSE"), None, ((EJ, "                last_id = r.id;\n", ""),)),
    Bug("journal-tells-first", "telemetry reports a fill before the journal has it", ("journal",),
        ("Journal.tla", 'Tell == /\\ st = "run" /\\ buf = <<>> /\\', 'Tell == /\\ st = "run" /\\')),
    Bug("journal-loses-open-orders", "a restart does not close the old engine's orders in the journal", ("journal",),
        ("Journal.tla", "IN buf' = Cancelled(left, Fills(v))", "IN buf' = <<>>")),
    # ---- watchdog
    Bug("watchdog-does-not-kill", "a lost warm path is noticed but the kill switch stays off", ("watchdog",),
        ("Watchdog.tla", "IF lost THEN <<TRUE, epoch + 1, blind>>", "IF lost THEN <<killed, epoch + 1, blind>>")),
    Bug("watchdog-trusts-old-stamp", "the stamp a dead process left behind counts as a sign of life", ("watchdog",),
        ("Watchdog.tla", '/\\ wd\' = "Waiting" /\\ last\' = stamp', '/\\ wd\' = "Up" /\\ last\' = stamp'), None,
        ((DOG, "State state_{State::Waiting};", "State state_{State::Up};"),)),
    Bug("watchdog-rearm-unchecked", "a re-arm is obeyed although the warm path is lost", ("watchdog",),
        ("Watchdog.tla", 'ELSE IF w # "Up" \\/ (Epoch', 'ELSE IF (Epoch')),
    # ---- order flow
    Bug("orders-no-chase", "a stop does not send a cancel after an order that is still on its way", LIFE,
        ("OrderFlow.tla", "ELSE IF StrictPull /\\ ~o.chased", "ELSE IF FALSE /\\ ~o.chased"), None,
        ((MM, "        if (cfg_.strict_pull) for (Order* o : {&bid_, &ask_, &bid2_, &ask2_}) chase(*o, ts);\n", ""),)),
    Bug("orders-chased-seen-as-live", "an order with a cancel behind it counts as an ordinary live order", LIFE,
        ("OrderFlow.tla", "again == ~late /\\ StrictPull", "again == ~late /\\ FALSE"), None,
        ((MM, "        if (is_quote(o) && (o->cancel_chased || (cfg_.strict_pull && !may_quote()))) send_cancel(*o, r.ts);\n", ""),)),
    Bug("orders-fill-forgets-cancel", "a partial fill makes an order with a pending cancel look live again", LIFE,
        ("OrderFlow.tla", 'IF o.st \\in {"PendingCancel", "PendingReplace"} THEN o.st', 'IF o.st = "PendingReplace" THEN o.st'), None,
        ((MM, "(o->state == OrderState::PendingCancel || o->state == OrderState::PendingReplace)", "(o->state == OrderState::PendingReplace)"),)),
    Bug("orders-replace-keeps-size", "a confirmed replace does not take over the new size", LIFE,
        ("OrderFlow.tla", '!.leaves = IF r.k \\in {"Fill", "Replaced"} THEN', '!.leaves = IF r.k = "Fill" THEN'), None,
        ((MM, "                o->leaves = r.leaves;\n                apply(*o, OrderState::Live, r);", "                apply(*o, OrderState::Live, r);"),)),
    Bug("orders-late-report", "a late report for a finished order is not ignored", LIFE,
        ("OrderFlow.tla", 'S = {} \\/ (Terminal(o.st) /\\ r.k # "Fill")', "S = {}"), None,
        ((MM, "        if (is_terminal(o->state) && r.type != ExecType::Fill) return;  // late report for a finished order\n", ""),)),
    Bug("orders-table-no-fill", "the state machine forbids a fill while a cancel is pending", LIFE,
        ("OrderStates.tla", '-> {"Cancelled", "PartiallyFilled", "Filled"}', '-> {"Cancelled", "PartiallyFilled"}'),
        ("OrderState.lean", "| .PendingCancel, t => t == .Cancelled || t == .PartiallyFilled || t == .Filled", "| .PendingCancel, t => t == .Cancelled || t == .PartiallyFilled"),
        ((ORD, "to == S::Cancelled || to == S::PartiallyFilled || to == S::Filled;\n        case S::Filled", "to == S::Cancelled || to == S::PartiallyFilled;\n        case S::Filled"),)),
    Bug("orders-table-revives", "the state machine lets a finished order come back to life", LIFE,
        ("OrderStates.tla", '[] OTHER                    -> {"PendingNew"}', '[] OTHER                    -> {"PendingNew", "Live"}'),
        ("OrderState.lean", "| .Rejected, t => t == .PendingNew", "| .Rejected, t => t == .PendingNew || t == .Live"),
        ((ORD, "case S::Rejected: return to == S::PendingNew;", "case S::Rejected: return to == S::PendingNew || to == S::Live;"),)),
    Bug("limit-ignores-position", "the position check looks at the new order alone", ("fix-count-in-flight",),
        ("OrderFlow.tla", "before == pos + Others(s)", "before == Others(s)"),
        ("Exposure.lean", "0 ≤ q → s.worst + q ≤ limit →", "0 ≤ q → s.may.sum + q ≤ limit →"),
        (("domain/risk/pre_trade_risk.hpp", "worst = position.v + sign(o.side) * o.qty.v", "worst = sign(o.side) * o.qty.v"),)),
    # ---- arithmetic
    Bug("books-sell-adds-cost", "cash is reduced on sales as well as on purchases", (), None,
        ("Ledger.lean", "cash   := b.cash - sgn f * f.px * f.qty", "cash   := b.cash - f.px * f.qty"),
        ((POS, "cash_e4_ -= s * px.v * qty.v;", "cash_e4_ -= px.v * qty.v;"),)),
    Bug("books-fee-per-fill", "the fee is charged per fill instead of per share", (), None,
        ("Ledger.lean", "b.fees + f.fee * f.qty", "b.fees + f.fee"),
        ((POS, "fees_e4_ += fee_per_share_e4 * qty.v;", "fees_e4_ += fee_per_share_e4;"),)),
    Bug("price-off-grid", "a quote between two ticks is rounded instead of refused", (), None,
        ("Contract.lean", "if n = 0 ∨ n % s.tickNanos ≠ 0 then none", "if n = 0 then none"),
        ((SPEC, "if (nanos <= 0 || nanos % tick_nanos() != 0)", "if (nanos <= 0)"),)),
    Bug("price-unbounded", "the largest price is not checked", (), None,
        ("Contract.lean", "if t = 0 ∨ t > maxPoints * s.perPoint then none", "if t = 0 then none"),
        ((SPEC, "if (ticks <= 0 || ticks > kMaxPoints * ticks_per_point) return std::nullopt;\n        return Price{ticks", "if (ticks <= 0) return std::nullopt;\n        return Price{ticks"),)),
    Bug("price-wrong-contract", "the 2-year note is entered with the tick of the 5-year", (), None,
        ("Contract.lean", '⟨"ZT", 2000, 256⟩', '⟨"ZT", 2000, 128⟩'), ((SPEC, '"2-Year T-Note", 2\'000, 256,', '"2-Year T-Note", 2\'000, 128,'),)),
]

# Slips in the fix itself (MarketMakerConfig::count_in_flight), added with it, after the counts in docs/FORMAL.md were made.
RISK = "domain/risk/pre_trade_risk.hpp"
BUGS += [
    Bug("fix-forgets-replace-size", "the size a replace asks for is not counted", ("fix-count-in-flight", "fix-count-in-flight-ladder", "fix-count-in-flight-buys"),
        ("OrderFlow.tla", "THEN Max(ord[x].leaves, 0) + ord[x].pq ELSE", "THEN Max(ord[x].leaves, 0) ELSE"),
        cpp=((RISK, "o.leaves.v + (o.state == OrderState::PendingReplace ? o.pending_qty.v : 0)", "o.leaves.v"),)),
    Bug("fix-forgets-own-rest", "what the replaced order can still fill is not counted", ("fix-count-in-flight",),
        ("OrderFlow.tla", "IF CountInFlight /\\ Working(ord[s].st) THEN Side(s) * ord[s].leaves ELSE 0", "0"),
        cpp=((MM, "if (x->side == o.side) open += may_still_fill(*x);  //", "if (x == &o) continue;\n            if (x->side == o.side) open += may_still_fill(*x);  //"),)),
    Bug("fix-forgets-new-price", "the price a replace is moving to is not looked at", ("fix-count-in-flight",),
        ("OrderFlow.tla", "/\\ (ord[o].pq > 0 => ~Crosses(s, px, ord[o].ppx))", ""),
        cpp=((RISK, " || (other.state == OrderState::PendingReplace && crosses(other.pending_price))", ""),)),
]

# The same for a lowered limit and a position beyond it.
BUGS += [
    Bug("lower-pulls-nothing", "a lower limit does not touch the quotes that rest", ("limit-lowered", "limit-lowered-ladder"),
        ("OrderFlow.tla", "PullAll(ord, req, {s \\in Quotes : OverLimit(Side(s), LowerTo)})", "<<ord, req>>"),
        cpp=((MM, "if (lowered) pull_what_passes_the_limit(ts);", ""),)),
    Bug("lower-ignores-in-flight", "only resting quotes are looked at", ("limit-lowered", "limit-lowered-ladder"),
        ("OrderFlow.tla", "MayFill(o) == IF Free(o.st) THEN 0", "MayFill(o) == IF ~Working(o.st) THEN 0"),
        cpp=((MM, "{ send_cancel(*o, ts); chase(*o, ts); }", "send_cancel(*o, ts);"),)),
    Bug("limit-refuses-reducing", "a position beyond the limit may not be made smaller", ("limit-lowered", "limit-lowered-ladder"),
        ("OrderFlow.tla", " \\/ (Abs(after) < Abs(before) /\\ after * before > 0)", ""),
        cpp=((RISK, " && !works_down(position.v, worst)", ""),)),
    Bug("limit-lets-it-flip", "too large on the other side counts as smaller", (),
        cpp=((RISK, "before > 0 ? after > 0 && after < before : after < 0 && after > before", "std::llabs(after) < std::llabs(before)"),)),
]

# Flatten, the re-arm and the order ids after a crash.
BUGS += [
    Bug("flatten-does-not-wait", "the flatten leaves while our quotes can still trade", ("orders-flatten",),
        ("OrderFlow.tla", "/\\ Waiting /\\ AllBack /\\", "/\\ Waiting /\\"),
        cpp=((MM, "if (!o->free()) return false;\n        flattening_ = false;", "if (o == &flat_ && !o->free()) return false;\n        flattening_ = false;"),)),
    Bug("flatten-quotes-on", "quotes go out while a flatten waits", (),
        cpp=((MM, "!enabled_ || !feed_ok_ || flattening_", "!enabled_ || !feed_ok_"),)),
    Bug("flatten-stuck", "nobody looks again when a cancel is confirmed", ("orders-flatten-goes-out",),
        ("OrderFlow.tla", "\\/ FlattenSend \\/ Report", "\\/ Report"),
        cpp=((MM, "        if (flattening_) [[unlikely]] (void)flatten_when_clear(r.ts);\n", ""),)),
    Bug("rearm-ignores-the-kill", "a re-arm clears a kill its giver has not seen", ("watchdog",),
        ("Watchdog.tla", " \\/ (EpochInRearm /\\ c.saw # s[2])", "")),
    Bug("ids-from-the-journal", "after a crash the ids go on after the last one in the journal", ("live-ids",),
        ("Journal.tla", "IF ClockIds /\\ deaths * 10 > MaxId(Sent(v)) THEN deaths * 10 ELSE", "IF FALSE THEN 0 ELSE"),
        cpp=((EJ, "return last_in_journal > by_clock ? last_in_journal : by_clock;", "return last_in_journal + 0 * by_clock;"),)),
]

# Edits that change nothing that matters. A check that complains about one of these raises a false alarm.
HARMLESS = [
    Bug("ring-full-test-with->=", "at least full instead of exactly full", ("spsc-2",),
        ("SpscRing.tla", "Full(t) == (head - t) % W = Cap", "Full(t) == (head - t) % W >= Cap"),
        ("Ring.lean", "p := if s.head - s.cTail = cap then", "p := if s.head - s.cTail ≥ cap then")),
    Bug("ring-always-refreshes", "the producer re-reads the consumer's index every time", ("spsc-2",),
        ("SpscRing.tla", 'IF Full(cTail) THEN "refresh" ELSE IF StoreBuffer THEN "early" ELSE "write"\n        /\\ UNCHANGED', '"refresh"\n        /\\ UNCHANGED'),
        ("Ring.lean", "p := if s.head - s.cTail = cap then .refresh else .write }", "p := .refresh }")),
    Bug("ring-half-full", "the producer gives up when one place is still free", ("spsc-2",),
        ("SpscRing.tla", 'IF Full(tail) THEN "idle"', 'IF Full(tail) \\/ Full(tail - 1) THEN "idle"'),
        ("Ring.lean", "p := if s.head - s.tail = cap then .idle", "p := if s.head - s.tail = cap ∨ s.head - s.tail + 1 = cap then .idle")),
    Bug("table-drops-unused", "a transition nobody uses is forbidden", LIFE,
        ("OrderStates.tla", '"Filled", "Rejected", "PendingReplace"}', '"Filled", "Rejected"}'),
        ("OrderState.lean", " || t == .Rejected || t == .PendingReplace\n", " || t == .Rejected\n")),
]
