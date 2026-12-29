# Company statements bounded context

Reads a company's income statement, balance sheet and cash flow from its SEC filings and says in plain English what stands out. Places no orders, says nothing about share prices, and shares no code with
the other contexts.

| Layer | Holds | May import |
| --- | --- | --- |
| `domain/` | facts and what was known on a day, fiscal calendars, normalised statements, ratios, scores, warnings, the grade, accounting identities | the standard library |
| `application/` | ports and the use cases: analyse, screen, verify the table, tests on real data | `domain/` |
| `adapters/` | data.sec.gov (kept in `data/statements`), the table of companies, text and JSON | everything above |

```bash
python3 -m statements analyse TGT [--as-of 2023-05-01] [--json] [--fresh]
python3 -m statements analyse --cik 27419                  # a company that is not in the table
python3 -m statements compare TGT WMT COST
python3 -m statements screen
python3 -m statements verify | identities | replay BBBY | alarms
```

**More companies.** `adapters/companies.csv` has 84. Add your own to `data/statements/companies.csv` (columns `ticker,cik,name,group,bankrupt`), then run `verify`. Or download the SEC's `company_tickers.json`
in a browser and pass it with `--sec-file`; www.sec.gov refuses programs that give no contact address. Files are fetched once; `--fresh` asks again.

Tests: `python3 -m unittest statements.tests.test_statements`. Definitions, limits and results: [`docs/STATEMENTS.md`](../docs/STATEMENTS.md).

**Words used here.** *Line*: a row of a statement, found under one of several tags. *Fact*: one tagged number in one filing. *Trailing*: the last twelve months. *Finding*: a warning or strength, with its
numbers and filings. *Area*: growth, profit, cash, balance sheet or quality. *Healthy*: did not file for bankruptcy within 24 months.
