# Formal verification: what is proved, what was found, and TLA+ or Lean

**TLA+ is the better tool for this project.** Its worst risks are messages that cross, processes that die at the wrong moment and
two programs sharing memory. TLC, the TLA+ checker, tries every order of events and prints the one that goes wrong. Lean proves more,
but only what you already believe: it does not show you what you missed. Lean keeps a small job here, exact arithmetic.

```bash
formal/get_tools.sh lean       # once: TLC (2 MB), Lean 4 (600 MB); pinned by checksum, kept in formal/.tools
python3 formal/check.py        # everything, about 1.5 minutes on 4 cores; tools/ci.sh runs it too
python3 formal/check.py gap-self-trade    # one claim, with its counterexample step by step
python3 formal/eval.py models  # plants bugs in the models and counts who notices
```

## What it found

TLC refuted these claims about the code. The first six were then reproduced on the real C++ classes (`formal_link findings`).

| Gap | How it happens | In 924 recorded symbol-days | Matters |
| --- | --- | --- | --- |
| **Our buy can meet our own sell** (fixed) | The self-trade check looks only at confirmed orders, not at those on their way | 737 times, on 168 of them | At a real exchange, yes: self-trades are a compliance matter |
| **Position limit can be passed** (fixed) | A replace asks for full size again while the old order is still filling | 2 fills on one day: 2,009 shares, limit 2,000 | Small in size, but a limit that is not a limit |
| **Position limit with the ladder** (fixed) | The second order ignores the first, which is still on its way | not measured: the ladder is off | Up to one order size too much; use the fix with the ladder |
| **Flatten can turn a long position short** (fixed) | A quote fills while its cancel is on the way, and Flatten sells those shares again | not measured: needs an operator. In a contest on 20 of them, 14 of about 4,640 presses | Yes |
| Venue cancels during a replace | The state machine forbids it, so the kill switch trips | does not occur in replay | Fails safe. The FIX adapter translates it; the OUCH adapter does not when a cancel already follows the replace |
| Order id used twice after a crash (fixed) | The order leaves before its journal record is written | cannot occur with the simulated venue | At a live venue, yes |
| Re-arm clears a kill nobody saw (fixed) | A re-arm given just before the engine trips itself arrives just after | not measured | Yes, but rare |

### The fix for the first three: `count_in_flight`

Before a quote is sent, the engine then counts everything its own open orders can still do, messages on their way included. A quote that could
break the limit or meet our own quote waits until a report has come in and the market moves again. A replace that has to wait becomes a cancel. An
unfinished flatten and an on-close order are counted too. Only quotes are held back, never a flatten, a hedge or an on-close order.

| | Off | On |
| --- | --- | --- |
| TLC, both rules, also with two buy orders | refuted | hold |
| The three counterexamples on the C++ classes | 3 happen | 0 |
| 3,000 random sessions: fills beyond the limit, meetings with our own order | 1,095 and 2,367 | 0 and 0 |
| 924 recorded symbol-days, golden replay settings: the same two | 2 and 737 | 0 and 0 |
| Orders sent on those days | 724,494 | 798,748 |
| Frozen desk, 21 days, net a day (`tools/count_in_flight.py`) | $1,930 | $1,928 |

The change in profit is -$2.1 a day, 95% -$18.2 to $14.1: no cost found at these limits. These days were used before and fills are simulated. At a real
exchange a self-trade also costs fees and explanations, which the replay does not show.

**`mm_engine` and `paper_trader` have it on** (`--count-in-flight 0` switches it off). `backtest` and `futures_backtest` have it off, so recorded results
stay reproducible, and take `--count-in-flight 1`. `fix_client` has no option for it.

**Is the engine then running something the backtest never measured? No.** Both are the same class with the same switch, and tests hold them together:

| Test | Result |
| --- | --- |
| `tests/engine_equals_backtest.py`: the whole `mm_engine` program against `backtest --count-in-flight 1`, 8 symbol-days | all 11,536 fills identical; 4 of the 8 days differ with the switch off, so the test would notice |
| `tests/connectivity/udp_equivalence.sh`: `paper_trader` over the network, one recorded day | all 317 fills identical (one QQQ day by hand: 3,158) |
| `golden_replay`: 12 recorded journals with it off, 12 with it on | identical to the recorded ones |

**An independent review tried to break it** with its own random generator, all sequences of five events (983,040) and the FIX and OUCH mock venues. With
ordinary quoting it found no violation. It found two ways past the limit around a flatten and an on-close order; those are closed now, except
that a quote already open when an on-close order is sent can still fill as well (4 fills in 8,000 random
sessions with an auction, which neither program uses). The attack programs are not in the repository.

**Small limits are costly.** Near the limit a replace becomes cancel, wait, new. In that review's replay of recorded days:

| Position limit, with quotes of 200 | Messages | Fills |
| --- | --- | --- |
| 2,000 (the default) | +0.1% | -0.1% |
| 1,000 | +0.4% | -0.1% |
| 400 | +32% | -2.3% |
| 200 | +57% | -12% |

**Two older gaps the review found, now fixed, whatever the switch says:**

| | Before | Now |
| --- | --- | --- |
| A position beyond the limit, such as after a restart or a lower limit | Beyond it by more than one quote, the check refused the reducing order too: 2,000 against a limit of 1,000 stayed 2,000 | An order that makes it smaller is allowed, one that flips it too far is not: it works down |
| Lowering only the risk limit | A bid that already rested stayed and could pass the new limit: 400 against 200 | That side is pulled at once, messages on their way included |

TLC proves both for small bounds (`limit-lowered`). In 3,000 random sessions the limit was lowered 6,833 times: nothing was left that could pass it, and
all 43 positions beyond it came down. Four bugs planted in these two fixes are caught. The recorded journals and the frozen engine's
fingerprint are unchanged.

- A fill can still arrive before the cancel does: about one round trip.
- A risk limit below the quote size now shrinks the quotes. Before, the engine went silent.
- With the ladder (off by default), use `count_in_flight` as the trading programs do. Without it, both levels can leave at once and still pass a
  lowered limit.
- `--max-pos-usd` is a target for the quoter. The check protects the limit in shares.

### The last three: Flatten, order ids, re-arm

**Flatten** first calls back every order of ours and sends one order for the whole position when the exchange has confirmed that nothing is left. Four designs
competed on 20 recorded symbol-days (about 4,640 presses) and in a hostile random market (31,750 presses):

| Design | Wrong side, recorded | Wrong side, random | Not flat, random |
| --- | --- | --- | --- |
| Send at once (before) | 14 (1,463 shares) | 8,835 | 3,389 |
| **Wait, then one order** (chosen) | 2 (116 shares) | 0 | 0 |
| Send the safe part at once, the rest later | 2 | 0 | 0 |
| The same with retries | 2 | 0 | 0 |

The two that remain are our own quote filling during the round trip; the order that follows cleans them up. Waiting costs one more round trip, 150 instead of 75 µs.

An independent reviewer then broke the first version: it gave up silently when one side of the book was empty, a hedge on its way upset the books, a kill cancelled a
scheduled flatten for good, and over OUCH a cancel sent behind a replace was lost, so it waited for ever. All fixed, each with a test. It now needs only the side it
trades with, retries when the price moves (five orders at most), and the console shows *Flattening* and raises an alert after five seconds.

**Order ids** start at the clock (ten per millisecond) with every engine, so none returns after a crash. **A re-arm** names the kill the person saw; after another
one it is refused.

**Still open, for a live venue only:** if the confirmation of a cancel never comes, Flatten waits and alerts; a person has to act. If the computer's clock is set
back between two engines, ids can repeat.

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

TLA+ describes a design, not a language, so the same `ShmRing.tla` covers `MappedRing.java`. `RingModelTest.java` ties the real class to it:

| Check | Result |
| --- | --- |
| Every sequence of 8 actions on a tiny ring and of 7 on a larger one, beside a Java copy of the model | 397,781 runs, all agree |
| Random runs: odd lengths, wraps, writes during a read, readers and writers that die | 800,000 steps, all agree |
| TLC explains what the Java class did | 1,085 runs, 30,824 lines; 6 of 6 altered runs rejected |
| Java against the real C++ ring, with slow and dying readers | 200,000 records each way |

14 bugs were planted in `MappedRing.java`, listed before the first run by the author of the test. The new test catches 11, the existing `WarmSelfTest` 3.
**The other three are about memory order, and no running test here catches them:** x86 hides them and the JDK has no ThreadSanitizer. A rule on the
source text was added after that and flags them, which proves little. `python3 formal/eval_java.py` runs the checks, `... bugs` the eval.

Not covered: ARM processors, `skipBacklog`, the heartbeat, and a writer that dies anywhere but in the copy.

## Limits

- The model has no on-close order, and in its fix claims no flatten; there the evidence is the random attacks above.
- Bounds are small: two prices, sizes of one or two lots, two or three orders, up to three deaths. `check.py --deep` goes further.
- Fees, the collar, the throttle, the hedge, the auction and the FIX and OUCH sessions are not modelled.
- The self-trade count comes from replay, where our two orders do not trade with each other. It counts meetings, not trades.
- Real days ran with the default settings of the golden replay, not those of the frozen desk.
