# Slow rules on the Treasury curve

Research only: it places no orders. Decides once a week and holds for weeks. Code: [`rates/`](../rates/README.md).

## Plan, written and committed before any rule was run

Before writing this, only file headers, dates and the fit of the curve parameters were looked at. No return was computed.

**Question.** Does trend, carry or curve shape say anything about Treasury returns that is left after costs, and is it more than being long bonds?

**Data.** The Federal Reserve's fitted nominal curve (Gurkaynak, Sack and Wright, `feds200628.csv`, sha256 `8db3461b...`), used from 25 November 1985, when it first
reaches 30 years, to 24 December 2026. Financing is the effective federal funds rate (FRED `DFF`, sha256 `f074545c...`). Constant-maturity yields of the Fed's
H.15 release (FRED `DGS*`) serve only as an independent check. The curve is a staff research product, revised without notice; its page shows no licence terms. The files are
downloaded, never committed.

**Returns.** At each close, buy a par bond of exactly 2, 5, 10 or 30 years on the fitted curve; at the next close value the same bond, now a little shorter, on the new
curve. The price change then contains yield moves, carry and roll-down. Subtract funds rate x calendar days / 360. Everything is stated per basis point of
rate risk (DV01, from the closed-form modified duration of a par bond).

*Check:* the same returns from H.15 yields with a closed-form annuity price. Expected: daily correlation above 0.95 and a mean gap below 0.5% a year.

*Approximation:* futures (ZT, ZF, ZN, ZB) follow their cheapest bond to deliver, which is shorter than 5, 10 and 30 years, contain a delivery option, and carry their own
implied financing rate. Here they are stand-ins for rate risk at four points of the curve, not a replay of futures prices.

**Timing.** The curve of day t counts as published on t+1. A decision on Wednesday's curve trades at the close of t+2 and first earns on t+3.

**Size.** The rule gives a direction in DV01 per tenor and a conviction from 0 to 1. The size aims at 10% volatility a year, from the last 60 known days of that same direction. The DV01s,
added without sign, never exceed 0.30% of capital per basis point (like 3 times capital in a 10-year duration). Positions stay fixed in DV01 between weekly decisions.

**Costs.** Per contract and side: half a tick plus 2 USD of fees. The DV01 per contract is set low, which means more contracts and higher costs. Every change pays,
and on the first trading day of March, June, September and December the whole position pays two sides for the roll.

| Contract | Half a tick, USD | Fees, USD | DV01 per contract, USD | Cost, bp of yield a side |
|---|---:|---:|---:|---:|
| ZT (2 years) | 7.81 (the tick before 2019) | 2 | 35 | 0.280 |
| ZF (5 years) | 3.91 | 2 | 40 | 0.148 |
| ZN (10 years) | 7.81 | 2 | 55 | 0.178 |
| ZB (30 years) | 15.63 | 2 | 100 | 0.176 |

**Candidates: eight, no others.** Returns and carry are in bp per unit of DV01. Lookbacks are trading days.

| Rule | Direction | Why it could work |
|---|---|---|
| trend 252d | each tenor: sign of its summed excess return over 252 days, a quarter each | policy moves in long cycles, and investors adjust slowly |
| trend 63d | the same over 63 days | the same, faster |
| carry | each tenor: sign of its carry plus roll over three months on an unchanged curve, less financing; a quarter each | the term premium varies, and the curve shows part of it |
| curve carry 2s10s | +1 DV01 in the tenor with more carry and roll per DV01, -1 in the other | leverage-averse investors overpay for long duration |
| curve carry 5s30s | the same with 5 and 30 years | the same |
| butterfly 2-5-10 | body yield less the mean of the wings, as a z-score over 252 days. Body +1 and wings -1/2 each if positive, the reverse if negative; conviction min(1, abs(z)/2) | hedging flows push the middle out of line for a while |
| butterfly 5-10-30 | the same with 5, 10 and 30 years | the same |
| trend and carry | mean of the directions of trend 252d and carry | two weakly related reasons |

**Choice.** The highest Sharpe ratio after costs in **training, 1987 to 2009**. Reported with it: each candidate's 95% interval, an interval widened for eight
tries (Bonferroni), and the best Sharpe ratio expected from eight worthless rules.

**Test.** The chosen rule runs once on **2010 to 24 December 2026**. Verdict from the mean yearly net excess return and its 95% interval (Newey-West, 20 days):
wholly above zero, supported; wholly below, refuted; otherwise not settled. Nothing is changed afterwards.

**Shown next to it, without a verdict.** The other seven rules; always long (a quarter of the DV01 in each tenor, same sizing); a permanent 2s10s
steepener. For the chosen rule also: its daily difference from always long with an interval; the halves before and after 4 August 2020, when the bull market in
bonds ended and the bear market began; costs doubled; and 0.10% a year worse financing on all notional held, long or short.

**Limits known in advance.** Seventeen years give a Sharpe ratio a standard error of about 0.24, so a true ratio of 0.3 would most likely come out as "not settled".
The four tenors move together, so this is close to one bet. The dates of the bull and bear markets are known to whoever writes this, and the published
literature on trend and carry includes part of the test period. The fitted curve smooths away the pricing errors of single bonds.

## Results

**Data check.** Both conditions hold: the two sets of returns agree on ups and downs, and over the years.

| Tenor | Correlation | Mean gap a year | Days |
|---|---:|---:|---:|
| 2 years | 0.962 | -0.09% | 10,255 |
| 5 years | 0.985 | +0.01% | 10,255 |
| 10 years | 0.980 | +0.27% | 10,255 |
| 30 years | 0.961 | +0.09% | 8,573 |

**Training, 1987 to 2009** (5,734 days, after costs). The 63-day trend scored best, but weakly.

| Candidate | Return a year | 95% interval | Interval for 8 tries | Sharpe |
|---|---:|---:|---:|---:|
| trend 252d | 2.87% | -1.83% to 7.56% | -3.69% to 9.42% | 0.28 |
| **trend 63d** | **3.80%** | -0.62% to 8.22% | -2.36% to 9.97% | **0.37** |
| carry | 1.26% | -3.48% to 5.99% | -5.34% to 7.86% | 0.12 |
| curve carry 2s10s | -1.46% | -4.81% to 1.90% | -6.14% to 3.23% | -0.19 |
| curve carry 5s30s | -1.19% | -4.49% to 2.10% | -5.79% to 3.40% | -0.16 |
| butterfly 2-5-10 | -0.44% | -1.08% to 0.20% | -1.33% to 0.45% | -0.25 |
| butterfly 5-10-30 | 0.16% | -0.91% to 1.22% | -1.33% to 1.64% | 0.07 |
| trend and carry | 3.09% | -1.00% to 7.19% | -2.61% to 8.80% | 0.34 |
| always long (comparison) | 5.46% | 0.72% to 10.20% | | 0.52 |

The best of eight independent worthless rules would be expected to show 0.30, so 0.37 is little evidence. No rule beat simply being long.

**Test, 2010 to 24 December 2026** (4,247 days, after costs), **run once: not settled.**

| Rule | Return a year | 95% interval | Sharpe | Worst fall |
|---|---:|---:|---:|---:|
| **trend 63d** | **3.14%** | **-1.54% to 7.82%** | **0.31** | 34.9% |
| costs doubled | 2.20% | -2.51% to 6.91% | 0.22 | 37.0% |
| financing 0.10% worse | 2.74% | -1.94% to 7.42% | 0.27 | 35.6% |

It pays 0.94% a year in costs, is net long on 54% of days and net short on 41%.

Comparisons, without a verdict:

| Rule | Return a year | 95% interval | Sharpe | Worst fall |
|---|---:|---:|---:|---:|
| always long | 1.62% | -3.33% to 6.57% | 0.15 | 46.0% |
| always 2s10s steepener | -2.99% | -6.68% to 0.70% | -0.36 | 45.7% |
| trend 252d | 2.77% | -2.08% to 7.63% | 0.27 | 30.5% |
| carry | 0.92% | -3.75% to 5.58% | 0.09 | 44.7% |
| curve carry 2s10s | -3.82% | -7.53% to -0.11% | -0.46 | 56.5% |
| curve carry 5s30s | -1.27% | -4.68% to 2.14% | -0.17 | 40.9% |
| butterfly 2-5-10 | -0.57% | -1.35% to 0.22% | -0.29 | 11.0% |
| butterfly 5-10-30 | -0.69% | -1.50% to 0.12% | -0.44 | 14.1% |
| trend and carry | 2.58% | -1.78% to 6.93% | 0.28 | 33.4% |

| Bond market | trend 63d | always long |
|---|---:|---:|
| Bull, to 4 August 2020 | 5.67% (-0.32% to 11.65%) | 7.80% (1.52% to 14.08%) |
| Bear, since then | -1.05% (-8.47% to 6.36%) | -8.64% (-16.20% to -1.08%) |

- **The edge is not proven.** The Sharpe ratio of 0.31 is close to the 0.37 of training, which is mildly encouraging. If 0.31 were the truth, it would take about 40 years of
  results for the interval to clear zero even half of the time.
- **It is not disguised long bonds, but it does not demonstrably beat them.** The correlation with always long is 0.07. The difference is 1.52% a year, with an interval
  from -4.92% to 7.97%.
- **It did not profit from the bear market.** It lost less than always long, and its worst fall of 34.9% is large for a 10% volatility target.
- **Curve carry and butterflies have no support here.** All four lost money after costs in the test years.
- **Do not trade it on this evidence.** 2010 to 2026 is now spent for these rules. The next honest steps are to follow the frozen rule forward on paper, or to test the same
  63-day rule unchanged on other countries' bonds.

**Limits.** These are fitted yields, not futures prices: a trade would also face the bond behind the contract, the delivery option and the implied financing rate. The
fitted curve leaves out the newest bonds, so its returns differ from the quoted ten-year in stressed times: for 2009 it gives about -6% for a ten-year bond held at constant maturity.
The file is posted weekly and gets revised, so live signals would need another source of daily yields. Costs before 1990 were probably higher than assumed.
