# Architecture

The code follows domain-driven design inside a hexagonal (ports and adapters) layout: trading rules in the middle, everything
that touches a network, a file or a clock at the edge, and dependencies that only point inwards.
`tools/check_domain_purity.py` enforces the directions in CI, in all three languages.

## Bounded contexts

Separate programs, separate models of the world, no shared code (except that `apps/etf_quotes` reads the
tape with the engine's ITCH reader and order book). They meet only at the published messages.

| Context | Decides | Time scale | Where |
|---|---|---|---|
| **Trading engine** (C++) | what to quote, how much, when to stop | microseconds | `domain/`, `application/`, `adapters/`, `platform/` |
| **Desk supervision** (Java) | who may change what, firm-wide limits, what the news means for quoting | tenths of a second to minutes | `warm/` |
| **Long-term research** (Python) | whether a slow rule (weather, trend) is worth a position | days to months | `longterm/` |
| **Treasury curve research** (Python) | whether a slow rule (trend, carry, curve shape) on Treasuries is worth a position | weeks to months | `rates/` |
| **Asset-backed research** (Python) | what an auto loan or credit card note is worth, and what losses it survives | months to years | `assetbacked/` |
| **Agency MBS research** (Python) | what a mortgage pass-through is worth, how it moves, and what a Treasury hedge leaves over | days to months | `mbs/` |
| **Shop price watch** (Python) | whether a company's goods are discounted more, and for longer, than a year ago | days to quarters | `shopwatch/` |
| **Company statements** (Python) | what a company's own filings say about its situation, as known on a given day | quarters to years | `statements/` |
| **Retail discount research** (Python) | whether discounts foretell falling margins, profits and share prices of shops | quarters to a year | `retail/` |
| **Statement quality research** (Python) | whether owning companies with good financial statements against bad ones is worth it after costs | a year | `quality/` |
| **ETF research** (Python, fast evaluator in C++) | whether related funds lag each other enough to trade | milliseconds to a minute | `etf/`, `apps/etf_quotes/` |

- Engine and supervision share `schemas/ipc_messages.hpp`, a published language: `Wire.java` is its Java side, and a
  cross-language test checks every offset. Neither side sees the other's classes.
- `longterm/` and `rates/` place no orders. `longterm/` gives a target position for a person; `rates/` only gives evidence.
- `assetbacked/` places no orders. ABS have no public order book, so the market maker cannot trade them.
- `mbs/` places no orders and uses no mortgage prices: its values are model values.
- `etf/` is simulation only.
- `shopwatch/` places no orders. Its signal is an untested hypothesis with a pre-registered plan.
- `statements/` places no orders and says nothing about share prices.
- `retail/` places no orders; its watch list is for reading.
- `quality/` places no orders. It gives evidence and a paper portfolio labelled with its verdict.

## Inside the engine

| Layer | Contents | May depend on |
|---|---|---|
| `domain/` | order book, fair value, quoter, quote restrictions, name selection, orders, position, risk, futures contract specifications | itself |
| `application/` | the market-making and portfolio use cases, and the ports they need | `domain/` |
| `adapters/` | ITCH, CME order-by-order files (DBN), MoldUDP64, FIX, OUCH, the simulated venue, journals | the two above |
| `apps/` | programs that connect the parts. `apps/simulation/` is the replayed session several of them share | everything |
| `formal/` | models and proofs of the above, and their link to the code (`docs/FORMAL.md`). Nothing depends on it | everything |

How a quote is decided, in `application/market_maker.hpp`: estimate fair value; stop if killed, off or paused; ask the quoter;
apply the restrictions of `domain/quoting/restrictions.hpp` (each a pure function that only ever takes risk away); send orders.

## Inside the warm path

| Package | Role |
|---|---|
| `model`, `position`, `risk`, `refdata`, `report` | domain: books, limits, instruments, session statistics |
| `control` | domain: the control plane (named operators, two-person approval, audit). Its port `EngineCommands` is implemented by `ipc` |
| `ingest`, `ingest.social` | events from outside, the port `Source`, and one adapter per source; `EventRules` decides what an event means |
| `ipc`, `web`, `alert`, `session`, `tickstore`, `auth`, `backtest` | adapters. `web` sees the desk only through its port `Desk` |
| `app` | the event loop (`WarmApp`), start-up (`Bootstrap`) and the console's and report's views |

## The words, and what they mean here

| Word | Meaning |
|---|---|
| quote intent | the bid and ask the desk wants; not yet orders |
| restriction | a rule that removes, shrinks or moves back a quote |
| unwinding | only orders that reduce the position |
| overlay | what outside events impose on a name: normal, caution (half size, one tick back), paused |
| kill switch | everything pulled, and nothing sent until a named person re-arms |
| markout | what a fill was worth some seconds later |
| fresh day | recorded data no choice was ever based on; it can be used once |
| frozen | configuration and engine fixed by hash before a fresh day is opened |

## What the review of 29 Dec 2026 found and changed

Behaviour did not change: the 12 recorded journals replay byte for byte, and old and new backtester write identical files.

| Found | Now |
|---|---|
| `mm_engine`: one 504-line `main` | `Engine`, `Telemetry`, `SessionJournal`, `TradedSymbol`; `main` reads options and connects them |
| `backtest`: 147-line `main`, a global for the rebates | typed options, output and fees in files of their own, no global |
| the market maker's decision: one 109-line function mixing rules and orders | named steps; the rules moved to the domain |
| the FIX session's 110-line message handler; the paper trader's 114-line `run` | one function per phase; a `FeedReceiver` |
| warm path: packages used each other in circles (`web` and `app`, `web` and `auth`, `web` and `control`) | no circles; ports `Desk` and `EngineCommands`; JSON in its own package |
| warm path: `WarmApp` did the loop, start-up, console view and report | four classes |
| five feed adapters in one file | one file each |
| the recorded-file reader existed twice | `adapters/inbound/itch/recording.hpp` |

## Known and left alone

- `itch_extract`, the benchmarks, the FIX command-line client, several research scripts and some tests still have long, linear
  functions. They hold no trading rules.
- Some console components (`Replay.tsx`, `Explorer.tsx`, `App.tsx`) are longer than they should be.
