# How much do the backtests actually show?

> **Withdrawn on 30 December 2026.** The dollar results below came from a simulator that gave fills a plain order of ours could not have had. Corrected, the desk loses
> money on every recorded day: [FILL_ERROR.md](FILL_ERROR.md). Kept as a record.

Short answer: the published results are consistent with a real edge, and three days cannot establish one. The most useful
next step is new days, run once each with the frozen configuration.

## The tools

| Tool | Question it answers |
| --- | --- |
| `tools/uncertainty.py` | How sure can we be about the daily PnL, and how many days would settle it? |
| `tools/stress_grid.py` | At which latency, impact, rebate and fees does it stop making money? |
| `tools/pnl_attribution.py` | How much came from spread, rebate, adverse selection, inventory and fees? |
| `tools/fresh_day.py` | What does the frozen configuration earn on a day nobody has looked at? |

Standard library only. Each file's header has the options. Tests: `QA_BUILD=build python3 tests/tools_tests.py`.

## Do the intervals work? A test against known truth

`python3 tools/uncertainty.py --coverage --reps 1000` simulates desks of 8 names whose true daily mean is known, and counts how
often a nominal 95% interval contains it. 95% is the target. Simulation error is about 1.4 points (2.1 at 100 days).

| Days | Daily PnL | Days resampled | Days, then names | t interval | Minutes only, no day-wide effect | Minutes only, 70% day-wide |
| --- | --- | --- | --- | --- | --- | --- |
| 3 | normal | 74.6% | 86.7% | 95.6% | 92.0% | 67.5% |
| 3 | occasional large losses | 75.0% | 89.1% | 95.3% | 93.7% | 74.2% |
| 3 | 1 day in 50 is a crash | 70.1% | 82.8% | 95.0% | 83.5% | 58.9% |
| 10 | normal | 90.2% | 94.6% | 95.2% | 92.3% | 69.1% |
| 10 | occasional large losses | 88.3% | 93.8% | 94.0% | 93.4% | 69.3% |
| 10 | 1 day in 50 is a crash | 84.1% | 89.2% | 91.3% | 69.3% | 43.5% |
| 30 | normal | 94.1% | 97.2% | 95.3% | 93.9% | 70.9% |
| 30 | occasional large losses | 91.3% | 95.6% | 94.0% | 94.0% | 67.7% |
| 30 | 1 day in 50 is a crash | 80.9% | 85.0% | 84.4% | 65.0% | 35.7% |
| 100 | normal | 93.5% | 96.8% | 94.2% | 92.5% | 69.8% |
| 100 | occasional large losses | 94.0% | 96.5% | 94.5% | 94.2% | 67.5% |
| 100 | 1 day in 50 is a crash | 89.2% | 90.8% | 89.8% | 69.0% | 40.0% |

- **Three days: a "95%" bootstrap is really about 75%.** It can only reshuffle three totals. Also resampling names
  raises that to 83% to 89%, for the wrong reason: it adds noise, not information about other days.
- **Minute-level intervals measure those days, not the strategy.** They work only if nothing is common to a whole day. If 70% of
  the variance is day-wide, coverage is about 70% at any sample size. Three days cannot show which case applies.
- **The t interval holds up** even at three days, in worlds where days are independent and not extreme. It is honest by
  being very wide. It cannot fix days that were used to choose the strategy.
- **Rare crashes defeat every method.** If one day in 50 is a disaster, 30 days give 81% to 85%, because just over half of
  such samples contain no disaster at all. No statistic can see a risk that has not happened yet; the loss limits have to cover it.

So the tool gives no interval as such below 10 days, and calls it rough below 30. Within a day it uses 30-minute blocks:

| Minute-to-minute correlation | 1-min blocks | 10-min blocks | 30-min blocks | 60-min blocks |
| --- | --- | --- | --- | --- |
| 0.0 | 91.8% | 95.4% | 92.0% | 90.4% |
| 0.8 | 46.2% | 87.8% | 89.4% | 88.0% |

One-minute resampling fails badly when minutes are correlated. Blocks fix most, not all, of it: treat that line as slightly too narrow.

## What the published numbers support

`python3 tools/uncertainty.py --published`. Rounds 4 to 6 were published at a 0.20¢ rebate, without impact, and before the
sale fees that round 7 added (roughly half of round 6's profit). Read these for their spread, not their level.

| Published result | Daily nets | Mean | t range, if days are independent and normal |
| --- | --- | --- | --- |
| Round 4, four names, names chosen out of sample | $420, $1,146, $194 | $587 | −$649 to $1,822 |
| Round 5, 16 names (partly in sample) | $2,971, $2,715, $2,965 | $2,884 | $2,521 to $3,247 |
| Round 5, 12 names never used for tuning | $2,276, $933, $2,149 | $1,786 | −$56 to $3,628 |
| Round 5, new minus old settings on those 12 | $489, −$46, $977 | $473 | −$798 to $1,744 |
| Round 6, all 44 new names | $2,131, $2,965, $3,980 | $3,025 | $725 to $5,326 |
| Round 6, 44 names, chosen out of sample | $3,616, $3,574, $5,301 | $4,164 | $1,716 to $6,611 |

They do support:

- Before the sale fees, every selected set made money on all three days. That is encouraging, and also what a coin flip gives 25% of the time.
- Round 6 clears zero under the t assumptions, before sale fees. It is the strongest evidence in the repo.

They do not support:

- **That the new settings beat the old.** On the unseen names the improvement is $473 a day with a range that spans zero, and
  it lost on one of three days. BACKTEST_RESULTS.md calls this "the cleanest sign they generalise"; it is a weak one.
- **The apparent steadiness of round 5.** A $146 spread across three days is itself uncertain by a factor of about six
  ($76 to $918), and some settings were tuned on four of those names over the same days.
- **$3,800 a day (round 7).** Only the three-day total was published, so its uncertainty cannot be computed at all. The 45 names were
  picked using the same three days. NIO alone, on a stock that rose about 50% on one of them, is 15% of the total, and 8 of
  the 45 names make up half of it. Publish the per-day figures when the data is next at hand.

How many days would settle it (5% test, 80% power)?

| True edge per day | Day-to-day sd | Days needed |
| --- | --- | --- |
| $3,777 | $1,000 | 3 (plan for 10) |
| $3,777 | $3,000 | 7 (plan for 10) |
| $3,777 | $6,000 | 22 |
| $3,777 | $12,000 | 81 |
| $500 | $1,000 | 33 |

If the edge is anything like the claimed size, **10 to 20 fresh days** would very probably show it. The sd is the unknown.

## Attribution and repricing, checked against the engine

Synthetic days with ten different seeds, at every horizon (1, 10 and 60 s):

- The parts sum to the ledger's net exactly, and that net equals the engine's to the cent.
- The mid used for spread capture appears in the recorded order book at the exact event of every fill, and spread plus adverse
  selection matches a markout computed independently from that book.
- Net PnL repriced for random rebates and fees equals a real rerun to the cent, with identical fills.

That comparison caught a real mistake: for taking orders the engine's `ticks_from_touch` is measured from our limit price, not
the price paid, which put flattening trades in the wrong bucket. The tools now work from the first price of each sweep.

Two more details matter. The engine's per-share fee rounding uses fused multiply-add, so the tools mirror it (today it only
decides sales at exactly $925.00). And repricing is valid only while fees cannot influence quotes, so the grid refuses the edge gate,
the toxicity rule and runs near the loss stop.

Synthetic profits say nothing about markets: on generated days the strategy even earned more at 100 ms than at 5 µs, which is noise.

## The frozen protocol

`tools/frozen_config.json` holds the frozen desk (now round 8, see ROUND8.md; round 7 is kept in `tools/round7_config.json`). `docs/fresh_days.jsonl` records
its hash, a fingerprint of the engine's behaviour in a built-in session, and the three days already spent. Then:

```bash
python3 tools/fresh_day.py data/itch/subsets/YYYYMMDD
```

A day is logged before it is run and can produce one result only. Commit the log after every run. If the engine's default
behaviour changes on purpose, use `--freeze "reason"` before looking at any new day. Restarting the day count is the honest
choice after that, since the earlier results belong to a different strategy.
