------------------------------ MODULE Watchdog ------------------------------
(* Who may let the engine quote: apps/mm_engine/warm_watchdog.hpp, the kill switch, and the commands that reach the
   engine through the warm path (Engine::handle_commands, rearm, refuse_stale_commands, recover).
   Time is counted in loop passes of a healthy process: a healthy engine polls and a healthy warm path stamps
   in every one of them. *)
EXTENDS Integers, Sequences
CONSTANTS Timeout, MaxTime, MaxCmds, MaxEpoch, EpochInRearm
VARIABLES now, warm, stamp, stampedAt, wq, ring, eng, wd, last, changedAt, killed, epoch, blind, cmds, polled, beaten, own
vars == <<now, warm, stamp, stampedAt, wq, ring, eng, wd, last, changedAt, killed, epoch, blind, cmds, polled, beaten, own>>
(* warm "up" | "hung" | "dead";  wq = commands a person gave that the warm path has not written yet;
   ring = control ring;  epoch = how many times the engine has been killed;  own = the last kill that was the
   engine's own doing;  blind = a re-arm cleared such a kill although it was given before the kill happened. *)

Init == /\ now = 0 /\ warm = "dead" /\ stamp = 0 /\ stampedAt = -99 /\ wq = <<>> /\ ring = <<>> /\ eng = "run"
        /\ wd = "Waiting" /\ last = 0 /\ changedAt = 0 /\ killed = FALSE /\ epoch = 0 /\ blind = FALSE /\ cmds = 0
        /\ polled = FALSE /\ beaten = FALSE /\ own = 0

Tick == /\ now < MaxTime /\ (eng = "run" => polled) /\ (warm = "up" => beaten)
        /\ now' = now + 1 /\ polled' = FALSE /\ beaten' = FALSE
        /\ UNCHANGED <<warm, stamp, stampedAt, wq, ring, eng, wd, last, changedAt, killed, epoch, blind, cmds, own>>

(* ---- the warm path and the person in front of it ---- *)
Beat == /\ warm = "up" /\ ~beaten /\ stamp' = stamp + 1 /\ stampedAt' = now /\ beaten' = TRUE
        /\ UNCHANGED <<now, warm, wq, ring, eng, wd, last, changedAt, killed, epoch, blind, cmds, polled, own>>
\* The command is written on the ring by itself; the stamp may come later.
Pass == /\ warm = "up" /\ wq # <<>> /\ ring' = Append(ring, Head(wq)) /\ wq' = Tail(wq)
        /\ UNCHANGED <<now, warm, stamp, stampedAt, eng, wd, last, changedAt, killed, epoch, blind, cmds, polled, beaten, own>>
Warm(from, to) == /\ warm = from /\ warm' = to /\ wq' = IF to = "dead" THEN <<>> ELSE wq
                  /\ UNCHANGED <<now, stamp, stampedAt, ring, eng, wd, last, changedAt, killed, epoch, blind, cmds, polled, beaten, own>>
Person == /\ warm # "dead" /\ cmds < MaxCmds /\ cmds' = cmds + 1
          /\ \E k \in {"kill", "rearm"} : wq' = Append(wq, [k |-> k, saw |-> epoch])
          /\ UNCHANGED <<now, warm, stamp, stampedAt, ring, eng, wd, last, changedAt, killed, epoch, blind, polled, beaten, own>>

(* ---- the engine: one pass of handle_commands: watchdog first, then every command ---- *)
RECURSIVE Obey(_, _, _, _)
Obey(q, s, w, a) ==   \* s = <<killed, epoch, blind>>, a = the engine's own last kill, as an epoch
  IF q = <<>> THEN s
  ELSE LET c == Head(q) IN Obey(Tail(q),
         IF c.k = "kill" THEN <<TRUE, s[2] + 1, s[3]>>
         ELSE IF w # "Up" \/ (EpochInRearm /\ c.saw # s[2]) THEN s        \* refused
         ELSE <<FALSE, s[2], s[3] \/ (s[1] /\ c.saw < a)>>, w, a)
Poll == /\ eng = "run" /\ ~polled /\ polled' = TRUE
        /\ LET moved == stamp # last
               w == IF moved THEN "Up" ELSE IF wd = "Up" /\ now - changedAt > Timeout THEN "Lost" ELSE wd
               lost == w = "Lost" /\ wd = "Up"
               a == IF lost THEN epoch + 1 ELSE own
               s == Obey(ring, IF lost THEN <<TRUE, epoch + 1, blind>> ELSE <<killed, epoch, blind>>, w, a)
           IN /\ wd' = w /\ last' = stamp /\ changedAt' = IF moved THEN now ELSE changedAt
              /\ killed' = s[1] /\ epoch' = s[2] /\ blind' = s[3] /\ own' = a
        /\ ring' = <<>>
        /\ UNCHANGED <<now, warm, stamp, stampedAt, wq, eng, cmds, beaten>>
EngineDies == /\ eng = "run" /\ epoch < MaxEpoch /\ eng' = "dead"
              /\ UNCHANGED <<now, warm, stamp, stampedAt, wq, ring, wd, last, changedAt, killed, epoch, blind, cmds, polled, beaten, own>>
\* A new engine: stale commands refused and the stamp that is there proves nothing. It starts killed when it recovers
\* an unfinished session, and not killed when the old one had ended properly.
EngineBack == /\ eng = "dead" /\ eng' = "run" /\ ring' = <<>> /\ killed' \in BOOLEAN /\ epoch' = epoch + 1 /\ own' = IF killed' THEN epoch + 1 ELSE own
              /\ wd' = "Waiting" /\ last' = stamp /\ changedAt' = now /\ polled' = FALSE
              /\ UNCHANGED <<now, warm, stamp, stampedAt, wq, blind, cmds, beaten>>

Next == Tick \/ Beat \/ Pass \/ Person \/ Poll \/ EngineDies \/ EngineBack
        \/ Warm("dead", "up") \/ Warm("up", "dead") \/ Warm("up", "hung") \/ Warm("hung", "up") \/ Warm("hung", "dead")
Spec == Init /\ [][Next]_vars

Quoting == eng = "run" /\ ~killed /\ wd # "Waiting"   \* run() does not trade before the first sign of life
\* The engine never quotes for longer than the timeout, plus one pass on either side, after the last sign of life.
NoWarmNoQuotes == (Quoting /\ polled) => now - stampedAt <= Timeout + 1
\* A lost warm path always means killed, until a person re-arms.
LostMeansKilled == wd = "Lost" => killed
\* A re-arm never clears a kill of the engine's own that happened after the person asked for the re-arm.
RearmIsInformed == ~blind
=============================================================================
