# Asset-backed bounded context

What an auto loan or credit card note is worth, and how it behaves when borrowers default or repay early. Research only: ABS trade by
negotiation, so there is nothing here for the market maker to trade, and no orders are placed. It shares no code with any other context.

| Layer | Holds | May import |
| --- | --- | --- |
| `domain/` | pools, waterfall, valuation, scenarios, regression and forecast | the standard library |
| `application/` | ports and the use cases: value the example deals, run the charge-off study | `domain/` |
| `adapters/` | FRED series, files | everything above |

`python3 -m assetbacked value | assumptions | calibrate | lead | forecast`; tests: `python3 -m unittest assetbacked.tests.test_assetbacked`.
Plan, results, assumptions and what a trader would need: [`docs/ABS.md`](../docs/ABS.md).

**Words used here.** *Pool*: the loans. *Note* or *tranche*: a slice of the claims on them. *Charge-off*: a loan written off, less what is
recovered. *Overcollateral*: pool less notes. *Excess spread*: what the loans earn beyond fees, coupons and losses. *Trigger*: a loss level
that sends all spare cash to the notes. *ABS speed*: prepayments a month as a share of the original number of loans. *Break-even*: the
smallest loss that costs a tranche a dollar.
