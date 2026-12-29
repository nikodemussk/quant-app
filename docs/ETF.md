# ETF research: lagging quotes, lead-lag, baskets

## Plan, written and committed before any profit was computed

**Status of the evidence.** All 21 recorded days were already used to build or test the market maker, though never for these questions.
So every result here is **exploratory**. Nothing below is a fresh test, and none of it may be quoted as one. Simulation only.

**The data is Nasdaq's own book, not the national market.** The files say where each fund is listed: QQQ and SQQQ on Nasdaq, all the others
on NYSE Arca. For the Arca funds this means:
- Nasdaq carries under a tenth of the volume in NYSE and Arca-listed securities (Tape B: 7% to 8%, [Nasdaq](https://nasdaqtrader.com/Trader.aspx?id=MarketShare)).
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

**B2, adverse selection.** Every visible Nasdaq execution at the follower's touch stands for a market maker's fill, weighted by shares. Its worth is the 10-second
markout against the mid plus the desk's rebate ($0.0018 Tape B, $0.0013 Tape C). A quote counts as *would have been pulled* if 200 us before the execution
the gap pointed against it by at least k ticks. Grid: w 0.1, 1 s; k 0.5, 1. Choice on the early days: the lowest mean daily worth of pulled fills. Rule on the later
days: interval of that daily worth wholly below zero, the signal marks losing fills; wholly above, it would throw away good ones; else not settled.
This cannot see what pulling costs: the lost queue position. Round 6 found that this cost was larger than the gain. The engine is not changed.

### C. Creation and redemption

No test: see the reasons at the end of this page.
