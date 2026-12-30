------------------------------ MODULE Journal ------------------------------
(* The engine's durable journal and its recovery (adapters/outbound/journal/engine_journal.hpp,
   apps/mm_engine/session_journal.hpp, Engine::persist and Engine::recover), with a death at any point:
   between messages, halfway through a write, and during the recovery itself.

   Live = FALSE is what exists: the simulated venue lives inside the engine, sees an order no earlier than the next
   message, and dies with it. Live = TRUE is the same engine in front of a venue that is another machine: it has the
   order as soon as it is sent, and goes on without the engine. WriteAhead = TRUE is the proposed order of things for
   a live gateway, not in the code: the journal is flushed before the order leaves. *)
EXTENDS Integers, Sequences, FiniteSets
CONSTANTS Live, WriteAhead, MaxRecords, MaxDeaths, PowerCuts, Fsync, ClockIds
VARIABLES file, durable,   \* the journal: records, or "torn" for a half-written one; how much of it is on the disk itself
          buf,             \* records added since the last flush
          st,              \* "run", "dead", "cut" (recovering, tail cut off), "corrupt"
          pos, lastId, open, \* the engine's memory
          gw,              \* orders the engine has sent and the venue has not seen
          venue, used,     \* orders alive at the venue; ids it has ever seen
          reports,         \* fills on their way to the engine
          told,            \* fills the outside world (telemetry, console, risk) has heard of
          reused, orphan, deaths
vars == <<file, durable, buf, st, pos, lastId, open, gw, venue, used, reports, told, reused, orphan, deaths>>

Torn == [k |-> "torn", id |-> 0, after |-> 0]
Rec(k, id, after) == [k |-> k, id |-> id, after |-> after]

Init == /\ file = <<>> /\ durable = 0 /\ buf = <<>> /\ st = "run" /\ pos = 0 /\ lastId = 0 /\ open = {} /\ gw = <<>>
        /\ venue = {} /\ used = {} /\ reports = <<>> /\ told = 0 /\ reused = FALSE /\ orphan = FALSE /\ deaths = 0

(* ---- reading, as ejournal::recover ---- *)
FirstBad(f) == IF \E i \in 1..Len(f) : f[i].k = "torn"
               THEN CHOOSE i \in 1..Len(f) : f[i].k = "torn" /\ \A j \in 1..(i - 1) : f[j].k # "torn" ELSE Len(f) + 1
Valid(f) == SubSeq(f, 1, FirstBad(f) - 1)
Damaged(f) == \E i \in (FirstBad(f) + 1)..Len(f) : f[i].k # "torn"
Fills(f) == Cardinality({i \in 1..Len(f) : f[i].k = "fill"})
Sent(f)  == {f[i].id : i \in {j \in 1..Len(f) : f[j].k = "sent"}}
Gone(f)  == {f[i].id : i \in {j \in 1..Len(f) : f[j].k \in {"fill", "cancelled"}}}
MaxId(S) == IF S = {} THEN 0 ELSE CHOOSE x \in S : \A y \in S : y <= x

RECURSIVE Cancelled(_, _)
Cancelled(S, after) == IF S = {} THEN <<>> ELSE LET x == MaxId(S) IN Append(Cancelled(S \ {x}, after), Rec("cancelled", x, after))

(* ---- one market message: any number of these, then the flush ---- *)
Room == Len(file) + Len(buf) < MaxRecords
See(id) == venue' = venue \cup {id} /\ used' = used \cup {id} /\ reused' = (reused \/ id \in used)
SendOrder == /\ st = "run" /\ Room
             /\ lastId' = lastId + 1 /\ open' = open \cup {lastId + 1}
             /\ buf' = Append(buf, Rec("sent", lastId + 1, pos))
             /\ IF Live /\ ~WriteAhead THEN See(lastId + 1) /\ gw' = gw ELSE gw' = Append(gw, lastId + 1) /\ UNCHANGED <<venue, used, reused>>
             /\ UNCHANGED <<file, durable, st, pos, reports, told, orphan, deaths>>
OnFill == /\ st = "run" /\ Room /\ reports # <<>>
          /\ LET id == Head(reports)
             IN IF id \in open
                THEN pos' = pos + 1 /\ open' = open \ {id} /\ buf' = Append(buf, Rec("fill", id, pos + 1)) /\ orphan' = orphan
                ELSE orphan' = TRUE /\ UNCHANGED <<pos, open, buf>>     \* a fill for an order the engine does not know
          /\ reports' = Tail(reports)
          /\ UNCHANGED <<file, durable, st, lastId, gw, venue, used, told, reused, deaths>>
Flush == /\ st = "run" /\ buf # <<>>
         /\ file' = file \o buf /\ buf' = <<>> /\ durable' = IF Fsync THEN Len(file \o buf) ELSE durable
         /\ UNCHANGED <<st, pos, lastId, open, gw, venue, used, reports, told, reused, orphan, deaths>>
\* Telemetry, and the next message, come only after the flush.
Tell == /\ st = "run" /\ buf = <<>> /\ told' = pos /\ told' # told
        /\ UNCHANGED <<file, durable, buf, st, pos, lastId, open, gw, venue, used, reports, reused, orphan, deaths>>

(* ---- the venue ---- *)
Arrive == /\ gw # <<>> /\ st = "run" /\ buf = <<>> /\ See(Head(gw)) /\ gw' = Tail(gw)
          /\ UNCHANGED <<file, durable, buf, st, pos, lastId, open, reports, told, orphan, deaths>>
Trade == \E id \in venue :
          /\ (Live \/ (st = "run" /\ buf = <<>>))
          /\ venue' = venue \ {id} /\ reports' = Append(reports, id)
          /\ UNCHANGED <<file, durable, buf, st, pos, lastId, open, gw, used, told, reused, orphan, deaths>>

(* ---- death ---- *)
Lost == /\ buf' = <<>> /\ pos' = 0 /\ lastId' = 0 /\ open' = {} /\ gw' = <<>> /\ st' = "dead" /\ deaths' = deaths + 1
        /\ IF Live THEN UNCHANGED <<venue, used, reports>> ELSE venue' = {} /\ used' = {} /\ reports' = <<>>
\* The write may have got any part of the way.
Die == /\ st \in {"run", "cut"} /\ deaths < MaxDeaths
       /\ \E n \in 0..Len(buf) : \E t \in BOOLEAN :
            file' = file \o SubSeq(buf, 1, n) \o (IF t /\ n < Len(buf) THEN <<Torn>> ELSE <<>>)
       /\ Lost /\ UNCHANGED <<durable, told, reused, orphan>>
PowerCut == /\ PowerCuts /\ st \in {"run", "cut"} /\ deaths < MaxDeaths
            /\ \E n \in durable..Len(file) : \E t \in BOOLEAN :
                 file' = SubSeq(file, 1, n) \o (IF t /\ n < Len(file) THEN <<Torn>> ELSE <<>>)
            /\ durable' = Len(file')
            /\ Lost /\ UNCHANGED <<told, reused, orphan>>

(* ---- recovery: read, cut the tail, declare every open order cancelled ---- *)
Cut(f) == Valid(f)
Read == /\ st = "dead"
        /\ IF Damaged(file) THEN st' = "corrupt" /\ UNCHANGED <<file, durable, pos, lastId, open, buf>>
           ELSE LET v == Valid(file) IN
                /\ file' = Cut(file) /\ durable' = (IF durable > Len(file') THEN Len(file') ELSE durable)
                /\ pos' = Fills(v) /\ lastId' = IF ClockIds /\ deaths * 10 > MaxId(Sent(v)) THEN deaths * 10 ELSE MaxId(Sent(v)) \* id_after_crash
                /\ open' = {} /\ st' = "cut"
                /\ LET left == Sent(v) \ Gone(v)
                   IN buf' = Cancelled(left, Fills(v))
        /\ UNCHANGED <<gw, venue, used, reports, told, reused, orphan, deaths>>
Resume == /\ st = "cut" /\ file' = file \o buf /\ buf' = <<>> /\ st' = "run"
          /\ durable' = IF Fsync THEN Len(file') ELSE durable
          /\ UNCHANGED <<pos, lastId, open, gw, venue, used, reports, told, reused, orphan, deaths>>

Next == SendOrder \/ OnFill \/ Flush \/ Tell \/ Arrive \/ Trade \/ Die \/ PowerCut \/ Read \/ Resume
Spec == Init /\ [][Next]_vars
Fair == Spec /\ WF_vars(Read) /\ WF_vars(Resume)

\* What the outside world was told is never taken back by a crash.
ToldIsKept == st = "corrupt" \/ told <= Fills(Valid(file))
\* The journal and the engine's memory are the same books.
JournalIsMemory == st = "run" => /\ pos = Fills(Valid(file) \o buf) /\ (lastId = MaxId(Sent(Valid(file) \o buf)) \/ (ClockIds /\ lastId > MaxId(Sent(Valid(file) \o buf))))
                                 /\ open = Sent(Valid(file) \o buf) \ Gone(Valid(file) \o buf)
\* A death never leaves a journal that the next start refuses.
NeverCorrupt == st # "corrupt"
\* An order id is never used twice at the venue.
IdsAreUnique == ~reused
\* The engine never hears of an order it does not know, and once running knows every order at the venue.
NoOrphans == ~orphan /\ (st = "run" => venue \subseteq open)
AlwaysBack == [](st = "dead" => <>(st = "run" \/ deaths = MaxDeaths))
=============================================================================
