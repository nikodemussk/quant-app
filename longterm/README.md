# Long-term bounded context

Holds positions for weeks, decides once a week. It shares no code, orders or money with the market maker in `domain/`, which decides
in microseconds: different questions, different language, different risk.

| Layer | Holds | May import |
| --- | --- | --- |
| `domain/` | degree days, climatology, futures curve, trading rules, positions, evidence | the standard library |
| `application/` | ports and the use cases: backtest, choose, decide | `domain/` |
| `adapters/` | NOAA weather stations, EIA prices, files | everything above |

`python3 -m longterm` is the entry point; `tools/check_domain_purity.py` enforces the table. Plan and results: `docs/LONG_TERM.md`.

**Words used here.** *Demand*: heating plus cooling degree days, weighted by the people who live there. *Surprise*: demand less what is normal
for that date, judged only from earlier years. *Exposure*: position as a fraction of capital, + long. *Roll*: moving from an expiring
contract to the next.
