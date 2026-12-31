# Fresh-day test on real Nasdaq data

> **Withdrawn on 30 December 2026.** The dollar results below came from a simulator that gave fills a plain order of ours could not have had. Corrected, the desk loses
> money on every recorded day: [FILL_ERROR.md](FILL_ERROR.md). Kept as a record.

## Plan, written before any of these days was opened

**Question.** Does the frozen round 7 desk (now `tools/round7_config.json`: 45 names, 50 µs, 60 s impact) make money on real days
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

## Secondary test, December 2025: refuted

43 names (TWTR and ZNGA no longer listed).

| Day | Net | Trading only, no fees or rebates | Net without any rebate | Names losing, of 43 |
|---|---:|---:|---:|---:|
| 8 Dec 2025 | -$20,120.33 | -$15,399 | -$28,940 | 21 |
| 9 Dec 2025 | -$11,732.75 | -$9,450 | -$19,242 | 23 |
| 10 Dec 2025 | -$33,421.10 | -$25,178 | -$46,184 | 22 |
| 11 Dec 2025 | -$27,327.38 | -$19,741 | -$38,665 | 20 |
| 12 Dec 2025 | -$46,714.38 | -$33,783 | -$60,748 | 19 |
| 16 Dec 2025 | -$35,052.49 | -$27,570 | -$46,275 | 21 |
| 17 Dec 2025 | -$34,804.98 | -$23,505 | -$47,510 | 20 |
| 18 Dec 2025 | -$33,146.22 | -$17,023 | -$45,761 | 23 |
| **Mean** | **-$30,289.95** | **-$21,456** | **-$41,666** | |
| **95% t interval** | **-$39,157 to -$21,423** | -$27,861 to -$15,051 | -$52,290 to -$31,041 | |

- **Verdict by the rule above: refuted.** The whole interval is below zero and all eight days lose. The 2019 edge does not carry over.
- **Fees are not the cause.** The desk loses before any fee: prices move against its fills by 1.4 to 1.55 times the spread it earns.
- **The largest single loss is QQQ**, -$16,302 a day on average, 54% of the total. Without it the mean is still -$13,988 a day
  (-$18,443 to -$9,533). This split was made after seeing the results.
- About half the names (21 of 43) made money on average. Keeping only those now would be choosing after the fact; such a list would
  need new unseen days.
- No kill switch fired, although the losses are several times the predicted profit.
- Limits: the eight days fall within two weeks of one month, so they describe that market, not every recent one. Order size and
  position limits are fixed in shares, so higher share prices mean more money at risk than in 2019. In QQQ on 12 Dec the simulated
  desk traded about 9% of the market volume in the data, where the simulated fills are least trustworthy.

## Conclusion

Do not trade this configuration. A next version has to be designed on days already used, frozen, and tested on the unopened 2026 files.
That version is round 8; its test is in [ROUND8.md](ROUND8.md).

## One more unseen day, 30 May 2019: plan, written before it was opened

Nasdaq's server has this day in the folder of another exchange (PSX), which is why it was missed. Nobody has used it.

- **Runs once** through `tools/fresh_day.py`, with the frozen round 8 desk. The result is reported whatever it is.
- **Prediction:** the 2019 to January 2020 mean, $2,118 a day. The eight days behind it ranged widely, so one day cannot confirm or refute the desk.
  Only a loss larger than any of the 21 days would count as a warning.
- **A challenger** from the same week's search runs on it too, but only if the search has fixed one before this day is opened.

**Changed on 30 December 2026, still before the day was opened.** The simulator turned out to give fills a plain order of ours could not have had
([FILL_ERROR.md](FILL_ERROR.md)). The day is scored with the corrected one, same desk. New prediction: **-$2,037**, the corrected mean of the
eight days of 2019 and January 2020 (-$1,076 to -$3,151). There is no challenger: all twelve lose money too.

**Result: -$1,601.38** on 45 names, one run. Close to the prediction and the 22nd losing day of 22. The simulator used before would have reported
+$3,129.01 for the same day. The total that `fresh_day.py` prints over all fresh days mixes both simulators and means nothing.
