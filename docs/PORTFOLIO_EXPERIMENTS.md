# Live selection, index hedge, closing auction

Everything here is off by default. All results are on `synth_market` days: an invented market with invented
constants. They show what the mechanisms do and what they cost there. **They say nothing about real profit.**

## Plan, committed before any tuning or held-out run

Seen before writing this: one run of each feature at its first default on seed 101, to check that it works. Seeds
101 and 102 are therefore not used below.

- **Data:** `synth_market`, all 8 symbols, 50 µs. Tuning seeds 201-208, held-out seeds 301-330, run once.
- **Desk measures per day:** net PnL; edge (10 s markout of every fill less fees); standard deviation of 1-minute
  desk PnL; largest drawdown on a 10 s grid.
- **Tuning rules.** Selection: highest mean edge of 6 settings. Hedge: lowest 1-minute sd among settings that cost
  less than $1,000 a day in mean net PnL; if none does, the cheapest. Auction: not tuned.
- **Six confirmatory comparisons** against the default, paired by seed, Bonferroni-corrected (99.17% intervals):

| | Comparison | Expected |
| --- | --- | --- |
| H1 | selection, edge | higher |
| H2 | selection, net PnL | no detectable change (inventory noise) |
| H3 | hedge, 1-minute sd | lower |
| H4 | hedge, net PnL | lower: hedging costs money |
| H5 | auction, net PnL | slightly higher |
| H6 | all three, net PnL | lower, because of the hedge |

- Drawdown, day-to-day sd, auction slippage of 1 and 3 ticks, and the strict-pull safety rule are descriptive.

Known before running: the synthetic closing cross prints at the last trade price with no imbalance or impact, so
H5 is close to true by construction and is not evidence. The synthetic index is by construction a perfect
measure of the common factor, which favours the hedge.
