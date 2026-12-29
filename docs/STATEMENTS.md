# Reading a company's statements

Research only: it places no orders, forecasts no share price and is not investment advice. Code: [`statements/`](../statements/README.md).

## Plan, written and committed before any result was computed

Before writing this, only raw facts of a few companies (Target, Kroger, Costco, Amazon), the list of tags in use, and the SEC's index of 8-K filings (for
bankruptcy dates) were looked at. No ratio, score, warning or identity had been computed. The thresholds below come from the cited papers or are round numbers
chosen by judgement; none was fitted. The author knew beforehand, as everybody does, how Bed Bath & Beyond ended.

**Question.** Can a person see a company's situation from its own filings, with every number traceable to the filing and nothing used before it was filed?

**Data.** `companyfacts` and `submissions` on data.sec.gov. Every fact has a period, a value, a form and the date it was filed. `as_of(day)` returns only facts
filed on or before that day; everything else is computed from what it returns.

### Normalising

- *One line, several tags.* Each line has an ordered list of tags (`domain/lines.py`). For revenue the largest of the tags for the same period is taken, because a company
  that reports several uses one of them for a part. For other lines the first tag present wins.
- *Versions.* The latest version filed by the chosen day is used. A quarter obtained by subtraction uses figures filed together where possible, not a restated year less old quarters.
- *Fiscal years* come from durations of 340 to 385 days in annual reports, never from the `fy` and `fp` fields, which describe the filing and not the period. Interim periods are those
  that start with the fiscal year. Dates within 10 days are the same date. So 12, 13, 14, 16 and 17-week quarters all work.
- *Quarters.* The quarter itself if reported; otherwise this year-to-date less the previous one; the last quarter is the year less nine months.
- *Trailing twelve months.* The fiscal year at year end; otherwise last year + this year to date - last year to date; otherwise the last four quarters.
- *Missing is missing.* No line is ever set to zero. Two lines are filled in by arithmetic and marked so: gross profit (revenue - cost of sales) and total liabilities (balance sheet total - equity).
- Growth between periods whose lengths differ by five days or more is measured per day, and says so.

### Which kind of company

From the SEC's industry code: 6000-6199 bank or lender, 6200-6299 broker, 6300-6411 insurer, 6500-6799 property or fund, 2000-3999 manufacturer, 5200-5999 retailer, everything else other. For the
first four, no gross margin, current ratio, interest cover, free cash flow, cash conversion, F, Z or M score is given. For them: return on assets and equity, equity to assets, loans to deposits, provisions
to loans, net interest income, losses to premiums, where reported. Regulatory capital is not in this data, and that is said every time.

### Scores

| Score | Formula | Applies to | Marks |
|---|---|---|---|
| Piotroski F (2000) | nine yes/no signals: return on assets above 0; operating cash flow above 0; return on assets up; cash flow above profit; long-term debt to average assets down; current ratio up; no new shares; gross margin up; asset turnover up. Flows over assets at the start of the year | non-financial | 8-9 strong, 0-2 weak |
| Altman Z (1968) | 1.2 WC/TA + 1.4 RE/TA + 3.3 EBIT/TA + 0.6 market value of equity/TL + 0.999 S/TA | manufacturers, only if the user supplies a market value: filings contain no price | below 1.81 distress, above 2.99 safe |
| Altman Z' (1983) | 0.717 WC/TA + 0.847 RE/TA + 3.107 EBIT/TA + 0.420 book equity/TL + 0.998 S/TA | manufacturers without market value | 1.23, 2.90 |
| Altman Z'' (1995) | 6.56 WC/TA + 3.26 RE/TA + 6.72 EBIT/TA + 1.05 book equity/TL | other non-financial | 1.10, 2.60 |
| Beneish M (1999) | -4.84 + 0.920 DSRI + 0.528 GMI + 0.404 AQI + 0.892 SGI + 0.115 DEPI - 0.172 SGAI + 4.679 TATA - 0.327 LVGI | non-financial | above -1.78 |

Departures, each deliberate: "no new shares" means the average diluted share count did not rise, because nearly every company issues some shares to staff; the scores run on trailing twelve months at
every quarter, while the papers used fiscal years; TATA is (profit - operating cash flow)/assets. A score with a missing input is not given. The F score is
given as "x of n" when some signals are missing and is only judged when all nine exist.

### Warnings and strengths

Trailing twelve months against the twelve months before, unless "latest quarter" is written (against the same quarter a year before). Non-financial companies:

| Area | Warning | Strength |
|---|---|---|
| Growth | `sales_falling`: sales down more than 5% | up more than 5% |
| Growth | `discounting_ahead`: retailer or manufacturer, inventory at least 5% of assets; inventory growth exceeds latest-quarter sales growth by 5 points or more, and latest-quarter gross margin is down 0.5 points or more | |
| Growth | `receivables_ahead`: receivables at least 5% of assets and growing 10 points faster than sales | |
| Profit | `loss`: net loss | return on invested capital above 15% |
| Profit | `margin_falling`: gross margin down 1 point or more | up 1 point or more |
| Cash | `cash_burn`: operating cash flow negative | operating cash flow above profit, and profit positive |
| Cash | `negative_fcf`: operating cash flow less capital spending negative | free cash flow above 10% of sales |
| Cash | `short_runway`: free cash flow negative and cash covers less than a year of it | |
| Balance sheet | `thin_cover`: operating profit below 1.5 times interest | above 8 times |
| Balance sheet | `heavy_debt`: debt above 4 times operating profit before depreciation, or debt and no such profit | cash and short-term investments above debt |
| Balance sheet | `short_of_current_assets`: current ratio below 1 and free cash flow negative | |
| Balance sheet | `negative_equity` | |
| Balance sheet | `z_distress`: Altman in the distress zone | in the safe zone |
| Quality | `high_accruals`: profit less operating cash flow above 5% of average assets | |
| Quality | `m_flag`: Beneish M above -1.78 | |
| Quality | `dilution`: diluted shares up more than 5% | down more than 2% |
| Quality | `weak_f`: F score 0 to 2 | 8 or 9 |

Financial companies: `loss`, and return on equity below 5% (`low_return`), against above 12%; equity to assets down by a tenth or more (`thinner_equity`); provisions to loans up by half or more (`provisions_up`).

### Grade

Each area (growth, profit, cash, balance sheet, quality) is *good* if it has more strengths than warnings, *poor* if it has more warnings than strengths, else *fair*. Score = good areas - poor areas.
A: 4 or more. B: 2 or 3. C: -1 to 1. D: -2 or -3. E: -4 or lower. A company that both loses money and has negative free cash flow gets no better than D.
Financial companies have two areas (profit, balance sheet) and are graded only B, C or D: both good, mixed, or both poor.
**Too thin to grade** if revenue, profit, assets or equity is missing, if there is no year-earlier period, if (non-financial) operating cash flow is missing, or if
the newest balance sheet is more than 200 days older than the chosen day (460 for companies that file only once a year).

### Tests on real data, fixed now

1. **Identities**, over every company and period in the table, latest versions. Only tested where both sides were reported separately; a line we derived cannot confirm itself. A hit is within 0.1% of the larger side, or 1 million.
   - balance: assets = reported liabilities + equity including minority interest + temporary equity; also assets = reported total of liabilities and equity.
   - quarters: reported Q1 + Q2 + Q3 = reported nine months; and where a fourth quarter was itself reported, the four quarters = the year. Net profit, revenue, gross profit. A derived fourth quarter adds up by construction and is not counted.
   - cash: operating + investing + financing + currency effect = change in cash; and change in cash = closing - opening cash.
   Misses are sorted by cause by rules, and the largest are looked at one by one.
2. **Headlines** for at least five companies against press releases found by search.
3. **Bed Bath & Beyond** (Chapter 11 on 23 April 2023): the tool's output on the day of each 10-K and 10-Q filed from 23 April 2021 to 23 April 2023. One failure, chosen because it failed, proves nothing about prediction.
4. **False alarms.** For each company and each day it filed a 10-K, 10-Q or 20-F from 2011 on, the tool runs with that day's knowledge. *Healthy* filings: not within 24 months before a bankruptcy
   filing and filed by 29 December 2024, so that two later years are known. Reported: how often each warning is raised; how often the grade is D or E; and how often a healthy filing shows the *Bed Bath pattern*, meaning every warning that was raised on
   at least half of the filings in test 3. Also the number of healthy companies that ever show it. Intervals (95%) resample companies, not filings, since filings of one company are alike.
   The failures in the table (Bed Bath, Penney, Sears, Rite Aid, Big Lots, Tupperware, Express, Party City) are shown separately; they were picked because they failed, so their share says nothing about how rare failure is.
   Healthy means only "did not file for bankruptcy". An alarm on a company that merely struggled still counts as false.

Tag lists and period logic may be corrected after seeing misses, because these are reading errors; such corrections are listed. Thresholds, areas and the grade rule are not changed.
