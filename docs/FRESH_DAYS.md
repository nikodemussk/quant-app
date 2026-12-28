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
