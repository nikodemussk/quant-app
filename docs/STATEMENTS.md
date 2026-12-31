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

## Results

Run on 29 December 2026 over the 84 companies of the table (83 readable; Nokia reports under IFRS, which is not read). Reproduce with `identities`, `replay BBBY` and `alarms`.

### Corrected after seeing misses

Reading errors only; no threshold, area or grade rule was changed.

- Proxy statements repeat profits in tables about pay. Only 10-K, 10-Q, 20-F, 40-F and 8-K facts are now read.
- Tags added for profit available to common shareholders, cash including discontinued parts or restricted cash, merchandise cost, notes payable, loan-loss provisions.
- Many retailers tag only net interest. Then interest *paid* in cash is used, and the text says "interest paid". It is lumpier than the expense.
- Tractor Supply tagged its 2025 profit for the year as the fourth quarter's too. A fourth quarter equal to the year is no longer believed.
- Three more lines are filled in by arithmetic than the plan said: cost of sales from gross profit, a bank's revenue from its two halves, and total debt as the sum of the kinds reported. **Debt is therefore a lower bound**, shown as "at least".

### 1. Identities

| Check | Holds | Companies | Misses, by likely cause |
|---|---:|---:|---|
| assets = reported total of liabilities and equity | 5,359 of 5,408 (99.1%) | 83 | 49 one side restated later |
| assets = liabilities + equity + minority interest | 3,112 of 3,224 (96.5%) | 55 | 65 restated, 28 sides from different filings, 19 part under another tag |
| Q1 + Q2 + Q3 = nine months | 3,747 of 3,846 (97.4%) | 81 | 86 restated, 11 unexplained, 2 different filings |
| four separately reported quarters = year | 1,683 of 1,798 (93.6%) | 63 | 94 restated, 20 different filings, 1 the Tractor Supply slip |
| operating + investing + financing + currency = change in cash | 4,811 of 4,969 (96.8%) | 83 | 129 currency or discontinued operations apart, 17 restated, 11 different filings, 1 reversed sign |
| change in cash = closing - opening | 4,594 of 4,899 (93.8%) | 83 | 156 restated (mostly restricted cash added to the definition in 2018), 110 different filings, 38 cash held for sale, 1 reversed sign |

"Restated" means the sum does hold with every number as first filed: the misses are mostly two versions of history meeting, not wrong arithmetic. The other causes are guesses by rule. The remark on restricted cash is an inference
from the dates, not counted. The first check covers 28 companies more than the second because those never tag total liabilities; for them liabilities are derived, which proves nothing. Looked at one by one: Home Depot reported the
change in cash for October 2010 with the wrong sign; General Electric's annual reports for 2012 and 2016 repeat old quarters under the plain revenue tag with the figure of a part of the group (2.7 bn instead of 28 bn in 2015).
**That second kind can mislead the tool**, because the newest version wins: old quarters of such a company may be wrong, and only this check shows it.

| Company | Kind | Balance total | Nine months | Four quarters | Cash flows | Cash balances |
|---|---|---:|---:|---:|---:|---:|
| Target | retailer | 74/74 | 40/42 | 25/28 | 62/66 | 39/39 |
| Walmart | retailer | 73/74 | 73/73 | 43/43 | 75/75 | 66/71 |
| Costco | retailer, 12 to 17-week quarters | 66/70 | 71/71 | 46/46 | 63/63 | 72/72 |
| Bed Bath & Beyond | failed retailer | 56/56 | 24/24 | 18/18 | 32/38 | 46/47 |
| Apple | technology | 71/71 | 55/55 | 38/38 | 68/68 | 75/75 |
| Microsoft | technology | 70/70 | 53/53 | 34/38 | 62/62 | 74/74 |
| Intel | manufacturer | 71/71 | 59/59 | none reported | 55/55 | 64/64 |
| JPMorgan | bank | 70/71 | 27/27 | none reported | 75/75 | 40/40 |
| Travelers | insurer | 71/71 | 37/37 | 25/25 | 48/48 | 33/34 |
| Ford | manufacturer with a bank inside | 62/71 | 55/58 | 10/13 | 40/42 | 51/51 |

The table has 127 fiscal years of 53 weeks, at 43 companies. In them the separately reported quarters add up in 200 of 210 cases.

### 2. Headlines against press releases

All agree, to the rounding of the release. Quarters marked * are derived here (the year less nine months).

| Company, period | This tool | Release |
|---|---|---|
| Target, 53 weeks to 3 Feb 2024 | revenue 107,412 m, net 4,138 m, inventory 11,886 m, operating profit 5,707 m | [107.4 bn, 4,138 m, 11,886 m, 5.7 bn](https://corporate.target.com/press/release/2024/03/target-corporation-reports-fourth-quarter-and-full-year-2023-earnings) |
| Costco, 53 weeks to 3 Sep 2023 | revenue 242,290 m, net 6,292 m | [242,290 m, 6.292 bn](https://www.sec.gov/Archives/edgar/data/909832/000090983223000038/costex9918-k92623.htm) |
| Costco, 17 weeks to 3 Sep 2023* | net 2,160 m | the same release: 2.160 bn |
| Apple, 53 weeks to 30 Sep 2023 | revenue 383,285 m, net 96,995 m | [383,285 m, 96,995 m](https://sec.gov/Archives/edgar/data/320193/000032019323000104/a8-kex991q4202309302023.htm) |
| JPMorgan, 2023 | net 49,552 m, assets 3,875 bn, equity 328 bn | [49.6 bn, 3.9 trn, 328 bn](https://www.sec.gov/Archives/edgar/data/19617/000001961724000049/a4q23erfexhibit991narrative.htm) |
| Intel, 2024, and its last quarter* | revenue 53,101 m, net -18,756 m; 14,260 m, -126 m | [53.1 bn, -18.8 bn; 14.3 bn, -0.1 bn](https://www.intc.com/news-events/press-releases/detail/1726/intel-reports-fourth-quarter-and-full-year-2024-financial-results) |
| Bed Bath & Beyond, quarter to 26 Nov 2022 | revenue 1,259 m, net -393.0 m, gross margin 22.1% | [1.259 bn, -393.0 m, 22.1%](https://www.sec.gov/Archives/edgar/data/886158/000088615823000002/exhibit991-pressreleaseq32.htm) |

The releases were read as search results, not opened: www.sec.gov is not reachable from here.

### 3. Bed Bath & Beyond, on the day of each report

Chapter 11 on [23 April 2023](https://www.pbs.org/newshour/economy/bed-bath-beyond-files-for-bankruptcy-protection-after-failing-to-secure-funding). Growth and margin are the latest quarter's, against a year before.

| Filed | Grade | F | Altman Z'' | Sales | Inventory | Margin, points | Warnings |
|---|---|---|---|---:|---:|---:|---|
| 30 Jun 2021 | B | 9 | 7.02 safe | +49.4% | -30.2% | +5.8 | thin cover |
| 30 Sep 2021 | D | 3 | 6.29 safe | -26.2% | -22.5% | -6.5 | sales falling, loss, negative free cash flow, thin cover, heavy debt |
| 6 Jan 2022 | E | 2 | 6.31 safe | -28.3% | +7.4% | -0.9 | those, **discounting ahead**, margin falling, cash burn, weak F |
| 21 Apr 2022 | D | 4 | 6.01 safe | -21.7% | +3.2% | -3.3 | the same without cash burn and weak F |
| 29 Jun 2022 | E | 2 | 5.21 safe | -25.1% | +12.5% | -8.6 | all of these, two months of cash, negative equity |
| 30 Sep 2022 | E | 2 | 4.89 safe | -27.6% | -0.9% | -2.6 | the same |
| 26 Jan 2023 | E | 2 | 3.15 safe | -33.0% | -24.9% | -13.5 | the same, short of current assets |

**This proves nothing about prediction.** It is one company, picked because it failed, with an ending the author knew when writing the rules.

Two things to learn from it. **The Altman score called it safe to the end.** Its Z'' gives much weight to retained earnings, and on 27 August 2022 the company still showed 8.9 bn of them,
because 11.7 bn of buybacks stood on a separate line, although its equity was already negative.
And the best report, F 9 of 9 and grade B, came first: twelve months later it had two months of cash.

### 4. False alarms

The *Bed Bath pattern* is the nine warnings seen on at least half of those seven reports: sales falling, discounting ahead, loss, margin falling, cash burn, negative free cash flow, thin cover, heavy debt, weak F.

| | Healthy: 4,303 reports, 83 companies | | Within 24 months of bankruptcy: 55 reports, 8 hand-picked companies |
|---|---:|---:|---:|
| **Warning** | **Share of reports (95%)** | **Companies ever** | **Share of reports** |
| whole pattern | 0.3% (0.0 to 0.6) | 5 of 83 | 11% (6 reports, 4 of them Bed Bath itself) |
| grade D or E | 9.1% (6.4 to 12.4) | **53 of 83** | 87% |
| grade E | 1.9% (0.9 to 3.2) | 19 of 83 | 56% |
| margin falling | 18.4% (15.0 to 21.9) | 67 | 51% |
| Altman distress | 16.5% (11.0 to 22.9) | 43 | 58% |
| heavy debt | 11.4% (8.1 to 15.2) | 46 | 93% |
| loss | 11.3% (8.1 to 15.1) | 52 | 82% |
| sales falling | 10.2% (8.1 to 12.6) | 56 | 58% |
| discounting ahead | 9.6% (7.5 to 11.9) | 53 | 35% |
| thin cover | 8.7% (6.0 to 12.1) | 45 | 87% |
| negative equity | 7.4% (3.9 to 11.8) | 20 | 42% |
| negative free cash flow | 7.3% (4.9 to 10.3) | 39 | 76% |
| receivables ahead | 6.8% (4.7 to 8.9) | 44 | 4% |
| dilution | 4.4% (2.7 to 6.4) | 30 | 13% |
| cash burn | 3.3% (1.7 to 5.3) | 21 | 58% |
| short runway | 2.0% (1.1 to 3.2) | 23 | 58% |
| high accruals | 2.0% (1.1 to 3.1) | 24 | 18% |
| Beneish flag | 1.4% (0.8 to 2.2) | 21 | 7% |
| weak F | 1.3% (0.6 to 2.1) | 16 | 36% |
| short of current assets | 0.9% (0.3 to 1.8) | 9 | 27% |

- **A bad grade is common and usually not followed by bankruptcy.** 391 healthy reports got D or E, against 48 of failing companies, although failures are heavily over-represented here (8 of 84). In a real market the odds would be far worse.
  Wayfair (30 reports), AMD (26) and Snap (21) top the list of companies that never failed. In 2020 it was 61 of 318 reports.
- **The whole pattern is rare but not proof either.** The 11 false alarms: AMD (4, in 2013 and 2015), Penney (4, in 2013), Mattel (2018), Sears (2016), Express (2021). AMD and Mattel recovered. The other three did fail, but more than two years later.
  Without Bed Bath, which defined it, the pattern caught only 2 of 48 reports before a bankruptcy.
- **Every warning is a reason to read the filing, not a verdict.** Altman distress is raised by plain retailers and telephone companies, negative equity by companies that buy back many shares.
- Only 75 companies here never failed, chosen today and mostly large: survivors. The rates do not describe small companies, and the reports of one company are not independent; the intervals resample companies for that reason. Bankruptcy dates are the days before
  or of the 8-K with item 1.03 in the SEC's index.

## Limits

- Not investment advice, and nothing here was tested against share prices.
- `as_of` uses the filing date. Reports often come after the market closes, so treat a figure as known from the next day. Press releases come days earlier and are not used. The company's industry code is today's.
- What the SEC's interface does not hold is not seen: XBRL starts between 2009 and 2011, and Citigroup's 2026 figures were missing on the day of the run, so it is "too thin to grade". Foreign companies give one report a year; IFRS is not read.
- Company-specific tags are not in this data. McDonald's and Starbucks have no gross margin, several retailers no receivables, and then no Beneish score. Ford and GM hide a bank, so their debt and Altman score mislead; most of their debt is not found.
- Leases are not counted as debt, which flatters retailers. For some banks "revenue" may be before interest expense.
- Automatic reading: check the filing before relying on a number. `--json` gives tag and accession number of each.

## Sources of the formulas

- F score: J. Piotroski, "Value Investing: The Use of Historical Financial Statement Information to Separate Winners from Losers", 2000; [paper](https://www.anderson.ucla.edu/documents/areas/prg/asam/2019/F-Score.pdf),
  [signals](https://en.wikipedia.org/wiki/Piotroski_F-score), [change in leverage](https://www.aaii.com/journal/article/simple-methods-to-improve-the-piotroski-f-score).
- Altman: 1968 formula in [his own words](https://rpc.cfainstitute.org/blogs/enterprising-investor/2016/the-altman-z-score-in-edward-altmans-own-words); [Z'](https://metricgate.com/docs/altman-z-score/);
  [Z''](https://en.wikipedia.org/wiki/Altman_Z-score).
- Beneish: "The Detection of Earnings Manipulation", [Financial Analysts Journal, 1999](https://rpc.cfainstitute.org/research/financial-analysts-journal/1999/the-detection-of-earnings-manipulation);
  [coefficients](https://en.wikipedia.org/wiki/Beneish_M-score). One page prints 4.697 for TATA where the others have 4.679.
- Formulas were checked against search results, not against the papers themselves.
- Inventory growing faster than sales and falling gross margins as signals: this goes back to Lev and Thiagarajan (1993) and [Abarbanell and Bushee (1997)](https://econpapers.repec.org/RePEc:bla:joares:v:35:y:1997:i:1:p:1-24).
  That these two signals are among theirs is from memory; the search did not show it.
