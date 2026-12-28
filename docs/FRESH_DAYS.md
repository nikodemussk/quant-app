# Fresh-day test on real Nasdaq data

## Plan, written before any of these days was opened

**Question.** Does the frozen round 7 desk (`tools/frozen_config.json`: 45 names, 50 µs, 60 s impact) make money on real days
that nobody used to build it? It was chosen on 30 Jan, 30 Jul and 30 Dec 2019 and predicts $3,777 a day.

**Control.** First rerun those three used days. They must reproduce the published round 7 results and the recorded journal
hashes; otherwise the data or the pipeline is wrong and nothing else is run.

**Primary test: every other full day from 2019 to 2021 on Nasdaq's public server, seven days.** 27 Mar, 30 Aug, 18 Oct,
30 Oct 2019; 30 Jan 2020; 13 Jul, 13 Aug 2021.

**Secondary test: a different market, December 2025, all eight full days offered.** 8, 9, 10, 11, 12, 16, 17, 18 Dec. TWTR and ZNGA no
longer exist, so up to two names may be missing. Prices, share counts and competition have changed since 2019; a failure here
says the 2019 edge does not carry over, whatever the primary test shows.

**Not used.** 28 Nov 2025 closes early, which the frozen schedule does not handle. The 2026 files stay unopened, as a
reserve for the next version.

**Rules.**
- Each day runs once, through `tools/fresh_day.py`, and every result is reported. No setting changes in between.
- The verdict is the mean daily net PnL and its 95% t interval, per group. Above zero throughout: the edge is supported.
  Below zero throughout: it is refuted. Otherwise: not settled.
- Also reported, without a verdict: days below zero, the mean against the prediction, and the result without any rebate.
- Fees are the frozen ones (2026 regulatory rates and default rebates), not those of each date.
- The fills are still simulated: queue position and market impact are modelled. A good result would not prove live profit.

## Control: passed

All 12 recorded journals (4 symbols, 3 days) replay to the same hash. The 45-name desk makes $2,281.96, $4,266.27 and $4,769.95:
$11,318.18 in total, against $11,331 published (0.1% less).

## Primary test: not settled

| Day | Net | Net without any rebate | Names losing, of 45 |
|---|---:|---:|---:|
| 27 Mar 2019 | $4,548.87 | $1,158 | 9 |
| 30 Aug 2019 | $2,662.66 | $148 | 10 |
| 18 Oct 2019 | $2,377.44 | -$581 | 7 |
| 30 Oct 2019 | $848.77 | -$3,337 | 10 |
| 30 Jan 2020 | $584.17 | -$3,907 | 15 |
| 13 Jul 2021 | -$596.71 | -$6,356 | 12 |
| 13 Aug 2021 | -$2,183.37 | -$7,885 | 15 |
| **Mean** | **$1,177.40** | **-$2,966** | |
| **95% t interval** | **-$888 to $3,242** | -$6,104 to $173 | |

- **Verdict by the rule above: not settled.** The interval includes zero. Two of the seven days lose money.
- **The prediction was too high.** $3,777 a day lies above the whole interval; the mean is 31% of it.
- **The rebate carries the result.** Without it five of seven days lose. The strategy still quotes as if it were paid.
- **Seen afterwards, so not evidence:** each day is worse than the one before it, in date order. This suggests an edge that faded after
  2019, but the plan did not ask that question. The t interval also assumes the days are independent draws from one market, which
  such a trend would contradict.
- No kill switch fired.
