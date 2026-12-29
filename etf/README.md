# ETF research bounded context

Asks whether related funds lag each other enough to pay for trading it. Simulation on recorded Nasdaq days: it places no orders and shares no
code with `longterm/`. Plan and results: `docs/ETF.md`.

| Layer | Holds | May import |
| --- | --- | --- |
| `domain/` | the pairs and settings, the trading rule and its costs, forecasts, evidence | the standard library |
| `application/` | ports; choosing on the early days and testing on the later ones | `domain/` |
| `adapters/` | runs `apps/etf_quotes`, reads its output | everything above |

The rule exists twice on purpose. `domain/lag_rule.py` is the one to read; `apps/etf_quotes/lag_rule.hpp` is fast enough for billions of
messages. The tests run both on random markets and require the same trades.

```bash
python3 -m etf run --data data/itch/subsets --binary build/etf_quotes      # some minutes; results are kept in results/etf
python3 -m etf report --data data/itch/subsets
QA_BUILD=build python3 -m unittest etf.tests.test_etf
```

**Words used here.** *Touch*: best displayed bid and ask. *Leader*, *follower*: the fund that moves first, the one expected to follow. *Gap*: the
follower's expected move less what it has done. *Window*: how far back the moves are measured. *Pull*: cancel a resting quote.
