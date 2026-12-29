# Agency MBS: value, risk, hedge

Code: [`mbs/`](../mbs/README.md). It places no orders. **No trading strategy is tested or claimed here: that needs mortgage prices, and there are none in the
free data.** Numbers below are for the market of 28 December 2026 (2-, 5-, 10-year yields 4.85%, 4.87%, 5.04%; mortgage survey 7.21%).

## The model

1. **Cash flows.** Level-payment loans at the borrowers' rate; the investor gets the coupon, the rest is servicing and guarantee fee. UMBS have a stated
   delay of 55 days [1][2]. It is read here as payment on the 25th of the next month, 24 days after the month ends (*market convention, no source opened*).
2. **Prepayments.** CPR = season x (turnover x ramp + refinancing x S-curve of the incentive x ramp x burnout).
3. **Rates.** One-factor Hull-White in monthly steps (Ho-Lee without mean reversion), fitted exactly to a curve built from FRED's Treasury par yields.
   Monte Carlo with a fixed seed, mirrored paths, and discount factors rescaled so that each zero-coupon bond of the curve is repriced exactly.
4. **Mortgage rate.** Half the 5-year plus half the 10-year zero yield plus a constant spread that gives today's survey rate.
5. **Risk.** The curve is moved 25 bp at a fixed OAS, with the same random numbers. The price error is the simulation's only.

### Every assumption

Nothing was calibrated to prepayments or to mortgage prices.

| Number | Value | Where it comes from |
|---|---|---|
| Turnover, and its ramp | 6% CPR over 30 months | borrowed from the PSA convention [3]; as a forecast, **assumed** |
| Seasonality | 0.73 (March) to 1.23 (November) | published in a MathWorks example [4]; not checked against data |
| Refinancing at full incentive | 45% CPR | **assumed** |
| S-curve midpoint, width | 0.75%, 0.25% | **assumed**; a demonstration write-up puts the turn at 0.5 to 1.0 points [5] |
| Refinancing ramp, lag | 12 months, 1 month | **assumed** |
| Burnout floor | 30% | **assumed** |
| Volatility, mean reversion | 1.00% a year, 3% | **assumed**; the 10-year yield realised 0.82% over the last three years |
| OAS over Treasuries | 0.40% | **assumed** |
| Mortgage rate link | 5- and 10-year, one for one | **assumed**; the data below suggest less |
| Fees | 0.74% | 0.49% ongoing guarantee fee (65.2 less 16.1 bp upfront, FHFA 2024 [6]) + 0.25% servicing (**assumed**) |
| Cheapest notes behind the futures | 1.85, 4.30, 6.75 years, coupons near today's yields | **assumed**; look them up before use |

Left out: credit buyouts, differences between loans in a pool, volatility smile, a second rate factor, the future's delivery options and financing, mid-month
settlement, dollar rolls, and any change in OAS or in the mortgage spread.

## Model results (1,000 mirrored pairs)

New 30-year pools at the assumed OAS, per 100 of balance. +/- is the 95% simulation interval.

| Coupon | Price | Cost of the borrowers' option | Effective duration | Convexity |
|---|---:|---:|---:|---:|
| 5.5% | 97.37 +/-0.16 | 1.66 | 5.99 +/-0.09 | -61 |
| 6.0% | 100.22 +/-0.18 | 2.60 | 5.25 +/-0.09 | -125 |
| 6.5% | 102.65 +/-0.20 | 3.83 | 4.28 +/-0.05 | -174 |
| 7.0% | 104.55 +/-0.18 | 4.16 | 3.27 +/-0.05 | -164 |

The assumptions matter more than the simulation. For the 6.5% pool, the variants in `sensitivity` move the price between 101.9 and 103.5 and the duration
between 3.9 and 4.8 years. A pool at today's borrowing rate less fees (6.47%) comes out at 102.5; an OAS of 0.84% would make it worth par. So 0.40% may be
too tight, or lenders earn that margin. Only market prices can tell.

### Why the hedged position loses both ways

When rates fall, borrowers refinance and hand the money back at par, so the price stops rising. When rates rise they stay, the pool gets longer and falls
faster. Futures sold today have almost straight-line gains and losses. The gap is the option the investor has sold; the extra yield is the pay for it.

10 million of the 6.5% pool ($4,404 a basis point) against -20 two-year, -22 five-year and -45 ten-year contracts:

| Curve moves | Pool | Futures | Net |
|---:|---:|---:|---:|
| -100 bp | +351,270 | -452,930 | **-101,660** |
| -50 bp | +196,806 | -223,529 | **-26,724** |
| -25 bp | +104,273 | -111,042 | **-6,768** |
| +25 bp | -115,436 | +109,617 | **-5,819** |
| +50 bp | -240,536 | +217,830 | **-22,706** |
| +100 bp | -511,685 | +430,125 | **-81,560** |

Instant moves of the whole curve, same OAS and mortgage spread, no rebalancing, no carry. The carry that should pay for this is not counted.

**Curve risk stays.** The 10-year contract follows a note of under seven years, so the pool's risk beyond that is covered with shorter notes: after the hedge
-$1,088 a basis point remain at 5 years, and +$581 at 10 and +$540 at 30. A steeper curve hurts. Forcing the 2-, 5- and 10-year buckets to zero instead
asks for +100 five-year against -108 ten-year contracts, which is why the hedge is sized at the lives of the notes.

## Real data: how well do mortgage rates follow Treasuries?

**Method, fixed before the results.** FRED's `MORTGAGE30US`, `DGS2`, `DGS5`, `DGS10`. The survey is published on Thursday but covers earlier days: since 17
November 2022 the loan applications from the Thursday before to Wednesday, before that a poll from Monday to Wednesday [7][8]. Each survey is compared with
the average yield over its own days (file dates on a Friday, until 2003, are assumed to be the same Monday to Wednesday poll). Hedge ratios come from
2000-2014, leftover risk from 2015 to 24 December 2026, with changes that do not overlap.

| Hedge | Horizon | Ratios (2000-2014) | Variance removed, 2000-2014 | **2015-2026** | Unhedged to hedged, 2015-2026 | 2015-19 | 2020-21 | 2022-26 |
|---|---:|---|---:|---:|---:|---:|---:|---:|
| 10-year | 1 week | 0.64 | 61% | **64%** | 9.4 to 5.7 bp | 57% | 37% | 69% |
| 10-year | 4 weeks | 0.72 | 79% | **73%** | 21.3 to 11.0 bp | 79% | -9% | 77% |
| 10-year | 13 weeks | 0.62 | 78% | **67%** | 45.2 to 25.9 bp | 75% | 34% | 68% |
| 2-, 5-, 10-year | 1 week | -0.11, 0.47, 0.25 | 64% | **65%** | 9.4 to 5.6 bp | 58% | 40% | 70% |
| 2-, 5-, 10-year | 4 weeks | -0.05, 0.30, 0.46 | 80% | **74%** | 21.3 to 10.9 bp | 80% | -8% | 77% |
| 2-, 5-, 10-year | 13 weeks | -0.16, 0.72, 0.02 | 83% | **70%** | 45.2 to 24.7 bp | 75% | 45% | 71% |

- **A Treasury hedge removes about two thirds to three quarters of the variance, so roughly half of the movement in basis points stays**: 11 bp over four
  weeks and 25 bp over a quarter. For scale, 11 bp on the pool above is about $48,000.
- **It fails when it is needed.** In 2020-2021 the four-week hedge added risk: Treasury yields moved and mortgage rates did not follow.
- Three contracts are hardly better than one. The split between them is unstable, because the yields move together.
- Mortgage rates moved 0.6 to 0.7 for one. The model assumes one for one; at 70% the 6.5% pool's duration is 4.55 instead of 4.28.
- Last week's yield change adds little (64% to 66%), so once the days are matched the survey is hardly late. With the yield of publication day instead, only
  11% is removed: that is a dating error, not basis risk.

**What this is not.** The survey is what borrowers pay, including lenders' margins and capacity. The yield on the securities is a different number and may follow
Treasuries better. The hedge uses average yields over the survey days, which nobody can trade exactly. There are only 48 quarters in the later period and 26
four-week changes in 2020-2021, so those shares are rough. This measures the risk that is left, not a profit.

## Data that a real test would need

| Need | Where | Known about the price |
|---|---|---|
| TBA futures prices by coupon, daily | CME DataMine [9]; Barchart sells downloads of single contracts [10] | quoted by CME's sales team, depends on type and length [11] |
| Cash TBA prices | FINRA shows end-of-day TBA data for ten years, free for non-commercial use, at most 50 rows an export [12]; TRACE history by agreement with FINRA [13] | FINRA lists $2,000 set-up and $2,000 a year for enhanced historic TRACE, $500 for academic corporate bond data [14]; the TBA price is **not confirmed** |
| Cash TBA, live and history from 2019 | LSEG Dealerweb [15] | not published |
| Pool prepayments and factors | Fannie Mae Data Dynamics, free with an account [16]; Freddie Mac loan-level data, free after registration [17] | free; commercial redistribution of Freddie Mac's needs a licence |
| Pool data in one place | ICE eMBS [18] | not published |

The free pool data are the next useful step: they would replace the assumed S-curve with a measured one. TBA futures started in November 2022, so there are about
four years of prices, one rate cycle: too few to prove a slow strategy. Financing (dollar rolls) and specified pool premiums would be needed as well.

## Can they be traded?

**UMBS TBA futures (CME, listed on CBOT).** $100,000 of face, one point is $1,000, tick a quarter of 1/32 ($7.8125) [19]. One contract for each coupon; a 7.0% was added
in 2025 [20]. Trading ends three business days before SIFMA's notification day. Sources disagree on the hour, 12:00 [21] or 2:00 p.m. Chicago time
[22]: read the rulebook. A position left open is **delivered**: it becomes a cash TBA at the clearing house MBSD [22]. Without that access one must close or roll before.

**Volume is thin.** CME reported a record in 2024 with about 8,400 contracts open on average in August [23], about $0.84 billion. The search extract of CME's
quote page of 10 December 2026 shows 26 contracts traded in the January 2027 5.5% contract [24], and undated TradingView pages show 1,170 to 4,820 open [25]. The
cash market trades about $200 billion a day (2021) [26], and Treasury futures and options 14.2 million contracts a day (November 2026) [27]. These are
snapshots, **not a verified average**; check CME's monthly volume report first. At this size the bid-ask spread may cost more than any edge.

A related contract: CME's Mortgage Rate future (since January 2025), settled in cash on Optimal Blue's index of locked mortgage rates, $50 a basis point [28]. It
follows the borrowers' rate, which is what the study above measures. Its volume was not found.

**Cash TBAs without being a dealer.**
- *Margin.* Since 22 May 2024 FINRA Rule 4210 makes dealers collect losses marked to market above $250,000 from a counterparty, or take a capital charge under conditions.
  The 2% maintenance margin once planned for non-exempt accounts was dropped. An exception exists for gross positions up to $10 million, with conditions
  [29][30]. A dealer may ask for more, and must first accept the customer.
- *Clearing.* MBSD is for institutions: filings and summaries name a net worth of $25 million for dealers [31] and net assets of $100 million for registered funds [32]
  (*from 2012 to 2022 documents; not checked against today's rules*). No source was found for sponsored access to TBA clearing.
- *Status.* Delivery on the futures requires an eligible contract participant [19]. For a person that means, from memory and **unverified**, over $10 million invested at
  their discretion, or $5 million when hedging.

So: cash TBAs are out of reach for now, and the futures are conceivable only after their volume and spreads are checked.

## Sources

CME's site is blocked from this machine. **All pages were read as search extracts on 29 December 2026, not opened in full;** confirm before relying on any of them.

1. [Freddie Mac, UMBS](https://capitalmarkets.freddiemac.com/mbs/products/umbs)
2. [Freddie Mac, product FAQ](https://capitalmarkets.freddiemac.com/mbs/products/faq.html)
3. [SIFMA standard formulas, chapter on MBS](https://www.sifma.org/wp-content/uploads/2017/08/chsf.pdf)
4. [MathWorks, prepayment modelling](https://www.mathworks.com/help/fininst/prepayment-modeling-with-a-two-factor-hull-white-model.html)
5. [Mortgage prepayment modelling, a demonstration](https://iohanngrig.github.io/applications/04-mortgage-prepayment)
6. [FHFA guarantee fee report 2024](https://www.fhfa.gov/document/gfee-report-2024.pdf)
7. [Freddie Mac, survey FAQ](https://freddiemac.com/pmms/pmms_faqs)
8. [Freddie Mac, the new survey](https://freddiemac.com/research/insight/20221103-freddie-macs-newly-enhanced-mortgage-rate-survey)
9. [CME DataMine](https://www.cmegroup.com/market-data/datamine-historical-data.html)
10. [Barchart, UMBS TBA contract](https://www.barchart.com/futures/quotes/BUU*1/historical-download)
11. [CME DataMine FAQ](https://cmegroup.com/market-data/datamine-faq.html)
12. [FINRA, about TBA data](https://finra.org/finra-data/fixed-income/about-tba)
13. [FINRA, about TBA trades](https://www.finra.org/finra-data/fixed-income/about-tba-trade)
14. [FINRA, TRACE prices](https://www.finra.org/filing-reporting/trace/pricing)
15. [LSEG, Dealerweb data](https://www.lseg.com/en/data-analytics/financial-data/pricing-and-market-data/fixed-income-pricing-data/dealerweb-data)
16. [Fannie Mae Data Dynamics](https://capitalmarkets.fanniemae.com/tools-applications/data-dynamics)
17. [Freddie Mac loan-level dataset](https://freddiemac.com/research/datasets/sf-loanlevel-dataset)
18. [ICE, MBS data](https://mortgagetech.ice.com/products/mortgage-backed-securities-data)
19. [CME, 30-year UMBS TBA futures](https://www.cmegroup.com/markets/interest-rates/files/30-year-umbs-tba-futures.pdf)
20. [CBOT filing 25-127](https://www.cmegroup.com/content/dam/cmegroup/market-regulation/rule-filings/2025/4/25-127.pdf)
21. [CBOT filing 23-006](https://www.cmegroup.com/content/dam/cmegroup/market-regulation/rule-filings/2023/2/23-006.pdf)
22. [CME, the delivery process](https://www.cmegroup.com/markets/interest-rates/files/understanding-tba-futures-delivery-process.pdf)
23. [CME Rates Recap, September 2024](https://cmegroup.com/newsletters/rates-recap/2024-09-rates-recap.html)
24. [CME, 5.5% coupon quotes](https://www.cmegroup.com/markets/interest-rates/mortgage/30-year-umbs-tba-5-5-percent-coupon)
25. [TradingView, 5.5% coupon](https://www.tradingview.com/symbols/CBOT-55U1!/) and [its Indian page](https://in.tradingview.com/symbols/CBOT-55U1%21)
26. [CME whitepaper on TBA futures](https://www.cmegroup.com/articles/whitepapers/understanding-30-year-umbs-tba-futures-and-its-delivery-process.html)
27. [CME November 2026 volume](https://www.stocktitan.net/news/CME/cme-group-hits-record-november-adv-of-39-5-million-contracts-up-19-zu87xotvnshq.html)
28. [CME, Mortgage Rate futures](https://cmegroup.com/markets/interest-rates/mortgage/mortgage-rate-ob30c_contract_specifications.html)
29. [FINRA Regulatory Notice 23-14](https://www.finra.org/rules-guidance/notices/23-14)
30. [FINRA, Rule 4210 FAQ](https://www.finra.org/rules-guidance/key-topics/margin-accounts/4210faq)
31. [SEC release 34-95616 on FICC membership](https://www.sec.gov/files/rules/sro/ficc/2022/34-95616.pdf)
32. [Federal Register 2012-6187 on MBSD](https://www.govinfo.gov/content/pkg/FR-2012-03-14/pdf/2012-6187.pdf)
