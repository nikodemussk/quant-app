--------------------------- MODULE OrderFlowTrace ---------------------------
(* Is a journal the real engine wrote a behaviour of OrderFlow? The journal tells what the market maker sent and heard;
   what the venue did in between is inferred. TLC must find a run of the model that explains every line.
   formal/check.py writes TraceData.tla from `formal_link trace`. Order ids are renumbered the way the model counts
   (one number per order or replace sent). *)
EXTENDS OrderFlow, TraceData
VARIABLES i, heard     \* the next line; reports the venue has made so far
tvars == <<vars, i, heard>>

IsReport(l) == l.k \in {"Ack", "Fill", "Replaced", "Cancelled", "Rejected"}
Line == Log[i]
More == i <= Len(Log)

\* The report lines in order: ReportAt[n] is the line number of the n-th.
Matches(r, l) == r.k = l.k /\ r.id = l.id /\ (r.k \in {"Fill", "Replaced", "Cancelled"} => r.q = l.q) /\ (r.k = "Replaced" => r.px = l.px)
Explained == \* what the venue just said is what the journal says it said
  /\ heard' = heard + Len(rep') - Len(rep)
  /\ \A n \in (Len(rep) + 1)..Len(rep') : heard + n - Len(rep) <= Len(ReportAt) /\ Matches(rep'[n], Log[ReportAt[heard + n - Len(rep)]])

TooLate == req # <<>> /\ Head(req).k \in {"Cancel", "Replace"} /\ ~\E x \in rest : x.id = Head(req).id

Slot(l) == IF l.side = 1 THEN "bid" ELSE "ask"
Mine(l) == {s \in Slots : ord[s].id = l.id}

Engine ==
  /\ More /\ i' = i + 1 /\ heard' = heard
  /\ CASE Line.k = "OrderSent" /\ Line.ioc  -> FlattenSend /\ sent' = sent + 1 /\ Line.q = Abs(pos) /\ Line.side * pos < 0 /\ Line.id = sent'
       [] Line.k = "OrderSent" /\ ~Line.ioc -> SendNew(Slot(Line), Line.px, Line.q) /\ Line.id = sent'
       [] Line.k = "ReplaceSent"            -> \E s \in Mine(Line) : SendReplace(s, Line.px, Line.q)
       [] Line.k = "CancelSent"             -> \E s \in Mine(Line) : CancelOne(s)
       [] OTHER                             -> rep # <<>> /\ Matches(Head(rep), Line) /\ Report /\ ord' # ord
\* The venue is asked only when the journal goes on with a report we do not have yet.
NeedsVenue == More /\ rep = <<>> /\ IsReport(Line)
Venue == NeedsVenue /\ ~TooLate /\ (VenueRequest \/ (Line.k = "Fill" /\ VenueFill)) /\ Explained /\ i' = i
\* A cancel or replace that finds its order already gone leaves no line: the market maker drops the answer.
WorkOff == TooLate /\ VenueRequest /\ UNCHANGED <<i, heard>>
\* Quoting is switched off at the end of the session: every working quote is cancelled first, which the journal shows.
SwitchOff == More /\ Line.k = "OrderSent" /\ Line.ioc /\ Flatten /\ UNCHANGED <<i, heard>>
\* A late report for a finished order is dropped without a line.
Dropped == rep # <<>> /\ (LET S == {s \in Slots : ord[s].id = Head(rep).id} 
                         IN IF S = {} THEN TRUE ELSE Terminal(ord[CHOOSE s \in S : TRUE].st) /\ Head(rep).k # "Fill")
           /\ Report /\ UNCHANGED <<i, heard>>

\* The fills of a flatten are the ones the journal goes on with; it can take any number of price levels.
RECURSIVE FillsFrom(_, _)
FillsFrom(n, id) == IF n > Len(ReportAt) THEN <<>>
                    ELSE LET l == Log[ReportAt[n]] IN IF l.k = "Fill" /\ l.id = id THEN <<l.q>> \o FillsFrom(n + 1, id) ELSE <<>>
JournalFills(q) == {FillsFrom(heard + 2, Head(req).id)}

TraceInit == Init /\ i = 1 /\ heard = 0
TraceNext == (Engine \/ Venue \/ WorkOff \/ SwitchOff \/ Dropped) /\ UNCHANGED lim
TraceSpec == TraceInit /\ [][TraceNext]_tvars

\* "Violated" is the good answer: a run of the model reached the end of the journal.
NotExplained == More
\* When there is none, TLC reports a deadlock, and its last state shows the line (i) that no step explains.
=============================================================================
