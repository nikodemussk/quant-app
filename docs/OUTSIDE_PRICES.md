# Do other exchanges' quotes save the desk?

Research only: it places no orders.

## Plan, written and committed before any BX or PSX file was downloaded

**Question.** The stock market maker loses about 0.3 cents a share, because the price moves against its fills ([FILL_ERROR.md](FILL_ERROR.md)). It sees only
Nasdaq's own book. Do the books of other exchanges warn it early enough to step away?

**Data.** Nasdaq publishes the full books of its two sister exchanges, BX and PSX, for eight of the recorded days. Same format, clock and data centre. Both are small
(a few percent of volume), so this is a first test of outside prices, not the last word on them.

**Unit.** Every passive fill of the frozen desk on the corrected simulator, 45 names. Its worth: price against the Nasdaq mid 10 seconds later, plus the rebate, less the
sale fees, in cents a share.

**When it must be known.** 50 µs before the fill, the desk's latency: a cancel sent later comes too late. Every feature is taken at that moment or before.

**Two models** (ridge regression, penalty chosen by leaving out one tuning day at a time) predict that worth:
- *Own:* Nasdaq's spread, sizes at the touch and their imbalance, change of the mid and signed traded volume over the last 100 ms and 1 s.
- *Own and outside:* the same, plus for BX and PSX their bid and ask against Nasdaq's in ticks, sizes and imbalance at their touch, and their changes and trades over the same times.
- *Placebo:* the outside features as they were 60 seconds earlier. It must not help.

**Rule.** The desk is taken to have cancelled every fill whose predicted worth is below zero.

**Days.** Tuned on 30 Jan, 27 Mar, 30 May, 30 Jul and 30 Aug 2019. Judged once on 30 Oct and 30 Dec 2019 and 30 Jan 2020. All eight days were used before for the desk
itself, never with outside data.

**Verdicts, fixed now, on the three judged days:**
1. *Outside prices add something* if the rule with them saves more dollars than the rule without on all three days, the 95% interval of the difference (bootstrap of half
   hours) is above zero, and the placebo does not pass the same test.
2. *They make the desk worth another look* if, in addition, the fills that are kept earn money on all three days.

**This is a best case.** Cancelling loses the place in the queue, and the filter ignores that. So a failure of 2 is final for these two exchanges; a pass would only earn a test in
the engine itself.

## Result: no, for these two exchanges

**1. Outside prices add something: no. 2. Worth another look: no.** Judged once, 31 December 2026.

| Judged day | Passive fills | All of them | Saved, Nasdaq's book alone | Saved, with BX and PSX | Saved, placebo | Shares kept |
|---|---:|---:|---:|---:|---:|---:|
| 30 Oct 2019 | 7,912 | -$2,790 | $2,737 | $2,696 | $2,714 | 14,032 |
| 30 Dec 2019 | 4,679 | -$1,235 | $1,241 | $1,248 | $1,213 | 2,820 |
| 30 Jan 2020 | 6,765 | -$2,526 | $2,550 | $2,576 | $2,530 | 4,035 |

- BX and PSX save $3 a day *less* than Nasdaq's book alone, 95% -$79 to $79: no difference that can be seen.
- **What the rule learned is not to trade.** It cancels about 99% of the shares, and what it keeps loses $10 a day on average. That is why "saved" is close to the whole loss.
- The five tuning days say the same: differences of -$137 to $21 a day.

**The other exchanges do move first.** On the tuning days, 50 µs before our fill, BX's quote on our side was already behind Nasdaq's for 87% of the shares, against 61% a minute
earlier. But that tells *when* we get filled, not *which* fills are bad:

| BX's quote on our side, 50 µs before | Share of our fills | Worth, cents a share |
|---|---:|---:|
| Equal to Nasdaq's | 13% | -0.20 |
| One tick behind | 36% | -0.29 |
| Two or more behind, or none | 51% | -0.31 |

(PSX: -0.28, -0.25, -0.37.) Even the best group loses. These two tables were made on the tuning days after the plan, as a check of the data.

## What this does not show

- BX and PSX are small. The larger exchanges (NYSE Arca, Cboe) and index futures are not tested: their history has to be bought.
- The models are linear. The groups above show no profitable corner, but a more complex model was not tried.
- Eight days of 2019 and January 2020, one configuration of the desk. A signal worth less than about 0.1 cents a share could be missed.
- The server offers no working checksums (404); the files passed gzip's own check.

Reproduce: `tools/outside_prices.py` (`collect`, `tune`, `judge`), data from Nasdaq's public BX and PSX folders.
