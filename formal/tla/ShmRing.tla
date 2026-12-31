------------------------------ MODULE ShmRing ------------------------------
(* platform/shm_ring.hpp: records of different lengths in a file mapped by two processes. Lengths count 8-byte
   words, the header is one word. A record never wraps; a padding record fills the end instead.
   Either process may die between any two memory accesses and come back: what is in the file survives, what was in
   the process does not. Positions grow for ever, as in the code (2^64 bytes are never reached). *)
EXTENDS Integers, Sequences
CONSTANTS Cap, Lens, Items, Crashes
VARIABLES mem, head, tail, p, c, sent, got, bad, crashes, overwritten
vars == <<mem, head, tail, p, c, sent, got, bad, crashes, overwritten>>

Junk == [t |-> "junk", len |-> 0, n |-> 0]
Idle == [at |-> "idle", len |-> 0, h |-> 0, off |-> 0, i |-> 0]
CIdle == [at |-> "idle", h |-> 0, t |-> 0, i |-> 0, len |-> 0, n |-> 0]
Init == /\ mem = [i \in 0..(Cap - 1) |-> Junk] /\ head = 0 /\ tail = 0 /\ p = Idle /\ c = CIdle
        /\ sent = 0 /\ got = <<>> /\ bad = FALSE /\ crashes = 0 /\ overwritten = FALSE
Off(x) == x % Cap
ToEnd == Cap - Off(tail)
Write(i, v) == /\ mem' = [mem EXCEPT ![i] = v]
               /\ overwritten' = (overwritten \/ \E x \in head..(tail - 1) : Off(x) = i)

(* producer: try_write *)
Begin == /\ p.at = "idle" /\ sent < Items
         /\ \E l \in Lens : p' = [Idle EXCEPT !.at = "check", !.len = l, !.h = head]
         /\ UNCHANGED <<mem, head, tail, c, sent, got, bad, crashes, overwritten>>
Check == /\ p.at = "check"
         /\ LET total == IF p.len <= ToEnd THEN p.len ELSE ToEnd + p.len
            IN p' = IF tail + total - p.h > Cap THEN Idle          \* full: dropped, never blocks
                    ELSE [p EXCEPT !.at = IF p.len > ToEnd THEN "pad" ELSE "hdr", !.off = Off(tail)]
         /\ UNCHANGED <<mem, head, tail, c, sent, got, bad, crashes, overwritten>>
Pad == /\ p.at = "pad" /\ Write(p.off, [t |-> "pad", len |-> ToEnd, n |-> 0])
       /\ p' = [p EXCEPT !.at = "hdr", !.off = 0, !.i = ToEnd]
       /\ UNCHANGED <<head, tail, c, sent, got, bad, crashes>>
Hdr == /\ p.at = "hdr" /\ Write(p.off, [t |-> "rec", len |-> p.len, n |-> sent + 1])
       /\ p' = [p EXCEPT !.at = "body", !.h = 1]
       /\ UNCHANGED <<head, tail, c, sent, got, bad, crashes>>
Body == /\ p.at = "body"
        /\ IF p.h < p.len
           THEN Write(p.off + p.h, [t |-> "data", len |-> 0, n |-> sent + 1]) /\ p' = [p EXCEPT !.h = @ + 1] /\ UNCHANGED <<tail, sent>>
           ELSE tail' = tail + p.i + p.len /\ sent' = sent + 1 /\ p' = Idle /\ UNCHANGED <<mem, overwritten>>
        /\ UNCHANGED <<head, c, got, bad, crashes>>

(* consumer: read *)
Start == /\ c.at = "idle" /\ c' = [CIdle EXCEPT !.at = "next", !.h = head, !.t = tail]
         /\ head < tail
         /\ UNCHANGED <<mem, head, tail, p, sent, got, bad, crashes, overwritten>>
Take == /\ c.at = "next"
        /\ IF c.h >= c.t
           THEN head' = c.h /\ c' = CIdle /\ UNCHANGED <<got, bad>>
           ELSE LET r == mem[Off(c.h)]
                IN /\ bad' = (bad \/ r.t \notin {"rec", "pad"})
                   /\ c' = CASE r.t = "rec" -> [c EXCEPT !.at = "body", !.i = 1, !.len = r.len, !.n = r.n]
                             [] r.t = "pad" -> [c EXCEPT !.h = @ + r.len]
                             [] OTHER -> CIdle
                   /\ UNCHANGED <<got, head>>
        /\ UNCHANGED <<mem, tail, p, sent, crashes, overwritten>>
ReadBody == /\ c.at = "body"
            /\ IF c.i < c.len
               THEN /\ LET d == mem[Off(c.h + c.i)] IN bad' = (bad \/ d.t # "data" \/ d.n # c.n)
                    /\ c' = [c EXCEPT !.i = @ + 1] /\ UNCHANGED got
               ELSE got' = Append(got, c.n) /\ c' = [c EXCEPT !.at = "next", !.h = @ + c.len] /\ UNCHANGED bad
            /\ UNCHANGED <<mem, head, tail, p, sent, crashes, overwritten>>

ProducerDies == crashes < Crashes /\ p.at # "idle" /\ p' = Idle /\ crashes' = crashes + 1
                /\ UNCHANGED <<mem, head, tail, c, sent, got, bad, overwritten>>
ConsumerDies == crashes < Crashes /\ c.at # "idle" /\ c' = CIdle /\ crashes' = crashes + 1
                /\ UNCHANGED <<mem, head, tail, p, sent, got, bad, overwritten>>

Next == Begin \/ Check \/ Pad \/ Hdr \/ Body \/ Start \/ Take \/ ReadBody \/ ProducerDies \/ ConsumerDies
Spec == Init /\ [][Next]_vars

NoTornRead == ~bad
NothingUnreadIsOverwritten == ~overwritten
Bounded == tail - head <= Cap /\ head <= tail
\* No record is skipped, whoever dies. A consumer that dies reads its last batch again: at least once, in order.
NoLoss == /\ \A i \in 1..Len(got) : got[i] <= (IF i = 1 THEN 0 ELSE got[i - 1]) + 1
\* Without deaths: exactly once.
ExactlyOnce == crashes = 0 => \A i \in 1..Len(got) : got[i] = i
=============================================================================
