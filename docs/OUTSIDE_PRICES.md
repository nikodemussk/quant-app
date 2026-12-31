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
