# Watchdog and crash recovery

## The engine will not quote without the warm path

The warm path holds the firm-wide risk limits and every operator control. Its event loop stamps the control ring
on each pass; the engine watches that the stamp keeps changing, on its own monotonic clock.

| Situation | What the engine does |
| --- | --- |
| No warm path yet | Waits before the first message. Nothing is sent. |
| Stamp stops for `--warm-timeout-ms` (default 2000) | Trips the kill switch on every symbol, cancels everything, publishes an event |
| Warm path returns (new process, or a hung one resumes) | Resends symbols, parameters and all fills. Stays killed until a person re-arms |
| `--no-warm 1` | No warm path expected, no watchdog. For batch replays only |

## Restarting the engine

`run/engine.journal` records every order event, fill, parameter, operator switch and overlay. It is written before
telemetry reports it and before the next message is processed. If the file was not closed properly, the next
engine started with the same day, symbols and latency:

1. rebuilds position, cash, fees, order ids, parameters and overlays, checking them record by record;
2. treats every order without a terminal report as cancelled;
3. starts killed, until a person re-arms.

A torn last record is cut off and reported. Damage anywhere else stops the start (exit 3): check positions, then
use `--new-session 1`. Old journals are kept as `engine.journal.N`. A second engine in the same run directory is
refused (exit 4). Commands sent while no engine ran are refused, except a kill.

Either process can be restarted alone. Do not delete the ring files while the other one is running.

## What this does and does not prove

- **Replay.** The tape is fast-forwarded to the last journalled moment, so the market waits for the restart. The
  simulated venue dies with the engine, so treating open orders as cancelled is exact here.
- **Live, not built.** The market moves on while the engine is down, and orders may still rest or fill at the
  venue. A live gateway needs cancel-on-disconnect, confirmation of each unproven order, and missed fills from
  the venue or a drop copy before anyone re-arms.
- **Live, order ids.** An order leaves before its journal record is written. A crash in between would make the next engine
  use the id again. Write the journal first before any live gateway is built (`docs/FORMAL.md`).
- **Process crash, not power cut.** Use `--journal-fsync 1` to survive a power cut; it is slow, and not tested that way.
- **Not restored:** the toxicity monitor's recent fills and the order counters. They restart from zero.
- **A killed engine sends nothing by itself.** The scheduled flatten at 15:59:30 is skipped while the kill switch is
  tripped, so a position can stay open overnight. Someone must act: *Flatten* in the console works while killed, and
  a re-arm before 16:00 lets the schedule catch up. `--flatten-when-killed 1` restores the old behaviour.
- When quoting stops (switched off, feed gap, event pause, kill), a cancel also follows every order whose last message
  is still in flight. Such an order can rest only for the time between the two messages.
- An operator re-arming needs a living warm path.

## Tests

`engine_recovery_tests` covers every truncation point and a flipped bit in every byte before the last record.
`tests/fault_injection.py` kills real processes:

    python3 tests/fault_injection.py crash --day DIR --symbols A,B,C --trials 50
    python3 tests/fault_injection.py warm  --day DIR --symbols A,B,C --trials 40 --timeout-ms 500
