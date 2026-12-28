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

## Results

Settings frozen by the rules: selection leaves above 4.5 ticks of spread and returns below 3.5, with the own-fill
markout rule effectively off (it lowered edge on the tuning seeds); hedge from $200k back to $100k. **No hedge
setting with a tighter band met the cost limit:** a $50k band hedged to zero cost about $9,700 a day in tuning.

Held-out, 30 seeds, means per day:

| | Net PnL | sd of net | Edge | 1-min sd | Drawdown |
| --- | ---: | ---: | ---: | ---: | ---: |
| default | $1,357 | 1,370 | 1,841 | 68.2 | 1,299 |
| selection | 1,336 | 1,087 | 1,684 | 53.0 | 994 |
| hedge | 835 | 1,367 | 1,011 | 64.0 | 1,294 |
| auction | 1,360 | 1,439 | 1,836 | 68.5 | 1,299 |
| all three | 967 | 1,042 | 1,132 | 50.2 | 975 |

| | Paired difference, 99.17% interval | Verdict |
| --- | --- | --- |
| H1 selection, edge | -156 [-358, +45] | **not supported**; the estimate has the wrong sign |
| H2 selection, net | -21 [-459, +418] | no change detected; the interval is wide |
| H3 hedge, 1-min sd | -4.2 [-5.8, -2.5] | supported, but only 6% |
| H4 hedge, net | -522 [-815, -229] | supported: it costs money |
| H5 auction, net | +3 [-78, +85] | **not shown** |
| H6 all three, net | -390 [-829, +49] | not shown |

Descriptive, with the same interval width but outside the six comparisons:

- Selection lowered 1-minute sd by 15.2 [12.6, 17.9] and drawdown by $305 [112, 498]. It also traded 23% less
  (6,937 fills a day against 9,035), so much of this may simply be less trading. No equal-volume control was run.
- The hedge did not change drawdown (-5 [-169, +158]) or day-to-day sd (ratio 1.00 [0.82, 1.23]).
- The auction with fills 1 or 3 ticks worse: net -6 and -26, neither distinguishable from zero.
- The strict-pull rule changed nothing on any of the 30 days. So they say nothing about whether
  it works; that evidence is in `tests/portfolio_tests.cpp`.

**Conclusion:** leave all three off. Selection lowered risk along with trading, without a gain in edge. The hedge is not worth
its cost here. The auction moves too few shares (about 960 a day) to matter.

## Model assumptions

- **Auction.** One on-close order at 15:54, for at most 10% of the expected auction, taken as 5% of the day's volume
  so far. It fills at the official price, at most 10% of the shares matched, for an assumed $0.0016 a share plus
  regulatory fees. Orders arriving from 15:55 are rejected. Once accepted, not even the kill switch can cancel it.
  Whatever is not committed is flattened at 15:59:30. Imbalance messages are not decoded.
- **Hedge.** Immediate-or-cancel at the touch, through the normal pre-trade checks and kill switch, with its own
  share limit. Our own opposite quote is cancelled first. Betas come from 30 s returns, pulled toward 1 early on.
- **Selection.** An unselected name quotes only the side that reduces its inventory, never through zero.
- All three exist in the backtest only. `mm_engine` has no switches for them.

## Reproduce

```sh
tools/portfolio_experiment.py tune    --bin build --work results/portfolio
tools/portfolio_experiment.py holdout --bin build --work results/portfolio
```
