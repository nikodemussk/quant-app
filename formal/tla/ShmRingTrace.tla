---------------------------- MODULE ShmRingTrace ----------------------------
(* Is what the real MappedRing.java did a behaviour of ShmRing? RingModelTest writes TraceData.tla: a list of runs, each
   a list of <<kind, x, head, tail>>, with head and tail as the file had them after that line. Kinds:
     W, F, K  a write of x words succeeded, found the ring full, or died after the header
     S, E, X  the reader began a batch, freed it, or died in it        H, D  the handler got record x, returned from it
   Every line leaves one way to go on, so a run the model cannot explain is a deadlock, and its last state shows the
   run (n) and the line (i). The properties of ShmRing are checked on the way. *)
EXTENDS ShmRing, TraceData
VARIABLES n, i
tvars == <<vars, n, i>>

More == i <= Len(Logs[n])
Kind == Logs[n][i][1]
X == Logs[n][i][2]
Next_(done) == IF done THEN i' = i + 1 /\ head' = Logs[n][i][3] /\ tail' = Logs[n][i][4] ELSE i' = i

Producer(fits) == /\ (Begin /\ p'.len = X) \/ Check \/ Pad \/ Hdr \/ Body
                  /\ p.at = "check" => (p' # Idle) = fits
Line == CASE Kind = "W" -> Producer(TRUE) /\ Next_(sent' # sent)
          [] Kind = "F" -> Producer(FALSE) /\ Next_(p.at = "check")
          [] Kind = "K" -> IF p.at = "body" THEN ProducerDies /\ Next_(TRUE) ELSE Producer(TRUE) /\ Next_(FALSE)
          [] Kind = "S" -> Start /\ Next_(TRUE)
          [] Kind = "H" -> Take /\ c' # CIdle /\ (c'.at = "body" => c'.n = X) /\ Next_(c'.at = "body")
          [] Kind = "D" -> ReadBody /\ (got' # got => c.n = X) /\ Next_(got' # got)
          [] Kind = "E" -> Take /\ c'.at # "body" /\ Next_(c' = CIdle)
          [] Kind = "X" -> ConsumerDies /\ Next_(TRUE)

TraceInit == Init /\ n \in 1..Len(Logs) /\ i = 1
TraceNext == n' = n /\ IF More THEN Line ELSE UNCHANGED <<vars, i>>
TraceSpec == TraceInit /\ [][TraceNext]_tvars
=============================================================================
