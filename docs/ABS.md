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
