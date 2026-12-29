# Financial statement quality bounded context

Tests whether owning companies with good statements (profitable, cash-generating, conservatively financed, cheap) against those with bad ones is worth it after costs. Decides
once a year, places no orders, and shares no code with other contexts.

| Layer | Holds | May import |
| --- | --- | --- |
| `domain/` | scores and ranks, approximate returns and assumptions for vanished companies, why a company left, holdings and costs, rules on published sorts, evidence | the standard library |
| `application/` | ports; `history` (published portfolios), `companies` (single companies) | `domain/` |
| `adapters/` | Ken French's library, the SEC's frames and lists of filings, one polite cached download | everything above |

```bash
python3 -m quality history-choose   # Test 1, training years
python3 -m quality history-test     # Test 1, test years
python3 -m quality check            # Test 2: are the approximate returns any good?
python3 -m quality restated         # Test 2: how often did a later report change a number?
python3 -m quality test             # Test 2: the five rules
python3 -m quality portfolio        # today's paper portfolio, with its verdict first
python3 -m unittest quality.tests.test_quality
```

Data is fetched once into `data/quality` (the first run takes about half an hour, at most 2.5 requests a second). Plan and results: [`docs/QUALITY.md`](../docs/QUALITY.md).

**Words used here.** *Float*: market value of the shares held by outsiders. *Formation*: the end of June, when a portfolio is chosen. *Fifth*: the best or worst 20% of companies by a
score. *Accruals*: income that has not arrived as cash. *Leg*: the long or the short half. *Vanished*: no longer listed when the return should be measured.
