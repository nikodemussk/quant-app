# Formal verification: what is proved, what was found, and TLA+ or Lean

**TLA+ is the better tool for this project.** Its worst risks are messages that cross, processes that die at the wrong moment and
two programs sharing memory. TLC, the TLA+ checker, tries every order of events and prints the one that goes wrong. Lean proves more,
but only what you already believe: it does not show you what you missed. Lean keeps a small job here, exact arithmetic.

```bash
formal/get_tools.sh lean       # once: TLC (2 MB), Lean 4 (600 MB); pinned by checksum, kept in formal/.tools
python3 formal/check.py        # everything, under a minute on 4 cores; tools/ci.sh runs it too
python3 formal/check.py gap-self-trade    # one claim, with its counterexample step by step
python3 formal/eval.py models  # plants bugs in the models and counts who notices
```

## What it found

TLC refuted these claims about the code. The first six were then reproduced on the real C++ classes (`formal_link findings`).

| Gap | How it happens | In 924 recorded symbol-days | Matters |
| --- | --- | --- | --- |
| **Our buy can meet our own sell** (fix ready, off by default) | The self-trade check looks only at confirmed orders, not at those on their way | 737 times, on 168 of them | At a real exchange, yes: self-trades are a compliance matter |
| **Position limit can be passed** (same fix) | A replace asks for full size again while the old order is still filling | 2 fills on one day: 2,009 shares, limit 2,000 | Small in size, but a limit that is not a limit |
| **Position limit with the ladder** (same fix) | The second order ignores the first, which is still on its way | not measured: the ladder is off | Up to one order size too much; use the fix with the ladder |
| **Flatten can turn a long position short** | A quote fills while its cancel is on the way, and Flatten sells those shares again | not measured: needs an operator | Yes: check the position after pressing Flatten |
| Venue cancels during a replace | The state machine forbids it, so the kill switch trips | does not occur in replay | Fails safe; the OUCH and FIX adapters translate it |
| Order id used twice after a crash | The order leaves before its journal record is written | cannot occur with the simulated venue | Must be fixed before any live venue |
| Re-arm clears a kill nobody saw | A re-arm given just before the engine trips itself arrives just after. Read in the code, not reproduced | not measured | Yes, but rare: the command does not say which kill it is for |

### The fix for the first three: `--count-in-flight 1`

Before a quote is sent, the engine then counts everything its own open orders can still do, messages on their way included. A quote that could
break the limit or meet our own order waits for the next report. A replace that has to wait becomes a cancel. It covers quotes, not the hedge,
the auction or a flatten.

| | Off | On |
| --- | --- | --- |
| TLC, both rules, also with two buy orders | refuted | hold |
| The three counterexamples on the C++ classes | 3 happen | 0 |
| 3,000 random sessions: fills beyond the limit, meetings with our own order | 1,095 and 2,367 | 0 and 0 |
| 924 recorded symbol-days, golden replay settings: the same two | 2 and 737 | 0 and 0 |
| Orders sent on those days | 724,494 | 798,748 |
| Frozen desk, 21 days, net a day (`tools/count_in_flight.py`) | $1,930 | $1,928 |

The change in profit is -$2.1 a day, 95% -$18.2 to $14.1: no cost found. These days were used before and fills are simulated. At a real
exchange a self-trade also costs fees and explanations, which the replay does not show.

**It is off by default** in `backtest`, `futures_backtest`, `mm_engine` and `paper_trader`, so recorded results stay reproducible; `fix_client`
has no option for it. With it off, the golden journals and the frozen desk's results are identical to before.

**Still open:** Flatten, the order id after a crash, and the blind re-arm. For the last two a fix is checked as a model only: write the journal
before sending (`fix-write-ahead`), put the number of the kill into the re-arm (`fix-epoch-in-rearm`).

Documented limits show up as well, as they should: a power cut without `--journal-fsync 1`, and orders left behind without
`strict_pull`. All gaps are listed in `formal/models.py` as claims that must stay refuted, so a fix is noticed.

## What holds

| Model | Claims, for every order of events within the bounds |
| --- | --- |
| `OrderFlow.tla` | No illegal transition; both sides agree once nothing is in flight; after a stop nothing of ours is left resting |
| `SpscRing.tla`, `ShmRing.tla` | Nothing lost, repeated, reordered or half-read; unread data is never overwritten, even if either process dies |
| `Journal.tla` | After any crash, also during recovery: books are complete, nothing reported is taken back, ids do not repeat (simulated venue) |
| `Watchdog.tla` | Without a living warm path the engine stops quoting within the timeout; it stays killed until someone re-arms |

| Proof, for all sizes | |
| --- | --- |
| `Ring.lean` | The same ring for every capacity and any number of messages |
| `Ledger.lean` | Profit is exactly the sum over fills, their order does not matter, a crash is invisible, 64 bits last 1.8 billion fills |
| `Contract.lean` | Futures prices convert there and back exactly, for all 17 contracts |
| `Exposure.lean` | Counting orders in flight is enough to keep any position limit (what `--count-in-flight` does) |
| `OrderState.lean` | A finished order never comes back; no order can get stuck |

## Does it describe the real code?

A model is not the code. `formal_link` ties them together: the same tables, 20,000 random fills and quotes with identical results in C++ and
Lean, both rings and the journal driven through deaths and interleavings, and 3,000 random sessions of the real market maker.

TLC also reads journals the engine wrote and must explain every line. It explained five whole days (CSCO, BAC and AMD on 30 July 2019, SNAP on
13 July 2021, GE on 9 December 2025), 294,879 lines, and rejected all six altered journals. Four busier days ran out of memory. This check also corrected the model:
its venue had allowed only one fill per flatten.

## Eval: who notices a bug?

27 plausible bugs, fixed and committed (`a3aeab5`) before the first run. The checks were then improved, not the bugs, so
the second figure is flattering: read the first as the honest one.

| Checker | Bugs planted | First run | After improvement |
| --- | --- | --- | --- |
| TLA+ models | 22 | 17 | 20 |
| Lean proofs | 11 | 9 | 9 |
| Existing C++ suites and golden replay, on the C++ code | 23 | 19 | 19 |
| `formal_link`, on the C++ code | 23 | 8 | 21 |
| Both on the C++ code together | 23 | 19 | 23 |

- **Four bugs passed every existing C++ test:** three in the shared-memory ring between engine and warm path, and a missing memory barrier.
  The three ring bugs also passed the 43 end-to-end checks and 94 crash checks. All four are now caught.
- **Missed by TLA+:** leaving out the extra cancel after an order in flight (a second mechanism catches it later) and a transition nobody uses.
- **Missed by Lean:** a wrong fee formula and a wrong contract table. A proof cannot know that a definition is wrong; comparing with the C++ can.

The table is from before the fix. Three slips planted in the fix itself, in the model and in the C++ code: TLC catches all three (one only after a
claim with two larger buy orders was added), `formal_link` all three, the unit tests two.

## TLA+ against Lean

| | TLA+ (TLC) | Lean 4 |
| --- | --- | --- |
| Gaps found in this code | all seven above | none by itself |
| A wrong claim gives | the shortest sequence of events that breaks it | a proof that does not go through |
| The same ring | 56 lines, capacities 2, 4 and 8 | 106 lines, every capacity |
| The same six bugs planted in both | 5 caught | 6 caught |
| Four harmless edits | 0 false alarms | 1 (the proof has to be repaired) |
| Can judge a real journal | yes, line by line | not without writing a checker |
| Weakness | only small bounds: a bug that needs more goes unseen | says nothing about events left out of the model |
| Size | 2 MB and Java | 600 MB download |

I wrote both sides, so the effort was not measured independently. The bugs were chosen by the author of the checks as well.

**When Lean would win:** pricing or risk mathematics that must hold for every input, or a matching engine of our own.

## The Java side

TLA+ describes a design, not a language, so `ShmRing.tla` and `Watchdog.tla` already describe both ends of the ring. `MappedRing.java` was compared
with the model by reading only: its steps are the same (copy the record, then publish the tail; read, then publish the head). What is missing is
a program like `formal_link` that drives the Java classes. `WarmSelfTest` and `phase4_gate.py` test the two languages together.

## Limits

- Bounds are small: two prices, sizes of one or two lots, two or three orders, up to three deaths. `check.py --deep` goes further.
- Fees, the collar, the throttle, the hedge, the auction, the FIX and OUCH sessions and the Java half of the ring are not modelled.
- The self-trade count comes from replay, where our two orders do not trade with each other. It counts meetings, not trades.
- Real days ran with the default settings of the golden replay, not those of the frozen desk.
