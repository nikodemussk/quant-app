# Round 8: choose names live, size in money, stop early

> **Withdrawn on 30 December 2026.** The dollar results below came from a simulator that gave fills a plain order of ours could not have had. Corrected, the desk loses
> money on every recorded day: [FILL_ERROR.md](FILL_ERROR.md). Kept as a record.

## Plan, written before any run of the new settings on real days

**Why.** On 15 unseen days round 7 was not settled (2019 to 2021) and lost every day of December 2025
([FRESH_DAYS.md](FRESH_DAYS.md)). A fixed list cannot notice that a name has stopped being a cheap one-tick name.

**What changes.** Same 45 names, 50 µs, 60 s impact, same quoting. New, all off by default in the engine:
- **Live selection** (`--select 1`): quote only while the average spread is near one tick and the queue is long enough.
- **Price limit** (`--select-max-price`): sale fees and price moves grow with the share price; a one-cent spread does not.
- **Size in money** (`--max-pos-usd 50000`): the position limit is $50,000, never more than 2,000 shares.
- **Daily stop per name** (`--stop-loss-usd 250`): stops adding for the day and works the position down.

**Data.** All 18 days are already spent, so nothing here is out of sample in the strict sense. The 2026 files stay unopened.

**Grid, eight settings.** Price limit none, $100, $60, $40; pause on the name's own losing fills on or off. Spread limits (1.3 in, 1.6 out),
depth limits, $50,000 and $250 are fixed in advance and not tuned.

**Choice.** Highest mean daily net over the three eras, each era weighing the same: 2019 to Jan 2020 (8 days), 2021 (2), Dec 2025 (8).

**Estimate of what the choice is worth.** Leave one era out: choose on the other two, score on the one left out. That number, not
the best in-sample one, is the prediction to be tested on 2026.

**Go or no go.** If the left-out December 2025 score is not above zero, the version is not worth a fresh test.

## Results on the 18 spent days

Mean net per day:

| Setting | 2019 to Jan 2020 | 2021 | Dec 2025 | Eras equal |
|---|---:|---:|---:|---:|
| Round 7 | $2,793 | -$1,390 | -$30,290 | -$9,629 |
| no price limit, fill rule | $1,631 | $2,688 | $1,140 | $1,819 |
| no price limit, no fill rule | $1,233 | $1,975 | $803 | $1,337 |
| **under $100, fill rule** | **$2,118** | **$3,390** | **$1,341** | **$2,283** |
| under $100, no fill rule | $1,855 | $3,115 | $1,273 | $2,081 |
| under $60, fill rule | $1,918 | $3,323 | $1,171 | $2,138 |
| under $60, no fill rule | $1,804 | $3,321 | $1,129 | $2,085 |
| under $40, fill rule | $1,129 | $1,219 | $614 | $988 |
| under $40, no fill rule | $1,094 | $1,216 | $641 | $984 |

- **Choice:** under $100 with the fill rule. Leaving out any one era, the other two choose the same setting.
- **Go:** the left-out December 2025 score is $1,341 a day (95% t interval $936 to $1,745, eight days). All 18 days are positive.
- **Do not read these intervals as proof.** The idea itself came from looking at these days.
- **Rebates still matter.** Without any, the mean is -$504 (2019 to 2020), $1,297 (2021) and -$354 (Dec 2025) a day. (Corrected on 29 Dec 2026:
  the first version said $403, $2,070 and $255, which left out the SEC and FINRA sale fees.)
- **Speed matters.** On six of the days (every third): 200 µs keeps every day positive, at 26% to 71% of the 50 µs result; at 1 ms four of six lose. A five
  times longer impact half-life changes little.

## Fresh test on 2026, planned before any of the files was downloaded

- **Frozen:** `tools/frozen_config.json`, "round 8 desk". Prediction: $1,341 a day.
- **Days:** every 2026 file on Nasdaq's server on 29 Dec 2026: 15 May, 18 May, 12 June. Up to two names may be missing (TWTR, ZNGA).
- **Rules as before:** each day runs once through `tools/fresh_day.py`; every result is reported; nothing changes in between.
- **Verdict:** mean daily net and its 95% t interval. Wholly above zero: supported. Wholly below: refuted. Otherwise: not settled.
- **Expect little certainty.** With three days the interval is 2.5 standard deviations either way.

## Result of the fresh test (29 Dec 2026)

| Day | Net | Without rebate | Names that traded |
|---|---:|---:|---:|
| 15 May 2026 | $1,509.22 | -$90.92 | 23 |
| 18 May 2026 | $2,047.33 | $88.84 | 24 |
| 12 Jun 2026 | $2,530.04 | $651.73 | 23 |
| **Mean** | **$2,028.86** | **$216.55** | |
| **95% t interval** | **$760 to $3,297** | -$746 to $1,179 | |

- **Verdict by the rule above: supported.** The whole interval is above zero, and the prediction ($1,341) lies inside it.
- **It is thin evidence.** Three days, two of them consecutive trading days. `tools/uncertainty.py` calls no interval trustworthy below
  10 days, and three winning days out of three happen one time in eight by luck alone.
- **The profit is the rebate.** Without it the result is not settled. A real fee tier decides whether there is a business here.
- No kill switch fired. The worst name on any day lost $159 (JD, 15 May). TWTR and ZNGA were missing, as planned.
- The days are now spent: no further choice may be tested on them.

**Speed, checked after seeing the results** (same settings, net per day):

| Decision to market | 15 May | 18 May | 12 Jun | Mean |
|---|---:|---:|---:|---:|
| 50 µs (tested) | $1,509 | $2,047 | $2,530 | $2,029 |
| 200 µs | $750 | $1,066 | $2,165 | $1,327 |
| 1 ms | $19 | -$441 | $1,032 | $203 |

**Next.** Paper trading with a live feed and a real fee schedule, same frozen settings, for at least 10 more unseen days. All fills here are
simulated. Do not trade real money on this result.
