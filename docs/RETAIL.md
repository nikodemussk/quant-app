# Do discounts foretell falling profits and falling share prices?

Research only: it places no orders. The owner's idea: *"if a shop keeps discounting, its earnings for that quarter go down and its share price falls."* Code:
[`retail/`](../retail/README.md).

## Plan, written and committed before any result was computed

**Looked at before writing this:** file headers, dates, gaps, how many quarters each company gives, and five company quarters compared with their known published
figures (Target, Macy's, J.C. Penney, Walmart, Nike). While checking the file format, the last six months of industry returns appeared on the screen. No relation between two
quantities was computed.

### The chain, in links

| Link | Claim |
|---|---|
| 1a | when shelf prices in a category fall, gross margins of its shops and brands fall in the same quarter |
| 1b | when a company's inventory grows faster than its sales, discounts follow: gross margin and operating income fall later |
| 1c | when gross margin falls, operating income falls: at once, and for the year after |
| 2a | when shelf prices fall, shares of that industry fall against the market **afterwards**, when one can still act |
| 2b | the same for single companies, from inventory or margin |
| 2c | shares move with margins at the time, whether or not one can act |
| 3 | a simple rule earns money after costs |

### Data

| What | Source | Notes |
|---|---|---|
| Shelf prices | FRED, consumer price index, not seasonally adjusted | apparel `CPIAPPNS`, toys `CUUR0000SERE01`, household furnishings and operations `CUUR0000SAH3`, video and audio products `CUUR0000SERAC` (from December 2009), goods less food and energy `CUUR0000SACL1E`; all prices `CPIAUCNS` |
| What goods cost the shop | FRED, import price index by end use | clothing, shoes and household goods `IR400`, recreation `IR411`, household goods `IR410`, home entertainment `IR412`, consumer goods `IR4`. Quarterly until 1988 or 1993; gaps of up to two months are filled with the last value |
| Company figures | data.sec.gov, `companyfacts` | from 2009 at the earliest |
| Ends of companies | data.sec.gov, `submissions` | bankruptcy is a report 8-K with item 1.03 |
| Industry returns | Ken French's 49 industries, monthly, value-weighted, to October 2026 | `Clths`, `Toys`, `Hshld`, `Rtail`, each less the whole market |

*Not available free here:* share prices of single companies. Their place is taken by the market value of outside shareholders (`EntityPublicFloat`), printed once a
year for the last day of the second fiscal quarter. It also changes with share issues and buybacks, and leaves out dividends.

*Not adjusted* yearly changes are used because seasonal adjustment is redone every year with later data; the unadjusted consumer index is not revised. Import prices are revised for three
months after they appear, and the file holds the final version: a small look ahead in measures that use them.

### Companies: a rule that cannot favour survivors

Everybody, dead or alive, who reported at least USD 200 million of inventory at the end of the third or fourth quarter of **2011, 2015 or 2019**, and whose industry code
is clothing makers (23xx), shoes and leather (3021, 31xx), toys (3942, 3944) or shops other than food, fuel, cars, restaurants and chemists (5200, 5211, 53xx, 56xx, 57xx, 5900, 5940,
5944, 5945, 596x, 5990). A company counts only for quarters that end after its first such year. Eleven that sell mostly to firms or lend on pawns are excluded by name
(`domain/companies.py`). Of 1,495 companies checked, 134 qualify, 128 of them with usable reports: 4,968 company quarters from January 2012 to November 2026. This is more than the
40 to 80 first asked for; more companies mean less chance. 26 reported a bankruptcy at some time, among them Sears, J.C. Penney, Bed Bath & Beyond, Express, Party City, Tuesday
Morning, RadioShack, Pier 1 and Big Lots. The list is in `adapters/companies.csv`. *Weak points:* the industry code is today's or the last one, and electronic figures begin after the
2008 crisis, so Circuit City and others are missing. Small shops are missing too.

### Definitions

- **Quarter.** Each is compared with the same quarter a year before *as printed in the same report*, so an accounting change is not taken for a margin change. The fourth quarter is the year less
  nine months. Only the first report counts. A quarter is known on its filing date.
- **Excess inventory** = inventory growth less sales growth (per day) over a year, in points, cut at ±50. **Gross margin change**: over a year, in points of sales, cut at ±15. **Operating
  income change**: over a year, as % of last year's sales, cut at ±30.
- **"Next quarter"** is the yearly change of the following quarter. **"A year on"** is the change from this quarter to the same quarter next year: all of it lies ahead.
- **Shelf price change** = yearly change of the category's index less that of all prices, averaged over the three months nearest the fiscal quarter. **Squeeze**: less that of
  import prices instead.
- **Discount signal for shares** = the relative shelf price change less its own average over the last five years (at least two). Toys and televisions get cheaper every year;
  only more than the usual counts. The index for month *m* appears in the middle of *m*+1; the trade is at the end of *m*+1; the first month earned is *m*+2.
- **Market value over the next year**: from one yearly date to the next, less the median of the list that year, cut at +200%. The signal is the last quarter filed before the first date.
  **Vanished companies:** if a bankruptcy was reported within 18 months, the value change is set to -95%; a company that was taken over is left out, because its price is unknown.
  Shown next to it: both left out, and both set to -95%.

### Questions and verdicts

Each is one slope with a 95% interval. Wholly on the side the owner's sentence needs: **supported**. Wholly on the other side: **refuted**. Otherwise: **not settled**.

| No. | From | To | Sign needed |
|---|---|---|---|
| 1 | relative shelf prices | gross margin, same quarter | + |
| 2 | squeeze | gross margin, same quarter | + |
| 3 | excess inventory | gross margin, next quarter | - |
| 4 | excess inventory | gross margin, a year on | - |
| 5 | excess inventory | operating income, a year on | - |
| 6 | gross margin change | operating income, same quarter | + |
| 7 | gross margin change | operating income, a year on | + |
| 8 | discount signal | industry less market, next month | + |
| 9 | discount signal | industry less market, next three months | + |
| 10 | discount signal | industry less market, the twelve months up to and including *m* | + (the market knew first) |
| 11 | excess inventory | market value, next year | - |
| 12 | gross margin change | market value, next year | + |
| 13 | gross margin change at the later date | market value over that same year | + |

*Intervals.* Companies in one quarter are not independent, and yearly changes overlap. All cases of a quarter form one cluster, and neighbouring clusters may be related (Driscoll and Kraay): 4
quarters for 1 to 7, 12 months for 8 to 10, 1 year for 11 to 13; Student's t with periods less one. With 13 questions, one false "supported" is not surprising: intervals
that would survive 13 tries (99.6%) are given too.

*Shown without a verdict:* 1 to 7 without 2020 and 2021, up to 2017 and from 2018; 1, 3, 4, 5 comparing only companies of the same quarter; 9 for each industry, up to 2012 and from 2013; returns in
windows before and after; thirds of excess inventory with the share of margins that fell; bankruptcies by third; and the counter-cases: quarters with gross margin down a point or more
in which sales, gross profit or operating income rose.

### Trading rule

Four industries in equal parts, each against the market, decided monthly. **Six variants:** three measures, each as long and short (industry against market, or the reverse) or as avoid or
hold (industry instead of the market, or simply the market).

| Measure | Discounting means |
|---|---|
| relative price | the discount signal above is below zero |
| deeper discounts | relative shelf price change lower than three months before |
| squeeze | shelf less import price change, less its five-year average, below zero |

**Costs:** 0.10% of the amount traded on each of the two sides, so a full reversal costs 0.40%; 0.50% a year for whatever is sold short. If an index is not published (October 2025), the last signal
stays for up to three months. **Training: 1990 to 2012.** The highest Sharpe ratio wins. **Test: January 2013 to October 2026, once**, mean yearly return after costs, Newey-West with 6 months. The other five are
shown without a verdict, and the chosen one also with costs doubled and without costs. Nothing is changed afterwards.

### Known in advance

- **Not new.** That inventory growing faster than sales foretells lower earnings and returns is in the accounting literature since the 1990s (Lev and Thiagarajan 1993, Abarbanell and Bushee 1998,
  Thomas and Zhang 2002, from memory). For US retailers [Kesavan and Mani (2013)](https://pubsonline.informs.org/doi/10.1287/msom.1120.0389) found an inverted U with next year's earnings, and
  a trading profit. Company data here begin at about that time, so finding the same is partly a replication, not a discovery.
- **Industry returns are weighted by value.** Amazon, Walmart, Home Depot and Costco decide what `Rtail` does; a shop in trouble hardly moves it. A null result there says nothing about single shops.
- **An index is not a shop.** It measures the average price in all shops. One shop that discounts alone does not show.
- **Low power.** Thirteen yearly groups for 11 to 13, and about 14 test years for the rule. A true Sharpe ratio of 0.3 would most likely come out as "not settled".
- Questions 4 and 7 contain a pull back to normal: a margin that just fell partly by accident tends to rise.

## Results

Run once on 29 December 2026 after the plan was committed (`f8d144d`). 134 companies, 4,968 company quarters.

| No. | Question | Slope | 95% interval | For 13 tries | Verdict |
|---|---|---:|---:|---:|---|
| 1 | relative shelf prices -> gross margin, same quarter | +0.09 | -0.01 to 0.18 | -0.05 to 0.23 | not settled |
| 2 | squeeze -> gross margin, same quarter | +0.09 | -0.05 to 0.23 | -0.13 to 0.30 | not settled |
| 3 | **excess inventory -> gross margin, next quarter** | **-0.079** | **-0.094 to -0.065** | -0.101 to -0.058 | **supported** |
| 4 | excess inventory -> gross margin, a year on | +0.02 | -0.02 to 0.06 | -0.03 to 0.07 | not settled |
| 5 | excess inventory -> operating income, a year on | +0.02 | -0.08 to 0.13 | -0.13 to 0.18 | not settled |
| 6 | **gross margin -> operating income, same quarter** | **+1.45** | **1.19 to 1.70** | 1.06 to 1.83 | **supported** |
| 7 | gross margin -> operating income, a year on | -0.41 | -0.95 to 0.13 | -1.22 to 0.40 | not settled |
| 8 | shelf prices -> industry, next month | +0.01 | -0.11 to 0.14 | -0.17 to 0.20 | not settled |
| 9 | shelf prices -> industry, next three months | -0.01 | -0.39 to 0.38 | -0.57 to 0.56 | not settled |
| 10 | **shelf prices -> industry, the year already past** | **+1.75** | **0.58 to 2.92** | 0.02 to 3.48 | **supported** |
| 11 | excess inventory -> market value, next year | +0.04 | -0.31 to 0.39 | -0.54 to 0.62 | not settled |
| 12 | gross margin -> market value, next year | -0.21 | -2.01 to 1.59 | -3.16 to 2.74 | not settled |
| 13 | **gross margin -> market value, same year** | **+4.01** | **2.33 to 5.68** | 1.26 to 6.76 | **supported** |

Units: 1 to 7 points of sales per point; 8 to 13 % per point.

### In plain terms

- **Ten points more excess inventory are followed by 0.8 points less gross margin next quarter.** It is there in both halves, without 2020 and 2021 (-0.073), and between companies of the same quarter
  (-0.065).
- The effect does not last visibly: a year on, nothing certain is left. 2020 and 2021 decide this. Without them operating income a year on does fall, by 0.5 points per ten (-0.050, interval -0.070 to
  -0.031); that cut was planned, but it is not the verdict.
- Shelf prices of a whole category say little about the margins of its companies. What there is comes from 2020 and 2021: without them the slope is +0.02 (-0.05 to 0.10).

| Third by excess inventory | Average excess | Margin fell next quarter | Margin fell a year on | Operating income fell a year on | Bankrupt within a year |
|---|---:|---:|---:|---:|---:|
| lowest | -13.7 | 28% | 46% | 41% | 1.6% |
| middle | 0.8 | 51% | 52% | 48% | 2.3% |
| highest | 15.8 | 67% | 49% | 53% | 2.7% |

By margin change, the worst third went bankrupt within a year in 4.1% of cases, the best in 1.2%. These are counts, without an interval.

**Counter-cases.** In 1,133 company quarters gross margin was down a point or more. Of these, sales rose in 47%, gross profit in dollars rose in 24%, operating income rose in 18%, and sales and operating income
both rose in 14%. A lower margin also comes from freight, wages, currencies and the mix of goods; the filings do not say how much was discounting.

### Shares: the market is there first

| Months, counted from the month of the prices | Return less the market, % per point | 95% interval |
|---|---:|---:|
| -11 to -6 | +0.93 | 0.27 to 1.59 |
| -5 to -3 | +0.48 | 0.14 to 0.82 |
| -2 to 0 | +0.31 | -0.05 to 0.67 |
| 1 (the index is published) | +0.05 | -0.07 to 0.18 |
| 2 to 4 (one can act) | -0.01 | -0.39 to 0.38 |

When prices in a category fall unusually, its shares have *already* lagged. Once the index is out, nothing certain is left. Of the four industries none shows an effect over the next three months. From 2013 on the sign is even the wrong
way round (-0.52, interval -1.01 to -0.03). The interval of question 10 is barely above zero once 13 tries are allowed for.

For single companies it is the same. A point of margin lost goes with 4% less market value *over the same year*, but neither inventory nor margin already filed says anything certain about the
*next* year. How vanished companies are treated does not change a verdict: with both kinds left out, questions 11 and 12 give +0.05 and -0.40; with both at -95%, +0.02 and +0.02.

### Trading rule

| Rule | Training 1990 to 2012, % a year | Sharpe | Test 2013 to October 2026, % a year | Sharpe |
|---|---:|---:|---:|---:|
| relative price, long and short | -3.15 (-7.54 to 1.25) | -0.36 | -4.33 (-8.55 to -0.12) | -0.57 |
| relative price, avoid or hold | -0.82 (-2.48 to 0.85) | -0.17 | -4.57 (-8.34 to -0.81) | -0.68 |
| deeper discounts, long and short | -0.13 (-3.49 to 3.24) | -0.02 | -1.65 (-5.84 to 2.54) | -0.22 |
| **deeper discounts, avoid or hold** | **0.69 (-2.37 to 3.76)** | **0.11** | **-3.23 (-5.95 to -0.51)** | **-0.53** |
| squeeze, long and short | -2.94 (-5.93 to 0.04) | -0.41 | -6.99 (-11.52 to -2.46) | -0.87 |
| squeeze, avoid or hold | -0.72 (-3.20 to 1.76) | -0.12 | -5.91 (-10.09 to -1.72) | -0.82 |

**The chosen rule is refuted**: it lost 3.2% a year against the market, 3.8% with doubled costs, 2.6% (-5.38 to 0.12) without any. Five of six lost in training already, which was the first warning.

### Looked at afterwards, to understand it (no verdicts)

- The four industries together lagged the market by 5.3% a year from 2013 (interval -10.4 to -0.3), before costs. A rule that holds them about half the time loses about half of that, whatever its signal. So the
  loss says the signal did not help; it does not say the opposite signal would work.
- Part of question 3 is news already out: a falling margin tends to go on falling. Beyond the margin change already reported, ten points of excess inventory still take 0.4 points (-0.041, interval -0.053
  to -0.029).
- Operating income next quarter: -0.154 per point (-0.205 to -0.103). In the highest third it fell by 1.8% of sales on average, in the lowest it rose by 2.7%.
- Same year, thirds by margin change: the median company was 14% behind the list in the worst third and 19% ahead in the best. Yet a third of the worst third did better than the list.

## Answer to the owner

| Part of the sentence | Answer |
|---|---|
| "If a shop keeps discounting ..." | Inventory growing faster than sales, the usual cause of discounts, is followed by lower gross margins next quarter: **true for companies**, though the discounts themselves are not seen. With a category's price index: **not settled.** |
| "... its earnings for that quarter go down ..." | **True as a tendency.** A point of gross margin costs about 1.4 points of operating income (1.2 without 2020 and 2021), partly by arithmetic, because one contains the other. It failed in 18% of the quarters with clearly lower margins, mostly because sales grew. That the damage lasts a year is **not settled.** |
| "... and its share price falls" | **True at the time, but not as a forecast.** Values fall in the same year as margins. After prices or filings are public, no further fall could be shown: **not settled** for single companies (13 yearly groups cannot exclude a moderate effect), and a rule on industries **lost money**. |

So the reasoning is right and the market knows it. Money could only come from knowing *before* others: before the quarterly report, and before other investors who
collect the same prices.

### What the shop price collector (`shopwatch/`) would have to show beyond this

1. **Timing.** Its discount measure must be known before the quarter is reported, stored with the time of collection. Old prices filled in later prove nothing.
2. **News beyond filings.** It must foretell the gross margin of that company and quarter *better than* last quarter's margin change and excess inventory (questions 3 and "afterwards"). Those are free.
3. **More than usual.** Discount against the same weeks of last year, for the same goods. Sales in November are normal, and 14% of quarters with lower margins had both higher sales and higher operating income. It should watch volume (stock on sale, reviews, ranks) too.
4. **A surprise.** What moves shares is the gap to what analysts expect. Without expectations (not free) it has to use the return after the report itself, for which share prices of
   single companies are needed.
5. **Enough cases, planned in advance.** Twenty companies give 80 company quarters a year, but only four independent groups. Fix rule and costs first and expect years, not months,
   before a verdict. Marketplace prices (eBay, sellers on Amazon) are not the earnings of a listed shop; use the listed company's own site.

## Limits

- Market value once a year instead of share prices: no test of the days around a report. That is the test the idea needs most.
- `Rtail` is mostly Amazon, Walmart, Home Depot and Costco. Results 8 to 10 and the rule are about them, not about shops in trouble.
- Discounts themselves are never seen, only indices, inventories and margins.
- About 4% of quarters lack a gross margin because the report used an unusual line name, among them Target from spring 2020 to summer 2022, a well-known case of too much inventory in 2022.
- Import prices come in their final version; reports 8-K outside the last 1,000 filings of a company are not seen; for October 2025 no price index was published.
- 1990 to 2026 and these companies are now spent for these questions. Any new idea needs new data.
