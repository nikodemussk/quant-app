# Long-term strategy: weather and natural gas

Separate from the market maker: it decides once a week and holds for weeks. Code: [`longterm/`](../longterm/README.md).

## Plan, written before any price was downloaded

**Question.** Does the weather where Americans live say anything about natural gas futures that the price does not already say?

**Why gas.** Weather drives gas demand directly (heating, and power for cooling), so this is where location data has the best chance.

**Location data.** 16 metropolitan areas with their coordinates and population, each matched to its nearest NOAA station with a record since 1986. Demand is
the distance of the day's mean temperature from 65 F, weighted by population. Normal is the same date (7 days either side) in the ten years before.

**Prices.** EIA's daily settlements of the second natural gas contract, with rolls into the third. They end on 5 April 2024.

**No look-ahead.** Weather counts as known two days later. A decision on Wednesday uses Wednesday's price, trades at Thursday's settlement and earns from
Friday. Costs: 0.10% of every amount traded, and both sides of every roll.

**Risk.** Sized to 10% volatility a year from the last 60 days, never more than the capital.

**Choice.** Six candidates: surprise over 7, 14 or 30 days, followed or faded. The best Sharpe ratio in **1997 to 2010** is chosen.

**Test.** The chosen rule runs once on **2011 to 5 April 2024**. Mean yearly return after costs with its 95% interval (Newey-West, 20 days): wholly above
zero, supported; wholly below, refuted; otherwise not settled. A 12-month trend rule and always-long are shown next to it, without a verdict.

**Known limits.** Prices react to forecasts, and this uses observed weather, which is later and weaker. Populations are fixed at about 2010, inside the
training years. Stations that stopped before 2024 are left out, which uses knowledge of the future but says nothing about prices. One market is one bet.

## Results

**Training, 1997 to 2010** (3,306 days). Following the 7-day surprise scored best, but weakly.

| Candidate | Return a year | 95% interval | Sharpe |
|---|---:|---:|---:|
| **7 days, follow** | **0.80%** | -2.11% to 3.72% | **0.13** |
| 7 days, fade | -2.47% | -5.41% to 0.46% | -0.39 |
| 14 days, follow | -0.57% | -3.71% to 2.58% | -0.09 |
| 14 days, fade | -0.81% | -3.96% to 2.34% | -0.13 |
| 30 days, follow | -1.57% | -4.94% to 1.80% | -0.25 |
| 30 days, fade | 0.50% | -2.86% to 3.87% | 0.08 |

**Test, 2011 to 5 April 2024, run once: not settled.**

| Rule | Return a year | 95% interval | Sharpe | Worst fall |
|---|---:|---:|---:|---:|
| **Weather, 7 days, follow** | **0.06%** | **-3.72% to 3.83%** | **0.01** | 25.2% |
| 12-month trend (comparison) | 4.47% | -1.26% to 10.19% | 0.41 | 24.1% |
| Always long (comparison) | -4.07% | -9.84% to 1.70% | -0.38 | 48.7% |

- **No sign of an edge from observed weather.** The estimate is about zero. A likely reason, not tested: forecasts put the weather into the price first.
- Trend did better but is not proven either, and it was only a comparison.
- **Do not trade it.** Another try needs a new idea (for example archived forecasts as they stood on the day) and prices after April 2024, because
  2011 to 2024 is now spent.
