----------------------------- MODULE SpscRing ------------------------------
(* platform/spsc_ring.hpp, one step per memory access that the other thread can see. A slot is not atomic, so
   a write has a beginning and an end; a read that overlaps one is a data race.
   Indices wrap at W as size_t does at 2^64, and the ring may start anywhere (Start).
   StoreBuffer = TRUE lets the head become visible before the slot, which is what a relaxed store instead of
   memory_order_release would allow. *)
EXTENDS Integers, Sequences
CONSTANTS Cap, W, Items, StoreBuffer
ASSUME W % Cap = 0 /\ W >= 2 * Cap
VARIABLES head, tail, cTail, cHead, buf, p, c, put, got, race
vars == <<head, tail, cTail, cHead, buf, p, c, put, got, race>>

Init == /\ head \in 0..(W - 1) /\ tail = head /\ cTail = head /\ cHead = head
        /\ buf = [i \in 0..(Cap - 1) |-> 0] /\ p = "idle" /\ c = "idle"
        /\ put = 0 /\ got = <<>> /\ race = FALSE
Slot(i) == i % Cap
Full(t) == (head - t) % W = Cap

(* producer: try_push *)
Push == /\ p = "idle" /\ put < Items
        /\ p' = IF Full(cTail) THEN "refresh" ELSE IF StoreBuffer THEN "early" ELSE "write"
        /\ UNCHANGED <<head, tail, cTail, cHead, buf, c, put, got, race>>
Refresh == /\ p = "refresh" /\ cTail' = tail
           /\ p' = IF Full(tail) THEN "idle" ELSE IF StoreBuffer THEN "early" ELSE "write"
           /\ UNCHANGED <<head, tail, cHead, buf, c, put, got, race>>
WriteBegin == /\ p = "write" /\ p' = "writing" /\ race' = (race \/ (c = "reading" /\ Slot(tail) = Slot(head)))
              /\ UNCHANGED <<head, tail, cTail, cHead, buf, c, put, got>>
WriteEnd == /\ p = "writing" /\ buf' = [buf EXCEPT ![Slot(head)] = put + 1] /\ put' = put + 1
            /\ p' = "publish"
            /\ UNCHANGED <<head, tail, cTail, cHead, c, got, race>>
Publish == /\ p = "publish" /\ head' = (head + 1) % W /\ p' = "idle"
           /\ UNCHANGED <<tail, cTail, cHead, buf, c, put, got, race>>
\* only with StoreBuffer: the index overtakes the data
EarlyPublish == /\ p = "early" /\ head' = (head + 1) % W /\ p' = "late"
                /\ UNCHANGED <<tail, cTail, cHead, buf, c, put, got, race>>
LateWrite == /\ p = "late" /\ buf' = [buf EXCEPT ![Slot(head - 1)] = put + 1] /\ put' = put + 1 /\ p' = "idle"
             /\ race' = (race \/ (c = "reading" /\ Slot(tail) = Slot(head - 1)))
             /\ UNCHANGED <<head, tail, cTail, cHead, c, got>>

(* consumer: try_pop *)
Pop == /\ c = "idle"
       /\ IF cHead = tail
          THEN cHead' = head /\ c' = IF head = tail THEN "idle" ELSE "read"
          ELSE cHead' = cHead /\ c' = "read"
       /\ UNCHANGED <<head, tail, cTail, buf, p, put, got, race>>
ReadBegin == /\ c = "read" /\ c' = "reading" /\ race' = (race \/ (p = "writing" /\ Slot(tail) = Slot(head)))
             /\ UNCHANGED <<head, tail, cTail, cHead, buf, p, put, got>>
ReadEnd == /\ c = "reading" /\ got' = Append(got, buf[Slot(tail)]) /\ c' = "free"
           /\ UNCHANGED <<head, tail, cTail, cHead, buf, p, put, race>>
Release == /\ c = "free" /\ tail' = (tail + 1) % W /\ c' = "idle"
           /\ UNCHANGED <<head, cTail, cHead, buf, p, put, got, race>>

Next == Push \/ Refresh \/ WriteBegin \/ WriteEnd \/ Publish \/ EarlyPublish \/ LateWrite \/ Pop \/ ReadBegin \/ ReadEnd \/ Release
Spec == Init /\ [][Next]_vars
Fair == Spec /\ WF_vars(Next) /\ WF_vars(Push \/ Refresh \/ WriteBegin \/ WriteEnd \/ Publish) /\ WF_vars(Pop) /\ WF_vars(ReadBegin \/ ReadEnd \/ Release)

NoRace == ~race
Fifo == \A i \in 1..Len(got) : got[i] = i                    \* nothing lost, repeated, reordered or torn
Bounded == (head - tail) % W <= Cap
AllArrive == <>(Len(got) = Items)
=============================================================================
