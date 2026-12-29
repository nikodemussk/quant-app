# Asset-backed securities: auto loans and credit cards

Research and valuation only. ABS trade by negotiation between dealers and institutions; there is no public order book, so the market maker
cannot trade them and this package places no orders. Code: [`assetbacked/`](../assetbacked/README.md).

## Plan, written before any charge-off data was opened

**Question.** Does unemployment lead credit card charge-offs, and does a simple regression estimated on data to the end of 2009 predict later
charge-offs better than "same as last quarter"?

**Data.** FRED, latest vintage: `CORCCACBS` (charge-off rate, credit card loans, all commercial banks, % a year, seasonally adjusted), `UNRATE`
(monthly, seasonally adjusted). Secondary only: `CORCACBS` (all consumer loans), `DRCCLACBS` (card delinquency). Quarterly unemployment U is
the mean of the months published; a quarter needs two of its three months.

**Timing.** The forecast for quarter t is made when the charge-off rate C of quarter t-1 comes out, about 60 days into quarter t. At that date C and U
are known up to t-1. The first month of U in quarter t is known too, but is not used.

**Model.** One, by least squares: `C[t] - C[t-1] = a + c (C[t-1] - C[t-2]) + b (U[t-1] - U[t-2])`.
Estimated on every quarter t from the start of the data to 2009 Q4, then frozen.

**Rule 1, lead.** In the estimation quarters, 95% interval of b (Newey-West, 4 lags): wholly above zero, unemployment leads charge-offs
beyond their own momentum; wholly below, refuted; otherwise not settled. The reverse regression (does C lead U?) is shown next to it.

**Rule 2, forecast.** On 2010 Q1 to the last quarter, computed once: squared error of the naive forecast less squared error of the model, mean with
its 95% interval (Newey-West, 4 lags). Wholly above zero, the model is better; wholly below, worse; otherwise not settled.

**Rule 3, what unemployment adds.** The same comparison against the model without the unemployment term.

**Shown without a verdict.** 2010-2019, 2020-2021 and 2022 on, separately; the same model four quarters ahead (`C[t+3] - C[t-1]` on the left; every
target used in estimation ends by 2009 Q4); all consumer loans in place of cards; the change in card delinquency in place of unemployment.

**Known limits, stated before looking.**
- Latest vintage only. Both series are revised, and seasonal adjustment uses later data, so the test is kinder than real time would have been.
- 2020-21 is a structural break: unemployment jumped while stimulus and forbearance held losses down. It stays in the test and in the verdict.
- From 2010 Q1 banks took securitised card loans back on to their balance sheets (accounting rules FAS 166/167). The population measured changes just
  where the test begins. This is from general knowledge; no source on its effect on this series was found.
- Whoever wrote this plan knew the broad history (losses peaked in 2009-10, fell in 2020-21). The test is out of sample, not blind.
- There are no free ABS prices, so nothing here can show a trading profit, whatever the verdicts are.

**Use in scenarios.** Card base case: mean of `CORCCACBS` over 2015-2019. Recession: its highest quarter. Severe: 1.5 times that (assumed).

## Results

Data read on 29 December 2026; code committed before the later period was run, and it was run once.

**Lead, 1985 Q3 to 2009 Q4** (98 quarters). Supported by rule 1. A quarter in which unemployment rose one point was followed by a rise of 1.15 points
in the card charge-off rate (95% interval 0.75 to 1.55), beyond charge-offs' own momentum. The reverse does not hold: -0.01 (-0.08 to 0.07).

**Forecast, 2010 Q1 to 2026 Q3** (67 quarters). Not settled by rule 2, and the point estimate is against the model: its typical error was three and a
half times the naive one. Rule 3 is not settled either. Root mean square error in percentage points of the yearly charge-off rate:

| Period | Quarters | Same as last quarter | Momentum only | With unemployment | Squared error saved against naive, 95% interval |
|---|---:|---:|---:|---:|---:|
| **2010 on (the test)** | 67 | **0.43** | 0.46 | **1.51** | **-2.10 (-5.85 to 1.64)** |
| 2010-2019 | 40 | 0.49 | 0.53 | 0.51 | -0.02 (-0.08 to 0.04) |
| 2020-2021 | 8 | 0.43 | 0.49 | 4.18 | -17.26 (-36.58 to 2.07) |
| 2022 on | 19 | 0.26 | 0.24 | 0.42 | -0.11 (-0.22 to 0.01) |

- Most of the damage is 2020-21, when unemployment jumped and losses fell. But in no period did the model beat the naive forecast, so the
  break alone does not explain the failure.
- A lead that is clear in the estimation years was no help in forecasting. Do not use this regression to forecast losses.

**Shown without a verdict** (root mean square error, 2010 on):

| Variant | Naive | Momentum only | Model |
|---|---:|---:|---:|
| Cards, four quarters ahead | 1.33 | 1.38 | 3.47 |
| All consumer loans, next quarter | 0.28 | 0.28 | 0.60 |
| Cards, change in delinquency in place of unemployment | 0.43 | 0.46 | 0.30 |

Delinquency did better than the naive forecast in all three periods (squared error saved 0.09, interval 0.002 to 0.185). It is published with the
charge-off rate, so the timing is fair. It was one of three side checks and its interval barely clears zero: a lead to test on
quarters that have not happened yet, not a finding.

None of this shows a trading profit. There are no free ABS prices, and a public figure like this one may already be in them.

## The two example deals

`python3 -m assetbacked value`, on Treasury yields of 28 December 2026. Both deals are invented: $1 billion pools, three sequential notes. The coupons were
set to price near par, so prices near 100 in the base case are by construction, not a finding.

| Note | Life, base | Unpaid, recession | Unpaid, severe | Price, severe | First dollar lost at |
|---|---:|---:|---:|---:|---|
| Auto A | 1.6 years | 0% | 0% | 100.0 | 12.4% cumulative net loss, 8.9 times base |
| Auto B | 3.9 | 0% | 0% | 99.9 | 7.8%, 5.6 times |
| Auto C | 4.3 | 0% | 10.7% | 92.5 | 5.2%, 3.7 times |
| Card A | 3.2 | 0% | 0% | 100.1 | 44.2% charge-offs a year, 13.0 times base |
| Card B | 3.6 | 0% | 0% | 100.0 | 27.4%, 8.1 times |
| Card C | 4.0 | 0% | 46.5% | 64.1 | 11.9%, 3.5 times |

Prices use the same assumed spread in every scenario. In a real recession spreads widen, so even notes that lose no cash would fall in price.
The card deal survives the recession narrowly: at the peak its excess spread is 0.06% a year, so a card yield 0.1 points lower for long enough would start
early amortisation. That margin rests on an assumed yield.

## What is assumed

`python3 -m assetbacked assumptions` prints every scenario number with its source. In short:

| Number | Source |
|---|---|
| Card charge-offs: base 3.40%, recession 10.54% (2009 Q4) | `CORCCACBS`: banks' whole card books, not card trusts |
| Prime auto net loss: base 1.4%, recession 2.9% | midpoints of Fitch's October 2010 projections for 2009, and for 2007 and 2008, loans [1]; projections, not final losses |
| Auto recovery, base 51% | S&P, prime, September 2024: 51.4% [2] |
| Severe case, recession recoveries, prepayment speeds, default timing, lags, yields, payment rates | assumed |
| Deal sizes, coupons, fees, reserve, triggers, required spreads | assumed |

Simplified in the model: identical fixed-rate loans; payments at month ends with no delay; the reserve earns nothing; no swaps, call or floating notes, so "spread" is
the static spread over the zero curve and there is no discount margin for floaters; the card deal repays its notes as cardholders pay, with no
accumulation account; the loss trigger never resets. Defaults come on top of the prepayment speed. If scaled-up defaults exceed what is left of the pool,
they stop there. Spread duration holds the cash flows fixed. ABS speed: `SMM = ABS / (1 - ABS (month - 1))`, prepayments as a constant share of the *original* number of loans [3].

The early amortisation rule, three-month average excess spread at or below zero, is the most common one according to the FDIC's manual [4]; the code
uses strictly below.

## What a trader would need

| Need | What exists |
|---|---|
| Trade prices | FINRA's TRACE. Dealers report ABS trades within 15 minutes [5]; publication, 144A trades included, began on 1 June 2015 [6]. Sizes above $10 million are capped [7]. The feed and the historic files go to subscribers. |
| Prices for notes that did not trade | Vendors' evaluated prices, e.g. ICE [8]; Intex models the cash flows of over 50,000 deals [9]. Both are paid services. |
| Loan data | SEC Regulation AB II: loan-level files for public auto loan and lease deals on EDGAR (Form ABS-EE, Schedule AL) [10]. Not for credit cards, and not for private 144A deals [11]. SEC hosts are not reachable from this network, so no file was opened. |
| The right to buy 144A notes | Qualified institutional buyer: generally at least $100 million of securities invested, $10 million for a dealer [12]. |
| A counterparty | An account with dealers, who quote on request. General knowledge, not sourced. |

**What an ordinary account can buy.** Exchange-traded funds. None found is purely auto loans and cards; most also hold CLOs or mortgages.

| Fund | What it says it holds | Yearly cost |
|---|---|---:|
| JABS, Janus Henderson Asset-Backed Securities | ABS rated A- or better, CLOs, mortgage securities; auto trusts among the top holdings [13] | 0.33% to 0.34% by source |
| DABS, DoubleLine Asset-Backed Securities | aviation, data centres, consumer loans [14] | 0.39% to 0.40% by source [15] |
| SECU, iShares Securitized Income Active | several sectors, commercial and consumer ABS included [16] | not checked |
| PRAB, State Street IG Public & Private ABS | investment-grade public and private ABS, CLOs and mortgages included [17] | not checked |

This is a list of what exists, not advice. Facts come from search results read on 29 December 2026, not from prospectuses; read those before buying.

## Sources

1. https://autoremarketing.com/subprime/fitch-2009-us-prime-auto-abs-track-lower-losses and https://www.fi-magazine.com/news/fitch-2009-us-prime-auto-abs-exceeding-expectations
2. https://spglobal.com/ratings/en/research/articles/241114-u-s-auto-loan-abs-tracker-september-2024-performance-13321601
3. https://thismatter.com/money/bonds/types/abs/prepayment-models.htm
4. https://fdic.gov/credit-card-securitization-manual/chapter-iv-cash-flows-and-cash-flow-structure
5. https://www.finra.org/rules-guidance/rulebooks/finra-rules/6730
6. https://finra.org/media-center/news-releases/2015/finra-brings-transparency-asset-backed-securities-market
7. https://www.finra.org/rules-guidance/notices/15-04
8. https://www.ice.com/fixed-income-data-services/data-and-analytics/pricing/evaluated-pricing
9. https://intex.com/
10. https://www.federalregister.gov/documents/2014/09/24/2014-21375/asset-backed-securities-disclosure-and-registration
11. https://natlawreview.com/article/sec-adopts-regulation-ab-ii-disclosure-and-reporting-requirements-asset-backed-secur
12. https://www.govinfo.gov/content/pkg/CFR-2022-title17-vol3/pdf/CFR-2022-title17-vol3-sec230-144A.pdf
13. https://www.janushenderson.com/en-us/investor/product/asset-backed-securities-etf-jabs and https://etf.pionline.com/fund/JABS
14. https://etfdb.com/news/2025/08/15/branching-out-beyond-clos/
15. https://www.schwab.wallst.com/Prospect/Research/etfs/summary.asp?symbol=dabs
16. https://www.cboe.com/us/equities/listings/listed_products/symbols/SECU/
17. https://www.advisorperspectives.com/commentaries/2026/03/12/state-street-expands-credit-new-etf

Publication delay of the charge-off rates, about 60 days: https://www.federalreserve.gov/releases/chargeoff/ (the statement was found in a 2008 copy of
that page: https://webarchive.library.unt.edu/eot2008/20081101063112/http:/federalreserve.gov/releases/chargeoff/default.htm).
