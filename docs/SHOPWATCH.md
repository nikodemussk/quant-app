# Shop prices as an early hint about margins

**Status: a collector and a plan, no finding.** No price history exists here, and none of these shops can be reached from the network this was built on.
Everything was tested against local servers and hand-made fixtures only. No request has ever been sent to a real shop, and nothing here shows that the signal earns money.
Research only: it places no orders. Code: [`shopwatch/`](../shopwatch/README.md).

## Plan, written and committed before any price was collected

**Hypothesis.** When a company's goods are discounted more, and for longer, than in the same weeks of the year before, its gross margin for that quarter falls,
and the market has not fully priced this in before the report.

**Why it may be wrong.** It is a hypothesis, not an accounting identity:

- *Who pays.* A discount hurts whoever funds it. That is often the maker (markdown money, price protection, promotion allowances), even when the retailer's page shows it. The page
  does not say. So own-brand goods and goods the company resells are measured separately and never added together.
- *Third-party sellers.* When a seller on Amazon's marketplace cuts a price, Amazon still earns its fee. That cut says nothing about Amazon's goods margin.
  Offers from sellers the user has not listed as the company's own are counted and left out.
- *Volume.* A discount can sell so much more that profit rises, or clear old stock at a loss already written down in an earlier quarter.
- *Costs.* If input costs fall, prices can fall with margins intact.
- *Coverage.* Shops see the online price of a small basket: not coupons, contracts, stores, other countries or other products.
- *Others see it too.* Online price data has been sold to investors for years. Anything obvious may be in the price already.

**Unit.** One company in one fiscal quarter. Only companies entered in the basket file before the quarter began. Companies that later merge or delist stay in.

**Signal.** Mean over the quarter's days of (share of the basket discounted by 5% or more against list price) minus the same figure 364 days earlier, own-brand goods only. Only
days recorded in the hash-chained history before the report was published, and none after the quarter's end. A quarter counts if at least 70% of its days are
valid in both years and at least 70% of the basket's products are the same. The first year of every company is therefore spent on the comparison.

**Outcomes.** Primary: change in gross margin (gross profit / revenue) of that quarter against the same quarter a year before, from the company's own report. Secondary: the
share's return less the market's, from the last close before the report to the close of the second day after it, less 0.20% for buying and selling and, for shorts, borrowing cost.

**Estimate.** In each calendar quarter, the rank correlation across companies between signal and outcome, sign reversed, so that the hypothesis expects a positive number. A quarter needs at
least 20 companies. The result is the mean over quarters with a 95% t interval, widened for neighbouring quarters that resemble each other
(`verdict` in `shopwatch/domain/power.py`). Quarters are the observations, not company-quarters: companies in one quarter share the same Christmas and the same economy.

**Verdict.** Interval wholly above zero: supported. Wholly below: refuted. Otherwise: not settled. The primary outcome is judged first; the secondary one gets a
verdict only if the primary is supported, so that two outcomes do not mean two chances. One rule, one look, no tuning. Thresholds, warning rule and exclusions are the ones in this commit;
if any changes, the count starts again.

**When.** Once, after **24 calendar quarters with at least 40 companies each**, that is six years of quarters after the first year of comparison data. No look before that.

**Why so long.** Quarters needed for 80% power at the 5% level, computed by `quarters_needed`:

| True mean rank correlation | 10 companies | 20 | 40 | 80 | 160 |
|---|---:|---:|---:|---:|---:|
| 0.05 | over 200 | over 200 | 170 | 109 | 79 |
| 0.10 | 145 | 76 | 44 | 29 | 22 |
| 0.15 | 66 | 35 | 21 | 14 | 11 |
| 0.20 | 38 | 21 | 13 | 9 | 7 |
| 0.30 | 18 | 11 | 7 | 6 | 5 |

Assumed, not measured: the true correlation itself varies between quarters with a standard deviation of 0.10, and neighbouring quarters' estimates correlate by 0.20. With 0.15 and 0.40
instead, 40 companies at a correlation of 0.15 need 42 quarters, not 21; with 0.05 and none, 12. A correlation of 0.15 is a guess at a useful size. Simulating 3,000 histories with the assumed
values gave 76% power at 21 quarters and 2% false support when there is no link. More companies help more than anything else a user controls, but the spread between quarters sets a floor.
A person who watches five companies will never settle this with their own data.
