# ETF research: lagging quotes, lead-lag, baskets

**Short answer: no trade here.** Related funds do lag each other, measurably. Even at 50 us the lag is worth only about an eighth of what it costs to take it. The same signal does mark resting quotes about to lose in three of seven funds; that is a lead for the market maker, not a result.

## Plan, written and committed before any profit was computed

**Status of the evidence.** All 21 recorded days were already used to build or test the market maker, though never for these questions.
So every result here is **exploratory**. Nothing below is a fresh test, and none of it may be quoted as one. Simulation only.

**The data is Nasdaq's own book, not the national market.** The files say where each fund is listed: QQQ and SQQQ on Nasdaq, all the others
on NYSE Arca. For the Arca funds this means:
- Nasdaq carries under a tenth of the volume in Arca-listed securities (Tape B: 7% to 8%, all symbols, two undated or late-2024 readings, [Nasdaq](https://nasdaqtrader.com/Trader.aspx?id=MarketShare)).
- The best national price is often on another exchange. Nasdaq's spread is as wide as the national one or wider, and its mid can move only
  because one Nasdaq order was cancelled. A "lag" can be a Nasdaq quote that is no longer the national best.
- Buying at Nasdaq's quote is a possible trade at a real, firm price. But an exit elsewhere could be cheaper, and the signal could be better
  with all exchanges. So results for Arca funds describe trading **with Nasdaq's feed on Nasdaq only**.

### Pairs (leader, then follower)

| Pair | Why the follower should follow | Beta |
|---|---|---|
| QQQ, SQQQ | SQQQ targets -3 times the Nasdaq-100's daily return, reset daily | -3, fixed |
| QQQ, XLK | large technology shares are in both | estimated |
| QQQ, IWM | both are US equity; large caps trade more | estimated |
| EEM, FXI | China is a large part of EEM | estimated |
| EEM, EWZ | Brazil is part of EEM | estimated |
| EEM, EFA | shared dollar and world-equity risk | estimated |
| GLD, GDX | gold miners earn the gold price | estimated |

- *Estimated*: least squares through zero on the same day's 30-second mid returns since 09:35, refreshed every 30 seconds, using only the past. No trading
  while it is not above zero.
- -3 is exact only at the reset. After a day's move of R it is -3(1+R)/(1-3R): about 4% off for each 1% move. The files hold no previous close, and
  the days are not consecutive, so this is left uncorrected.

### A. Take the lagging quote

At time t, with mids and a window w:

    expected = beta x leader's return over w        done = follower's return over w        gap = expected - done

**Enter** when all hold (10:00 to 15:50, at most one position per pair):
- the leader moved and the follower lags: the follower has done no more than half of what is expected, in that direction;
- the gap in dollars per follower share is at least m times the cost of the round trip per share: the current spread, two taker fees and the
  sale fee, for each leg traded.

**Trade.** Send an order that is filled at once or cancelled, for the follower, at the touch seen at t, for at most $50,000. It arrives one latency later and
gets at most the shares then displayed, and only if the price is still as good. With the *pair* form, the opposite position in the leader
(beta-weighted dollars) is ordered when the fill is known, so it arrives another latency later. After a holding time H both legs are closed.

**Fills.**
- Always against the touch as it stands after the latency, never more than is displayed. What is left is tried again every second.
- Shares we took stay taken: they are subtracted from the display until that price level shrinks or empties in the record.
- Forced close at 15:59:59 at the touch whatever its size; such shares are counted.
- Our orders do not change what others do. That flatters the result.

**Costs, both legs:** $0.0030 a share for every order (all of them take), and on sales $20.60 per million dollars plus $0.000195 a share, the values
of `tools/fresh_day.py`. No borrowing cost, no capital cost. The rates are applied to every date alike.

**Grid: 24 settings.** w 0.1, 1, 10 s; m 1, 2; H 10, 60 s; follower only, or pair.
**Latency: 50, 200, 1,000 us and 50 ms** (an ordinary customer). These are four questions, not four candidates.

**Choice.** For each pair and latency: the setting with the highest mean daily net on the 8 days of 2019 to 30 Jan 2020. It needs at least 40 round trips
on at least 4 of these days, or it cannot be chosen (otherwise never trading would beat every losing rule). The best setting is tested even
if it lost money.

**Test, once, on all 13 later days:** 13 Jul and 13 Aug 2021; 8, 9, 10, 11, 12, 16, 17, 18 Dec 2025; 15 May, 18 May, 12 Jun 2026.
Mean daily net and its 95% t interval over days: wholly above zero, *supported in this exploratory test*; wholly below, *refuted*; else *not settled*.

- **Headline: the seven pairs together at 50 us**, the case most favourable to the idea. The other three totals and the 28 single results are
  secondary.
- **Count of variants:** 24 x 7 x 4 = 672 scored on the early days, 28 tested later. With 28 tests and no effect anywhere, about 0.7 would look
  "supported" by luck. A single cell also has to clear a Bonferroni interval (99.82%) before it is called more than a lead.

**Details settled while writing the code, still before any run:** a decision is taken when a touch price of either fund changes; beta needs 20 returns; the hedge
is retried until the closing order goes out; the total counts a pair without a qualifying setting as zero.

### B. The leader's move as information

**B1, prediction.** Every 10 ms from 10:00 to 15:50, for horizons h of 10 ms, 100 ms, 1 s and 10 s: predict the follower's mid return over the next h from the
leader's return over the last h and the follower's own. Coefficients come from the early days only. Score on each later day: the share of squared
error removed, compared with the same forecast without the leader. Same verdict rule, 28 cells. The reverse direction (follower predicts leader) is
reported as a comparison.

*(30 December 2026: 1% to 6% of these executions traded at a better price than the touch, see [FILL_ERROR.md](FILL_ERROR.md). The code now leaves them out; the numbers below were not rerun.)*
**B2, adverse selection.** Every visible Nasdaq execution at the follower's touch stands for a market maker's fill, weighted by shares. Its worth is the 10-second
markout against the mid plus the desk's rebate ($0.0018 Tape B, $0.0013 Tape C). A quote counts as *would have been pulled* if 200 us before the execution
the gap pointed against it by at least k ticks. Grid: w 0.1, 1 s; k 0.5, 1. Choice on the early days: the lowest mean daily worth of pulled fills. Rule on the later
days: interval of that daily worth wholly below zero, the signal marks losing fills; wholly above, it would throw away good ones; else not settled.
This cannot see what pulling costs: the lost queue position. Round 6 found that this cost was larger than the gain. The engine is not changed.

### C. Creation and redemption

No test: see the reasons at the end of this page.

## Results (29 Dec 2026)

`python3 -m etf run`, then `python3 -m etf report`: 21 days, 2 minutes. The report prints every table in full. The plan and the code were committed before
the first run; nothing was tuned or rerun with other settings afterwards.

### A. Lagging quotes: refuted

Seven pairs together, net USD a day on at most $50,000 a trade in each pair:

| Latency | Early days | Later days | 95% interval | Verdict |
|---|---:|---:|---:|---|
| **50 us (headline)** | -$820 | **-$2,062** | **-$2,642 to -$1,481** | **refuted** |
| 200 us | -$818 | -$2,180 | -$2,808 to -$1,551 | refuted |
| 1 ms | -$837 | -$2,198 | -$2,819 to -$1,576 | refuted |
| 50 ms | -$749 | -$1,871 | -$2,455 to -$1,288 | refuted |

All 13 later days lose, at every latency. At 50 us, by pair:

| Pair | Setting chosen (w, m, H, form) | Early | Later | 95% interval | Verdict | Trades a day | Move caught | Spread | Fees |
|---|---|---:|---:|---:|---|---:|---:|---:|---:|
| QQQ, SQQQ | none traded enough | | | | not tested | | | | |
| QQQ, XLK | 1 s, 1x, 60 s, single | -$23 | -$73 | -$162 to $15 | not settled | 65 | $42 | -$66 | -$49 |
| QQQ, IWM | 1 s, 2x, 60 s, single | -$26 | -$255 | -$422 to -$88 | refuted | 66 | -$13 | -$121 | -$121 |
| EEM, FXI | 10 s, 1x, 10 s, single | -$245 | -$92 | -$139 to -$45 | refuted | 5 | $12 | -$62 | -$43 |
| EEM, EWZ | 10 s, 1x, 60 s, pair | -$217 | -$276 | -$471 to -$81 | refuted | 9 | $22 | -$176 | -$122 |
| EEM, EFA | 10 s, 1x, 60 s, single | -$169 | -$397 | -$634 to -$159 | refuted | 53 | $3 | -$221 | -$179 |
| GLD, GDX | 0.1 s, 1x, 10 s, single | -$140 | -$969 | -$1,383 to -$555 | refuted | 327 | $212 | -$744 | -$436 |

- **Why it fails.** The trades catch $278 a day at the mid and pay $1,390 in spread and $950 in fees. Being faster catches more ($278 at 50 us, $145 at
  50 ms), nowhere near enough.
- **Of the 24 single results tested, 23 are refuted, 1 is not settled, none is supported.** With the Bonferroni interval, 8 stay refuted.
- **Every chosen setting already lost on the early days.** A real decision would have stopped there.
- **QQQ against SQQQ is the tightest pair and hardly ever trades:** no setting reached 40 trades in the 8 early days. SQQQ's one-cent spread is 3 to
  5 basis points, so SQQQ's quote rarely lags by its cost.
- **Seen afterwards, so not evidence:** buying or selling SQQQ *without* the hedge made money on the later days in many settings (at best $216 a day), after losing
  on the early ones. One of the 672 variants has a later-day interval above zero ($14 to $382 a day, SQQQ, 125 trades). Among 672 tries that is less than
  luck would give, and the hedged version of it lost: this is direction, not relative value. It would need unseen days.

### B1. Prediction: the leader does inform, weakly

Share of squared error removed on the later days by adding the leader's move, with 95% intervals:

| Pair | 10 ms | 100 ms | 1 s | 10 s |
|---|---:|---:|---:|---:|
| QQQ, SQQQ | **0.84%** (0.57 to 1.11) | **1.15%** (0.77 to 1.52) | **1.31%** (0.18 to 2.43) | 0.84% (-0.69 to 2.38) |
| QQQ, XLK | **0.83%** (0.70 to 0.97) | **1.26%** (1.07 to 1.45) | **1.93%** (1.52 to 2.33) | -0.18% (-0.45 to 0.09) |
| QQQ, IWM | **0.71%** (0.47 to 0.96) | **0.53%** (0.33 to 0.73) | -0.07% (-0.26 to 0.12) | -0.05% (-0.13 to 0.03) |
| EEM, FXI | -0.09% (-0.17 to -0.01) | **0.11%** (0.03 to 0.19) | **0.57%** (0.30 to 0.85) | **1.94%** (1.24 to 2.64) |
| EEM, EWZ | 0.01% (-0.01 to 0.03) | **0.17%** (0.03 to 0.31) | **0.43%** (0.21 to 0.65) | **0.32%** (0.17 to 0.47) |
| EEM, EFA | **0.05%** (0.02 to 0.08) | **0.15%** (0.06 to 0.24) | **0.38%** (0.24 to 0.53) | **0.33%** (0.03 to 0.62) |
| GLD, GDX | **0.16%** (0.12 to 0.20) | **0.15%** (0.10 to 0.20) | -0.32% (-0.74 to 0.09) | -0.41% (-0.94 to 0.12) |

- **Bold = supported: 20 of 28** (1 refuted, 7 not settled); 14 also clear the Bonferroni interval. By luck alone, fewer than one would be expected.
- **"Leader" is too strong a word.** Read backwards, the follower also predicts the leader in 16 of 28 cells (2 refuted). Information flows both ways.
- **The forecasts are tiny.** At 1 s a typical one is 0.03 to 0.23 basis points; the followers' spreads are 0.5 to 3.4. That agrees with part A.
- **Part of the effect is the one-cent grid.** Most followers are quoted one cent wide, so their mid cannot follow a small move until it adds up to half a cent.

### B2. Resting quotes the signal speaks against

All visible Nasdaq volume at the follower's touch, not the desk's own; markout after 10 s plus rebate.

| Pair | Pull when | Later: worth a day of pulled fills | 95% interval | Reading | Share of volume | Pulled, cents a share | Kept, cents a share |
|---|---|---:|---:|---|---:|---:|---:|
| QQQ, SQQQ | 1 s, half a tick | -$7,054 | -$11,758 to -$2,350 | marks losing fills | 43% | -0.29 | -0.05 |
| QQQ, IWM | 1 s, half a tick | -$4,490 | -$7,665 to -$1,316 | marks losing fills | 39% | -0.19 | -0.05 |
| GLD, GDX | 1 s, half a tick | -$898 | -$1,603 to -$192 | marks losing fills | 34% | -0.15 | -0.10 |
| QQQ, XLK | 1 s, half a tick | -$887 | -$2,616 to $843 | not settled | 42% | -0.13 | 0.30 |
| EEM, FXI | 1 s, half a tick | -$139 | -$453 to $175 | not settled | 17% | -0.06 | -0.10 |
| EEM, EFA | 1 s, half a tick | -$129 | -$1,418 to $1,160 | not settled | 18% | -0.04 | -0.15 |
| EEM, EWZ | 0.1 s, half a tick | $478 | -$54 to $1,009 | not settled | 8% | 0.19 | -0.12 |

- **In SQQQ and IWM the average touch fill loses money, and the signal finds the worse ones.** In GDX it does too, but the difference is small. In FXI, EFA and EWZ the fills
  it picks are no worse than the rest.
- **The cost is not measured.** The signal fires on 34% to 43% of the volume in the three funds where it works. Pulling that often gives up the queue
  position that round 6 found to be the whole profit; 42 lead-lag variants made the desk worse there.
- **Proposal, not done:** test it as a rule *not to join* (no new quote while the gap is against it) rather than *to cancel*, in SQQQ and IWM only, planned in advance and judged on
  the desk's net in the full simulator. The latency of 200 us assumed here is slower than the desk's 50 us.

### C. Why creation and redemption arbitrage is unavailable here

When a fund trades above the value of its shares, a firm can buy the shares, exchange them for new fund shares and sell those. Three things rule it out here:

- **Only authorised participants may.** The rule defines them as members of a registered clearing agency with a written agreement with the fund
  ([17 CFR 270.6c-11](https://www.law.cornell.edu/cfr/text/17/270.6c-11), [SEC guide](https://www.sec.gov/investment/exchange-traded-funds-small-entity-compliance-guide)).
  They profit from the gap because they can trade with the fund at net asset value as well as on the market
  ([SEC investor bulletin](https://www.investor.gov/additional-resources/news-alerts/alerts-bulletins/investor-bulletin-exchange-traded-funds-etfs)). Everyone else can
  only trade the fund on an exchange.
- **The size.** Funds are created in large blocks: 50,000 shares for QQQ in [its 2023 filing](https://www.sec.gov/Archives/edgar/data/1067839/000119312523017732/d365144d485bpos.htm), about
  $30 million at the prices of the later days, plus a fee per order.
- **No basket data.** It needs the day's list of shares, live prices of all of them and, for EEM, EFA, FXI and EWZ, prices from markets that are closed during US hours or trade in
  another currency. This repository has 45 US-listed names from one exchange. Without it the premium cannot even be measured.

What is left for others is what part A tested: fund against fund. The sources were read as search summaries; the sites themselves could not be opened from this machine.

## Limits

- One exchange of many, and not the main one for eight of the ten funds. With the national quotes the spreads paid would be the same or smaller, and the false signals probably fewer.
- 13 later days in five short periods, 8 of them within two weeks. The t interval treats them as independent days of one market.
- Quotes do not react to our orders, and nobody else takes the lagging quote first except as recorded. Both flatter the result, which still loses.
- Index futures lead these funds in practice. They are not in the data, so "no lag worth taking" holds for signals from Nasdaq's ETF books only.
