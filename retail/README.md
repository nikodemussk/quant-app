# Retail discounting bounded context

Tests link by link whether discounts foretell falling margins, falling profits and falling share prices of shops and consumer brands. Places no orders and shares no
code with the other contexts.

| Layer | Holds | May import |
| --- | --- | --- |
| `domain/` | quarters out of filings, shelf price measures, the rule for the list of companies, trading rules and costs, evidence | the standard library |
| `application/` | ports; the list, the panel, the study, the watch list | `domain/` |
| `adapters/` | data.sec.gov, FRED, Ken French's library, the fixed list `companies.csv` | everything above |

```bash
python3 -m retail study      # every question and the test of the trading rule
python3 -m retail watch      # companies ranked by signs of coming discounts in their latest filings
python3 -m retail coverage   # quarters found for each company
python3 -m retail choose     # the six rules on the training years
python3 -m retail list       # draws up the list again: about 1,500 requests
python3 -m unittest retail.tests.test_retail
```

Data is fetched once into `data/retail`. Plan and results: [`docs/RETAIL.md`](../docs/RETAIL.md).

**Words used here.** *Excess inventory*: inventory growth less sales growth over a year. *Shelf price*: a consumer price index of one kind of goods. *Squeeze*: shelf prices
falling against import prices. *Gross margin*: sales less the cost of the goods, as a share of sales. *Period*: observations that count as one because they share the same weather.
