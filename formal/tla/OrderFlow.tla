----------------------------- MODULE OrderFlow -----------------------------
(* Our orders between the market maker (application/market_maker.hpp) and a venue that behaves like
   adapters/outbound/sim_venue. Messages travel both ways in order, but take time, so the two sides
   never see the same moment: a fill can cross a cancel, a replace can cross a fill.

   One step here is one message handled on one side. What the quoter wants is left open: any price and size
   may be wanted at any time, so whatever holds here holds for every quoting policy.

   Not modelled: the fair-value collar, the throttle (it only delays), fees, the index hedge, the auction. *)
EXTENDS Integers, Sequences, FiniteSets, OrderStates

CONSTANTS
  Quotes,           \* the slots in use: subset of {"bid", "bid2", "ask"}
  Prices, Sizes,    \* what a quote may ask for
  MaxPos,           \* RiskLimits::max_position at the start
  LowerTo,          \* the operator may lower it to this once; 0 = never
  MaxSent,          \* bound: orders and replaces sent in one run
  StrictPull,       \* MarketMakerConfig::strict_pull (on in mm_engine, fix_client, paper_trader --pull-on-gap)
  WithFlatten,      \* the operator's Flatten may be used
  CountInFlight,    \* MarketMakerConfig::count_in_flight (off by default): the checks also count orders in flight
  VenueMayCancel    \* the venue may cancel an order on its own

VARIABLES
  ord,              \* slot -> what the market maker believes
  pos,              \* Position::shares
  killed, enabled, breach,
  sent,             \* orders and replaces sent; also the last order id
  req, rep,         \* messages on their way to the venue, and reports on their way back
  rest,             \* orders resting at the venue
  crossed,          \* our own buy and sell met at the venue
  flat,             \* the position the last Flatten was sent for, 0 = none sent since quoting was last switched on
  lim               \* the position limit now
vars == <<ord, pos, killed, enabled, breach, sent, req, rep, rest, crossed, flat, lim>>

Slots == Quotes \cup {"flat"}
Side(s) == IF s \in {"bid", "bid2"} THEN 1 ELSE -1
Abs(x) == IF x < 0 THEN -x ELSE x
Max(a, b) == IF a > b THEN a ELSE b
None == [id |-> 0, st |-> "Idle", side |-> 0, px |-> 0, leaves |-> 0, ppx |-> 0, pq |-> 0, chased |-> FALSE]

Init == /\ ord = [s \in Slots |-> None]
        /\ pos = 0 /\ killed = FALSE /\ enabled = TRUE /\ breach = FALSE
        /\ sent = 0 /\ req = <<>> /\ rep = <<>> /\ rest = {} /\ crossed = FALSE /\ flat = 0 /\ lim = MaxPos

Waiting  == ord["flat"].chased           \* a Flatten is not done yet
MayQuote == enabled /\ ~killed /\ ~Waiting
Forget(o) == [o EXCEPT !["flat"].chased = FALSE]

(* ---- PreTradeRisk::check, the two parts that depend on other orders ---- *)
RECURSIVE Sum(_, _)
Sum(f, S) == IF S = {} THEN 0 ELSE LET x == CHOOSE y \in S : TRUE IN f[x] + Sum(f, S \ {x})

\* same_side_working: only orders in a working state count.
Others(s) ==
  LET S == {x \in Quotes \ {s} : Side(x) = Side(s) /\ (Working(ord[x].st) \/ (CountInFlight /\ InFlight(ord[x].st)))}
      F == [x \in S |-> IF CountInFlight THEN Max(ord[x].leaves, 0) + ord[x].pq ELSE ord[x].leaves]
  IN Side(s) * Sum(F, S)
\* With the fix, the size a replace replaces counts too: it can still fill before the replace arrives.
OwnRest(s) == IF CountInFlight /\ Working(ord[s].st) THEN Side(s) * ord[s].leaves ELSE 0

\* Inside the limit afterwards, or nearer to it than before on the same side: a position that is too large may be worked down.
PositionOk(s, q) == LET before == pos + Others(s) + OwnRest(s)
                        after  == before + Side(s) * q
                    IN Abs(after) <= lim \/ (Abs(after) < Abs(before) /\ after * before > 0)

Crosses(s, px, other) == IF Side(s) = 1 THEN px >= other ELSE px <= other
NoSelfTrade(s, px) ==
  \A o \in Quotes : Side(o) = -Side(s) /\ (o # "bid2" \/ CountInFlight) =>
    /\ (Working(ord[o].st) => ~Crosses(s, px, ord[o].px))
    /\ (CountInFlight /\ InFlight(ord[o].st) =>
          ~Crosses(s, px, ord[o].px) /\ (ord[o].pq > 0 => ~Crosses(s, px, ord[o].ppx)))
\* Quotes on the buy side are checked against "ask"; those on the sell side against "bid" (as work_ladder does).

(* ---- the market maker ---- *)
SendNew(s, px, q) ==
  /\ MayQuote /\ sent < MaxSent /\ Free(ord[s].st)
  /\ PositionOk(s, q) /\ NoSelfTrade(s, px)
  /\ sent' = sent + 1
  /\ ord' = [ord EXCEPT ![s] = [None EXCEPT !.id = sent + 1, !.st = "PendingNew", !.side = Side(s), !.px = px, !.leaves = q]]
  /\ req' = Append(req, [k |-> "New", id |-> sent + 1, side |-> Side(s), px |-> px, q |-> q, ioc |-> FALSE])
  /\ UNCHANGED <<pos, killed, enabled, breach, rep, rest, crossed, flat>>

SendReplace(s, px, q) ==
  /\ MayQuote /\ sent < MaxSent /\ Working(ord[s].st)
  /\ (px # ord[s].px \/ q < ord[s].leaves)
  /\ PositionOk(s, q) /\ NoSelfTrade(s, px)
  /\ sent' = sent + 1
  /\ ord' = [ord EXCEPT ![s].st = "PendingReplace", ![s].ppx = px, ![s].pq = q, ![s].chased = FALSE]
  /\ req' = Append(req, [k |-> "Replace", id |-> ord[s].id, side |-> Side(s), px |-> px, q |-> q, ioc |-> FALSE])
  /\ UNCHANGED <<pos, killed, enabled, breach, rep, rest, crossed, flat>>

CancelMsg(o) == [k |-> "Cancel", id |-> o.id, side |-> o.side, px |-> 0, q |-> 0, ioc |-> FALSE]

\* send_cancel, then chase when strict. A pair: the order afterwards, and the messages sent.
Pull(o) ==
  IF Working(o.st) THEN <<[o EXCEPT !.st = "PendingCancel"], IF o.chased THEN <<>> ELSE <<CancelMsg(o)>>>>
  ELSE IF StrictPull /\ ~o.chased /\ o.st \in {"PendingNew", "PendingReplace"}
       THEN <<[o EXCEPT !.chased = TRUE], <<CancelMsg(o)>>>>
       ELSE <<o, <<>>>>

RECURSIVE PullAll(_, _, _)
PullAll(o, q, S) ==
  IF S = {} THEN <<o, q>>
  ELSE LET s == CHOOSE x \in S : TRUE
           p == Pull(o[s])
       IN PullAll([o EXCEPT ![s] = p[1]], q \o p[2], S \ {s})

CancelOne(s) ==   \* the quoter no longer wants this side
  /\ Working(ord[s].st)
  /\ LET p == Pull(ord[s]) IN ord' = [ord EXCEPT ![s] = p[1]] /\ req' = req \o p[2]
  /\ UNCHANGED <<pos, killed, enabled, breach, sent, rep, rest, crossed, flat>>

Stop(k, e) ==
  /\ killed' = k /\ enabled' = e
  /\ LET p == PullAll(IF k THEN Forget(ord) ELSE ord, req, Quotes) IN ord' = p[1] /\ req' = p[2]
  /\ UNCHANGED <<pos, breach, sent, rep, rest, crossed, flat>>
Kill    == ~killed /\ Stop(TRUE, enabled)
Disable == enabled /\ Stop(killed, FALSE)
Resume  == /\ (killed \/ ~enabled) /\ ~breach
           /\ killed' = FALSE /\ enabled' = TRUE /\ ord' = Forget(ord) /\ flat' = 0
           /\ UNCHANGED <<pos, breach, sent, req, rep, rest, crossed>>

\* set_risk_limits with a lower limit: a side whose open orders could pass it is pulled, messages in flight included.
MayFill(o) == IF Free(o.st) THEN 0 ELSE Max(o.leaves, 0) + o.pq
OverLimit(sd, to) == LET S == {s \in Quotes : Side(s) = sd}
                     IN Sum([s \in S |-> MayFill(ord[s])], S) > 0 /\ sd * pos + Sum([s \in S |-> MayFill(ord[s])], S) > to
LowerLimit ==
  /\ LowerTo > 0 /\ lim > LowerTo /\ lim' = LowerTo
  /\ LET p == PullAll(ord, req, {s \in Quotes : OverLimit(Side(s), LowerTo)}) IN ord' = p[1] /\ req' = p[2]
  /\ UNCHANGED <<pos, killed, enabled, breach, sent, rep, rest, crossed, flat>>

\* The operator's Flatten: quoting off and every quote pulled. When the last one is known to be gone, the whole position
\* goes as an immediate-or-cancel order that no risk check sees. What that leaves over goes again (bounded by MaxSent here).
Flatten ==
  /\ WithFlatten /\ flat = 0 /\ ~Waiting /\ sent < MaxSent /\ Free(ord["flat"].st)
  /\ enabled' = FALSE
  /\ LET p == PullAll(ord, req, Quotes) IN ord' = [p[1] EXCEPT !["flat"].chased = TRUE] /\ req' = p[2]
  /\ UNCHANGED <<pos, killed, breach, sent, rep, rest, crossed, flat>>
AllBack == \A s \in Slots : Free(ord[s].st)
FlattenSend ==
  /\ Waiting /\ AllBack /\ flat' = pos
  /\ IF pos = 0 \/ sent = MaxSent THEN ord' = Forget(ord) /\ UNCHANGED <<sent, req>>
     ELSE LET sd == IF pos > 0 THEN -1 ELSE 1
          IN /\ sent' = sent + 1
             /\ ord' = [ord EXCEPT !["flat"] = [None EXCEPT !.id = sent + 1, !.st = "PendingNew", !.side = sd, !.leaves = Abs(pos), !.chased = TRUE]]
             /\ req' = Append(req, [k |-> "New", id |-> sent + 1, side |-> sd, px |-> 0, q |-> Abs(pos), ioc |-> TRUE])
  /\ UNCHANGED <<pos, killed, enabled, breach, rep, rest, crossed>>

\* MarketMaker::on(ExecutionReport)
Report ==
  /\ rep # <<>>
  /\ LET r == Head(rep)
         S == {s \in Slots : ord[s].id = r.id /\ r.id # 0}
         s == CHOOSE x \in S : TRUE
         o == ord[s]
         to == CASE r.k = "Ack"       -> IF o.st = "PendingNew" THEN "Live" ELSE o.st
                 [] r.k = "Replaced"  -> "Live"
                 [] r.k = "Fill"      -> IF r.leaves = 0 THEN "Filled"
                                         ELSE IF o.st \in {"PendingCancel", "PendingReplace"} THEN o.st ELSE "PartiallyFilled"
                 [] r.k = "Cancelled" -> "Cancelled"
                 [] r.k = "Rejected"  -> "Rejected"
         late  == S = {} \/ (Terminal(o.st) /\ r.k # "Fill")
         same  == (r.k = "Ack" \/ r.k = "Fill") /\ to = o.st
         legal == same \/ Can(o.st, to)
         o1 == [o EXCEPT !.leaves = IF r.k \in {"Fill", "Replaced"} THEN r.leaves ELSE @,
                         !.px = IF r.k = "Replaced" THEN r.px ELSE @,
                         !.pq = IF r.k \in {"Replaced", "Rejected"} THEN 0 ELSE @,
                         !.st = IF legal THEN to ELSE @]
         k1 == killed \/ (~late /\ ~legal)
         \* strict: a chased order, or any order while quoting is off, is seen as leaving
         again == ~late /\ StrictPull /\ s # "flat" /\ (o1.chased \/ ~(enabled /\ ~k1)) /\ Working(o1.st)
         ord1 == IF late THEN ord ELSE [ord EXCEPT ![s] = o1]
     IN /\ pos' = IF ~late /\ r.k = "Fill" THEN pos + o.side * r.q ELSE pos
        /\ breach' = (breach \/ (~late /\ ~legal))
        /\ killed' = k1
        /\ IF ~late /\ ~legal
             THEN LET p == PullAll(Forget(ord1), req, Quotes) IN ord' = p[1] /\ req' = p[2]
             ELSE IF again THEN LET p == Pull(o1) IN ord' = [ord1 EXCEPT ![s] = p[1]] /\ req' = req \o p[2]
                  ELSE ord' = ord1 /\ req' = req
        /\ rep' = Tail(rep)
  /\ UNCHANGED <<enabled, sent, rest, crossed, flat>>

\* on_book_changed while quoting is off: pulls again, always when killed, and when disabled only if strict.
BookWhileStopped ==
  /\ killed \/ (~enabled /\ StrictPull)
  /\ LET p == PullAll(ord, req, Quotes) IN ord' = p[1] /\ req' = p[2] /\ ord' # ord
  /\ UNCHANGED <<pos, killed, enabled, breach, sent, rep, rest, crossed, flat>>

(* ---- the venue ---- *)
R(k, id, px, q, leaves) == [k |-> k, id |-> id, px |-> px, q |-> q, leaves |-> leaves]
Meets(side, px) == \E x \in rest : x.side = -side /\ (IF side = 1 THEN px >= x.px ELSE px <= x.px)

\* What the book has for an immediate-or-cancel order: nothing, one fill, or two at different prices.
IocFills(q) == {<<>>} \cup {<<f>> : f \in 1..q} \cup {<<f[1], f[2]>> : f \in {g \in (1..q) \X (1..q) : g[1] + g[2] <= q}}
RECURSIVE FillReports(_, _, _)
FillReports(m, f, left) ==
  IF f = <<>> THEN IF left > 0 THEN <<R("Cancelled", m.id, 0, left, 0)>> ELSE <<>>
  ELSE <<R("Fill", m.id, 0, Head(f), left - Head(f))>> \o FillReports(m, Tail(f), left - Head(f))

VenueNew(m) ==
  IF m.ioc
  THEN \E f \in IocFills(m.q) :
         /\ rep' = rep \o <<R("Ack", m.id, 0, m.q, m.q)>> \o FillReports(m, f, m.q)
         /\ UNCHANGED <<rest, crossed>>
  ELSE /\ rep' = Append(rep, R("Ack", m.id, m.px, m.q, m.q))
       /\ rest' = rest \cup {[id |-> m.id, side |-> m.side, px |-> m.px, leaves |-> m.q]}
       /\ crossed' = (crossed \/ Meets(m.side, m.px))

VenueRequest ==
  /\ req # <<>>
  /\ req' = Tail(req)
  /\ LET m == Head(req)
         hit == {x \in rest : x.id = m.id}
         x == CHOOSE y \in hit : TRUE
     IN CASE m.k = "New" -> VenueNew(m)
          [] m.k = "Cancel" ->
               IF hit = {} THEN UNCHANGED <<rep, rest, crossed>>   \* already gone: the fill told the story
               ELSE rest' = rest \ hit /\ rep' = Append(rep, R("Cancelled", m.id, x.px, x.leaves, 0)) /\ UNCHANGED crossed
          [] m.k = "Replace" ->
               IF hit = {} THEN rep' = Append(rep, R("Rejected", m.id, m.px, m.q, 0)) /\ UNCHANGED <<rest, crossed>>
               ELSE /\ rest' = (rest \ hit) \cup {[x EXCEPT !.px = m.px, !.leaves = m.q]}
                    /\ rep' = Append(rep, R("Replaced", m.id, m.px, m.q, m.q))
                    /\ crossed' = (crossed \/ Meets(m.side, m.px))
  /\ UNCHANGED <<ord, pos, killed, enabled, breach, sent, flat>>

VenueFill == \E x \in rest : \E q \in 1..x.leaves :
  /\ rest' = (rest \ {x}) \cup (IF q < x.leaves THEN {[x EXCEPT !.leaves = @ - q]} ELSE {})
  /\ rep' = Append(rep, R("Fill", x.id, x.px, q, x.leaves - q))
  /\ UNCHANGED <<ord, pos, killed, enabled, breach, sent, req, crossed, flat>>

VenueCancels == VenueMayCancel /\ \E x \in rest :
  /\ rest' = rest \ {x} /\ rep' = Append(rep, R("Cancelled", x.id, x.px, x.leaves, 0))
  /\ UNCHANGED <<ord, pos, killed, enabled, breach, sent, req, crossed, flat>>

Step ==
  \/ \E s \in Quotes : \E px \in Prices, q \in Sizes : SendNew(s, px, q) \/ SendReplace(s, px, q)
  \/ \E s \in Quotes : CancelOne(s)
  \/ Kill \/ Disable \/ Resume \/ Flatten \/ FlattenSend \/ Report \/ BookWhileStopped
  \/ VenueRequest \/ VenueFill \/ VenueCancels

Next == (Step /\ UNCHANGED lim) \/ LowerLimit

Spec == Init /\ [][Next]_vars
Fair == Spec /\ WF_vars(Report /\ UNCHANGED lim) /\ WF_vars(FlattenSend /\ UNCHANGED lim) /\ WF_vars(VenueRequest /\ UNCHANGED lim) /\ WF_vars(BookWhileStopped /\ UNCHANGED lim)

(* ---- what must hold ---- *)
Quiet == req = <<>> /\ rep = <<>>

\* The state machine is never asked for a transition it forbids (that would trip the kill switch).
NoBreach == ~breach

\* The market maker's position is the truth as soon as no report is on its way.
VenuePos == LET F == [i \in 1..Len(rep) |-> IF rep[i].k # "Fill" THEN 0 ELSE
                        LET S == {s \in Slots : ord[s].id = rep[i].id} IN IF S = {} THEN 0 ELSE ord[CHOOSE s \in S : TRUE].side * rep[i].q]
            IN pos + Sum(F, 1..Len(rep))

\* When nothing is in flight, both sides agree on every order.
Agree == Quiet =>
  /\ \A s \in Quotes : ~InFlight(ord[s].st)
  /\ \A s \in Quotes : Working(ord[s].st) => \E x \in rest : x.id = ord[s].id /\ x.px = ord[s].px /\ x.leaves = ord[s].leaves
  /\ \A x \in rest : \E s \in Quotes : ord[s].id = x.id /\ Working(ord[s].st)

\* Quoting is off and nothing is in flight: nothing of ours rests.
StopLeavesNothing == (~MayQuote /\ Quiet) => rest = {}

\* Nothing in flight: what rests cannot take the position beyond the limit as it is now, also after it was lowered.
RestWithinLimit == Quiet => \A sd \in {-1, 1} :
  LET S == {x \in rest : x.side = sd} IN S # {} => sd * pos + Sum([x \in S |-> x.leaves], S) <= lim

\* A position beyond the limit can always be made smaller, unless an order of ours is there to do it already.
CanReduce == (Quiet /\ Abs(pos) > lim) =>
  \A s \in Quotes : Side(s) * pos < 0 /\ (~\E x \in rest : x.side = Side(s)) => PositionOk(s, 1)

\* However the fills fall, the position stays inside the limit.
PositionLimit == flat = 0 => Abs(VenuePos) <= MaxPos

\* Our buy never meets our own sell.
NoSelfTrades == ~crossed

\* A Flatten never turns a long position short, or a short one long.
FlattenNeverFlips == flat # 0 => VenuePos * flat >= 0

\* A Flatten that nobody takes back gets its answer: the order leaves, or there is nothing left to sell.
FlattenGoesOut == Waiting ~> ~Waiting

KilledDrains == [](killed => <>(rest = {} \/ ~killed))
=============================================================================
