# Trading on financial statements

Research only: it places no orders. Decides once a year and holds for a year. Code: [`quality/`](../quality/README.md).

## Plan, written and committed before any return was computed

Looked at before writing this: file headers, how many companies report each number, and published papers. No return of a portfolio or a company was computed.

**Question.** Do profitable, cash-generating, conservatively financed and cheap companies earn more than their opposites after costs, in years *after* this was published?
Two tests that share no data: published portfolios (long history, clean returns), and single companies (our own scores, rough returns).

**Verdict, both tests.** The mean yearly result after costs and its interval, 95% for all planned tries of that test together (Bonferroni). Wholly above zero: supported;
wholly below: refuted; otherwise not settled. Each test runs once. Nothing is changed afterwards.

**Already published.** Value (Fama and French 1992), accruals (Sloan 1996), the health count (Piotroski 2000), net payout and issuance (Boudoukh and others 2007; Pontiff and
Woodgate 2008), asset growth (Cooper, Gulen and Schill 2008), gross profitability (Novy-Marx 2013), five factors (Fama and French 2015). So training results prove nothing:
these rules are known *because* they worked then. [McLean and Pontiff (2016)](https://econpapers.repec.org/RePEc:bla:jfinan:v:71:y:2016:i:1:p:5-32) find that published
long-short returns shrink by 58% on average after publication.

### Test 1: published portfolios

**Data.** Ken French's data library, built from the CRSP database of October 2026: monthly value-weighted returns of US stocks sorted into fifths at the end of June on last
year's statements. Dead companies are included. Copyright Fama and French; downloaded, never committed. The library is revised without notice.

| Candidate | Long | Short | Share of a leg replaced a year (assumed) |
|---|---|---|---:|
| operating profitability | highest fifth | lowest fifth | 35% |
| low investment (asset growth) | lowest | highest | 70% |
| book to market | highest | lowest | 35% |
| low accruals | lowest | highest | 75% |
| low net issuance | companies that bought back more than they issued | highest fifth of the issuers | 60% |
| cash flow to price | highest | lowest | 45% |
| all six together | mean of the six | mean of the six | 57% |

*Corrected after seeing training results, before any test result:* the plan first said "lowest fifth" for net issuance, but the library's fifths divide only the companies that
issued shares, so that was a fifth of small issuers. The net buyers have a column of their own (number of firms and average issuance in the file confirm it).

**Two forms, two choices.** *Long against short*: a dollar in the good fifth against a dollar in the bad one. *Long only, over the market*: the good fifth less the whole market,
the form a small account can hold. For each form the candidate with the best Sharpe ratio after costs in **training, July 1963 to December 2014**, is chosen
and tested once on **January 2015 to October 2026**. Two tries, so 97.5% intervals (Newey-West, 6 months).

**Costs.** The library has none. Assumed: 0.10% per dollar bought or sold (mostly large companies), on the replaced share plus 10% a year of upkeep, each way; 0.50% a year to
borrow the short leg. The replaced shares are our assumption, not published numbers. As a check, [Novy-Marx and Velikov (2016)](https://www.nber.org/papers/w20721) put the costs
of yearly rebalanced rules at "often less than 10 bp per month" (seen as quoted by a web search); the result is also shown at 1.2% a year, and with the cost per dollar at which nothing is left.

**Also shown, no verdict.** The other candidates; market beta and what is left after it; worst fall; every candidate's training result with an interval for 14 tries.

### Test 2: single companies, 2011 to 2025

**Data.** The SEC's `frames`: one number for every company and period, taken from the latest report that contains it. The *public float* is the market value held by outsiders
at the end of June, reported once a year on the 10-K. Lists of filings give the industry, filing dates, and whether and why a company left.

**Who.** Years ending with the calendar year; float of at least 500 million USD **a year before formation** (the last one public then); no finance or property (SIC 6000 to 6999);
report filed by 25 June. A float over 100 times total assets is taken as a wrong scale. About 1,100 to 2,100 companies a year before the industry filter.

**When.** Portfolios form at the end of June of 2011 to 2024 on the year that ended the December before, and are held for a year: 14 results.

**Return of a company.** Float in June after a year, over float in June, over the growth of the share count, plus dividends (mean of the two calendar years, at most
15%), over the starting float.
- *Shares.* Two sources: the June balance sheet, and the average count of the second quarter. A split shows up in different years in the two, so the one closer to no change is
  used, and a change beyond a factor 1.4 is believed only if both agree within 20%. Otherwise no change.
- *Wrong scales.* If the value ratio is below 0.1 or above 5 and becomes 0.2 to 5 when multiplied by a thousand or a million (or divided), it is mended. Then capped at 5.

**Companies without a return.** Those that left before formation are not bought. The others stay in the portfolio with an assumed return. The reason comes from filings: a
bankruptcy 8-K; a merger vote, tender offer or change of control; or neither.

| What happened | Central | Harsh for longs | Harsh for shorts | Left out |
|---|---|---|---|---|
| acquired within the year | average of all + 25 points | -50% if held long | +50% if held short | dropped |
| bankrupt within the year | -90% | -50% if held long | +50% if held short | dropped |
| left within the year, reason unclear | -30% | -50% if held long | +50% if held short | dropped |
| left after the year, or float not reported | average of all | same | same | same |

Takeover premiums averaged about 40% in the US according to Agrawal, Varma and West (2017), seen only as quoted by a web search; less is assumed because a deal may be known before formation. For failures,
[Shumway and Warther (1999)](https://ideas.repec.org/a/bla/jfinan/v54y1999i6p2361-2379.html) use -55% for the last step alone.

**Five rules**, each equal-weight, best fifth and worst fifth of the companies that have the score:

| Rule | Score, higher is better |
|---|---|
| gross profitability | gross profit / total assets |
| health count | share of Piotroski's nine yes-or-no signals answered yes (at least six answerable); ties by operating cash flow / assets |
| cash backing | (operating cash flow - net income) / average assets, that is minus accruals |
| net payback | (paid for own shares - received for new shares) / float |
| **combined rank** | mean rank of gross profitability, cash backing, net payback, and operating cash flow / float (cheap); at least three known |

The **combined rank is the main rule**, fixed now, and the one used for the paper portfolio whatever the results are.

**Ten tries:** each rule *long against short*, and *long only over the average of all scored companies* (which is held at no cost). So 99.5% intervals, Student's t on 14 yearly
results. The verdict uses the central assumption; "supported" also needs the mean to stay above zero under both harsh ones.

**Costs.** 0.15% per dollar traded, from the real yearly change of names and weights; 0.50% a year to borrow shorts. Vanished holdings turn into cash for free.

**Checks before any rule is run.** If they fail, the return formula may be corrected, still before any rule; what changed will be listed.
1. Well-known companies against prices from the web (cited): median gap below 5 points.
2. Mean return weighted by float against the market's July-to-June return from Test 1's source: correlation above 0.95, mean gap below 3 points a year.
3. Price changes against the average price companies paid for their own shares in the two second quarters (reported by some 40 to 90 companies a year, an independent
   number): correlation above 0.7. An average over a quarter is not a June price, so it cannot be perfect.

**Limits known in advance.** Fourteen years are few: if the yearly results swing by 10 points, only a true edge of about 11 points a year would probably be found. So "not settled"
is the likely outcome. The float changes when insiders sell, which adds noise. `frames` returns the latest report, so a corrected number replaces the original (measured on a sample
with `restated`). Industry codes are today's. These years are after most of the papers, but whoever writes this knows broadly how they went.

## Results

**In one paragraph.** Neither test supports trading on financial statements. On published portfolios the combination that won 1963 to 2014 earned -0.80% a year long against
short and +0.38% a year over the market since 2015: about nothing. On single companies the main rule earned 1.54% a year more than the average company, with an interval from
-6.41% to 9.48%. All verdicts are "not settled": a small edge is not ruled out, and none is shown.
The two tests share no data, but both cover US stocks in 2015 to 2025, so they are not two independent confirmations.

### Test 1: published portfolios

**Data check.** Our parsed months compound to the library's own yearly table for all four sorts checked (no mismatch in 62 to 99 years), and the spreads correlate 0.74 to 0.89 with the
library's factors for the same characteristic.

**Training, July 1963 to December 2014** (618 months, after costs, 95% intervals). "All six together" was best in both forms.

| Candidate | Long against short | Sharpe | Long only, over the market | Sharpe |
|---|---:|---:|---:|---:|
| operating profitability | 1.83% (-1.47% to 5.12%) | 0.17 | 1.03% (-0.20% to 2.25%) | 0.25 |
| low investment | 3.14% (0.05% to 6.23%) | 0.32 | 2.98% (1.14% to 4.82%) | 0.50 |
| book to market | 4.18% (0.32% to 8.05%) | 0.35 | 4.18% (1.45% to 6.91%) | 0.48 |
| low accruals | 2.56% (0.30% to 4.83%) | 0.32 | 1.79% (0.11% to 3.47%) | 0.31 |
| low net issuance | 5.42% (2.40% to 8.45%) | 0.59 | 2.18% (0.76% to 3.59%) | 0.48 |
| cash flow to price | 4.05% (0.52% to 7.58%) | 0.35 | 3.82% (1.53% to 6.11%) | 0.49 |
| **all six together** | **3.53%** (1.65% to 5.41%) | **0.60** | **2.66%** (1.60% to 3.73%) | **0.79** |

For 14 tries the chosen rule's intervals are 0.73% to 6.33% and 1.08% to 4.25%. Seven independent worthless rules would show a best Sharpe ratio of 0.19.

**Test, January 2015 to October 2026** (142 months, after costs, run once): **not settled, both forms.**

| All six together | Return a year | 97.5% interval | Sharpe | Worst fall | Market beta | Left after the market's part |
|---|---:|---:|---:|---:|---:|---:|
| **long against short** | **-0.80%** | -6.22% to 4.62% | -0.10 | 25.0% | -0.12 | 0.55% |
| **long only, over the market** | **0.38%** | -2.41% to 3.17% | 0.10 | 12.3% | +0.01 | 0.25% |

- *Costs do not decide it.* Before costs the two forms earned -0.05% and 0.51% a year. Long only breaks even at 0.40% per dollar traded; long against short is not
  positive at any cost. At 1.2% a year of costs they give -1.75% and -0.69%.
- The market itself earned 11.74% a year over bills in these years.

The single sorts in the test years, without a verdict (plain 95% intervals):

| Candidate | Long against short | Worst fall | Beta | Long only, over the market |
|---|---:|---:|---:|---:|
| operating profitability | 2.24% (-5.85% to 10.34%) | 48.7% | -0.25 | 1.25% (-0.96% to 3.46%) |
| low investment | -3.25% (-11.05% to 4.56%) | 50.4% | -0.25 | -1.05% (-5.28% to 3.17%) |
| book to market | -0.75% (-12.44% to 10.93%) | 61.8% | +0.18 | 2.56% (-6.43% to 11.55%) |
| low accruals | 1.37% (-3.73% to 6.47%) | 22.6% | -0.04 | 2.29% (-1.06% to 5.63%) |
| low net issuance | 2.74% (-4.36% to 9.85%) | 38.7% | -0.27 | 0.23% (-1.28% to 1.74%) |
| cash flow to price | -7.17% (-16.66% to 2.32%) | 71.0% | -0.06 | -2.98% (-8.94% to 2.98%) |

### Test 2: single companies

**Checks of the approximate returns, before any rule was run: all three passed, nothing was changed.**

1. Eight companies, picked before our numbers were computed. Median gap 0.7 points, largest 2.6.

| Company | June to June | Ours | From web prices | Source |
|---|---|---:|---:|---|
| Newmont | 2012-13 | -35.2% | -36.0% | [digrin](https://www.digrin.com/stocks/detail/NEM/price) |
| Caterpillar | 2015-16 | -7.3% | -6.7% | [digrin](https://www.digrin.com/stocks/detail/CAT/price) |
| Boeing | 2019-20 | -48.2% | -48.7% | [digrin](https://www.digrin.com/stocks/detail/BA/price) |
| Tesla (split in between) | 2020-21 | 212.1% | 214.7% | statmuse [2020](https://statmuse.com/money/ask/tesla-stock-price-june-2020), [2021](https://statmuse.com/money/ask/tesla-stock-price-june-2021) |
| Netflix | 2021-22 | -66.8% | -66.9% | [digrin](https://www.digrin.com/stocks/detail/NFLX/price), [statmuse](https://statmuse.com/money/ask/netflix-price-jun-2022) |
| Exxon Mobil | 2021-22 | 40.3% | 42.7% | [digrin](https://www.digrin.com/stocks/detail/XOM/price) |
| Pfizer | 2022-23 | -29.6% | -27.5% | [digrin](https://www.digrin.com/stocks/detail/PFE/price) |
| Eli Lilly | 2023-24 | 94.1% | 94.5% | [digrin](https://www.digrin.com/stocks/detail/LLY/price) |

   These prices were read from web search results, not from the pages themselves. All eight are large companies; small ones are probably measured less well.

2. Weighted by float against the market: correlation 0.982, mean gap -1.8 points a year. Finance, property and companies whose year does not end in December (Apple, Microsoft)
   are missing from ours, so it should not be exact.
3. Against prices paid for own shares: 306 pairs, correlation 0.784, median gap 9.5 points, mean gap +3.0 points (ours includes dividends).

**Companies.** 653 (2011) to 1,477 (2022) a year. On average 48 a year were acquired during the holding year, about 2 failed or left for no clear reason, 48 left later and 21
did not report a float: about 10% have an assumed return.

**Restated numbers.** In a random sample of 120 companies, the number used differs from the first one reported by more than 1% in 5.4% (assets), 7.0% (income), 7.4% (cash flow) and
17.7% (gross profit) of company years; by more than 10% in 1.3%, 3.2%, 2.2% and 9.0%. So most, not all, of the information is what a reader had at the time.

**Test, 14 yearly results, June 2011 to June 2025, run once: all ten tries not settled.**

| Rule | Best against worst fifth | 99.5% interval | Plain 95% | Sharpe | Worst fall | Beta | Harsh for longs | Harsh for shorts | Vanished left out |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| gross profitability | 2.15% | -7.11% to 11.42% | -3.78% to 8.09% | 0.21 | 15.5% | -0.37 | -1.23% | 1.25% | 1.64% |
| health count | -1.13% | -11.44% to 9.18% | -7.73% to 5.48% | -0.10 | 47.1% | -0.50 | -4.89% | -2.31% | -1.55% |
| cash backing | 2.00% | -7.01% to 11.00% | -3.77% to 7.76% | 0.20 | 16.0% | +0.44 | -2.59% | 1.38% | 1.92% |
| net payback | 0.65% | -6.42% to 7.73% | -3.88% to 5.18% | 0.08 | 21.3% | -0.10 | -2.62% | -0.23% | 0.47% |
| **combined rank** | **3.31%** | -9.64% to 16.26% | -4.99% to 11.60% | 0.23 | 24.4% | +0.33 | -0.54% | 2.19% | 3.09% |

| Rule | Best fifth over all companies | 99.5% interval | Plain 95% | Sharpe | Harsh for longs | Costs doubled |
|---|---:|---:|---:|---:|---:|---:|
| gross profitability | 1.65% | -2.60% to 5.90% | -1.08% to 4.37% | 0.35 | -1.73% | 1.53% |
| health count | -0.87% | -5.55% to 3.82% | -3.86% to 2.13% | -0.17 | -4.62% | -1.09% |
| cash backing | 1.53% | -5.43% to 8.48% | -2.93% to 5.98% | 0.20 | -3.06% | 1.34% |
| net payback | 0.31% | -3.23% to 3.84% | -1.96% to 2.57% | 0.08 | -2.97% | 0.15% |
| **combined rank** | **1.54%** | -6.41% to 9.48% | -3.55% to 6.62% | 0.17 | -2.31% | 1.37% |

Falls are measured between Junes; within a year they were deeper.

- **The evidence is weak by construction.** For the combined rank only a true spread of 16.2 points a year, or 9.9 points over the average company, would have been found four times in five.
- **One year carries the main rule.** Best against worst: 40.2% in 2020-21, -21.9% in 2019-20, 20.2% in 2021-22. The other eleven years average 0.7%.
- **It hangs on companies that vanished.** If everything held long that left had lost half, no rule keeps a positive mean.
- **Against the market** the combined rank's best fifth earned 1.14% a year more (-9.03% to 11.31%), with more risk.

**What to do with it.** Do not trade it. Both test periods are now spent for these rules. `python3 -m quality portfolio` prints what the main rule would hold (231 companies on 29
December 2026) for following it forward on paper; its first line says it is not supported.

**Limits.** Industry codes are missing for a few funds, so some lending funds (New Mountain Finance, for example) slip into the universe; seen only in the printed portfolio and left as planned. The
returns of 10% of companies are assumed. Portfolios are assumed to trade at the end of June, on statements then at least five days old, usually about four months,, and on a float a
year old, which makes "cheap" stale. The final sale of the last holdings is not charged. Taxes are ignored.
