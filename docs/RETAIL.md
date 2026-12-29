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
