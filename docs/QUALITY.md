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

Not run yet.
