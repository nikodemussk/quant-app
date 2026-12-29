# Treasury curve bounded context

Tests whether slow rules (trend, carry, curve shape) on 2, 5, 10 and 30-year Treasuries are worth a position. Decides once a week, places no orders, and shares no
code with `longterm/` or the market maker.

| Layer | Holds | May import |
| --- | --- | --- |
| `domain/` | the curve and par bonds, daily returns, trading rules, positions and costs, evidence | the standard library |
| `application/` | ports and the use cases: check the data, choose, test | `domain/` |
| `adapters/` | the Federal Reserve's fitted curve, FRED | everything above |

`python3 -m rates check | choose | test` (data is fetched once into `data/rates`). Tests: `python3 -m unittest rates.tests.test_rates`. Plan and results:
[`docs/RATES.md`](../docs/RATES.md).

**Words used here.** *DV01*: what a position loses when its yield rises by one basis point (0.01%). *Tenor*: a point of the curve, in years. *Carry*: coupon less
financing. *Roll*: the gain from a bond growing shorter on a rising curve; also, for futures, moving to the next contract. *Steepener*: long the short end and short the
long end with equal DV01. *Butterfly*: the middle of the curve against both wings. *Conviction*: how much of the full size a rule wants.
