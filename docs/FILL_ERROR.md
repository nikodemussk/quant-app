# The fill error of 30 December 2026: the profit was not real

**Every profit this repository reported for the stock market maker on real days is withdrawn.** With the error fixed, the frozen desk loses
money on all 22 recorded days, about $1,630 a day. Do not trade it.

## What was wrong

Nasdaq displays some orders a tick away from the price they trade at (such as a price-to-comply order that would lock another market).
When one trades, the ITCH feed sends `C` ("executed with price") instead of `E`, with the real price. The decoder dropped that price.
The simulator then believed the trade happened at *our* price, behind us in the queue, and gave us the fill.
In truth the price had never reached us: these were buys just before the price rose and sells just before it fell.

Checked in the raw files by a program that shares no code with the engine (12 name-days, 2019 to 2025):

| | `E` executions | `C` executions |
|---|---|---|
| An older order was still waiting at the displayed price | 0.0% to 0.6% of shares | 67% to 100%, mostly above 97% |
| Traded at a better price than displayed | not possible | 88% to 100% |
| Share of the volume | 94% to 99% | 1% to 6% |

In 24 other name-days a reviewer found the same, with an older order waiting for 63% to 100% of `C` shares, and `C` at 0.3% to 7.9% of the volume.

They are a few percent of the market's volume but were a third of our fills, and the only profitable ones: about +0.9 cents a share after ten seconds,
against -0.13 to -0.45 for the others (4 name-days).

## What it did to the result

Same desk, same 21 days, net a day:

| | 2019 to Jan 2020 | 2021 | Dec 2025 | 2026 | Mean | Days in profit |
|---|---:|---:|---:|---:|---:|---:|
| As reported before | $2,118 | $3,390 | $1,341 | $2,029 | $1,930 | 21 of 21 |
| **Corrected** | **-$2,037** | **-$1,280** | **-$1,499** | **-$1,164** | **-$1,635** | **0 of 21** |

- **Not fees.** Before fees and rebates it loses $2,235 a day: prices move against its fills by more than the spread it earns.
- **No good names to keep.** Not one of the 45 names was profitable in any three of the four periods, so none could be picked for the fourth.
- **One day nobody had used**, 30 May 2019, predicted before it was opened: -$2,037. Result: **-$1,601**. The old simulator would have shown +$3,129.

The corrected simulator also counts hidden trades for both sides of the book. That is worth about -$30 a day.

## Tried on the corrected simulator

Twelve changes, written down before their results were seen, 21 days each, before the hidden-trade correction. All lose in every period. Best: wider quotes (minimum half spread 0.65 ticks), -$896 a day;
only behind long queues (1,500 shares), -$893. Both gain mostly by trading less. At 10 µs instead of 50 the desk still loses $1,425 a day, and at a rebate of
$0.0030 a share $906. A search on the *old* simulator would have picked a smaller position skew, which gained in every
period there; much of that gain was the error.

| Change | Net a day | Change | Net a day |
|---|---:|---|---:|
| None | -$1,602 | Skew 1.5 ticks | -$1,441 |
| Only behind 1,500 shares | -$893 | Smaller spread to enter | -$1,535 |
| Half spread 0.65 | -$896 | Exit at markout 0 | -$1,610 |
| Half spread 0.35 | -$2,508 | Step back from thin levels | -$1,600 |
| Half spread 0.2 | -$3,361 | Pull on imbalance 0.8 | -$1,630 |
| Pause of 1 hour after exit | -$1,088 | Half the inventory | -$1,889 |
| Quote for the rebate | -$2,456 | | |

So the lever that matters is not in this repository: a better view of the price than Nasdaq's own book gives (the other exchanges' quotes, futures),
or not trading. Not trading is the best known setting.
Two other exchanges were tested on 31 December 2026 and did not help: [OUTSIDE_PRICES.md](OUTSIDE_PRICES.md).

## Is the corrected simulator right?

An independent reviewer tried to refute it in both directions. The strongest test: take 104,318 real displayed orders of 100 to 300 shares out of the tape (11 name-days, 2019 to 2026)
and put a simulated order in the place of each.

| | Real orders | Simulated |
|---|---:|---:|
| Filled | 8,984 | 8,834 |
| Value 10 s after the fill, cents a share, by name-day | -0.25 to -0.86 | -0.27 to -0.92 |

No simulated order was filled where the real one was cancelled unfilled, and none of 28,074 desk fills had shares still in front of it. Part of the agreement follows from the
method when another order stood behind. What remains, in dollars a day on five days that lose $1,742:

| | Effect |
|---|---|
| When we are last in the queue and a trade empties the level, our fill comes late or not at all | **flatters, up to $556** |
| One SEC fee ($20.60 per $1m) is used for every year; some years had a lower one or none (not checked against the SEC) | too harsh, up to about $200 |
| An order that crosses ours always trades with us; a post-only one would not | too harsh, $170 at most |
| Quotes of other exchanges are unknown, so some of our orders would themselves have been repriced | unknown |

So the loss is not a worst case, and nothing found comes near turning it into a profit.

## What else it touches

| Document | Status |
|---|---|
| [ROUND8.md](ROUND8.md), [FRESH_DAYS.md](FRESH_DAYS.md), [BACKTEST_RESULTS.md](BACKTEST_RESULTS.md), [PROFIT_LEVERS.md](PROFIT_LEVERS.md), [STATISTICS.md](STATISTICS.md) | Dollar results and "supported" verdicts withdrawn; "refuted" for December 2025 stands (the error only flattered). Kept as a record |
| [ETF.md](ETF.md) | Taking a lagging quote: not affected. Its test B2 counted `C` trades as fills at the touch, 1% to 6% of volume. Code fixed, not rerun |
| Synthetic days, futures, and all studies of weather, rates, shops and statements | Not affected: no such messages there |

## Why nobody noticed, and what would now

The reference journals and the engine's fingerprint only prove that behaviour does not *change*. The built-in session of `fresh_day.py` had no `C` messages.
It has now, a test covers both sides (`SimVenue.ATradeAtABetterPriceThanOursDoesNotFillUs`), and the sign to look for is written here: **a fill while
others are still in front of us in the queue is a warning**; for plain displayed orders it almost never happens. `--legacy-fills 1` reproduces the old numbers (176 of 176 name-days identical).

Still a simulation: it cannot know how others would react to our orders.
