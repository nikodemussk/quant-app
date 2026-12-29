# Treasury and mortgage (UMBS TBA) futures

`futures_backtest` replays one CME contract's day of order-by-order data through the same market maker and simulated
venue the equity backtests use. Simulated fills only: there is no order path to CME.

**No real futures data has been run through this yet.** What exists is the machinery, tested on invented data. Nothing here
says that making markets in Treasury futures would earn or lose money.

## Run it

```bash
./build/synth_futures /tmp/zn.dbn --futures ZNH6 --price 112
```
```bash
./build/futures_backtest --dbn /tmp/zn.dbn --futures ZNH6 --out results/zn
```

With real data (Databento, dataset `GLBX.MDP3`, schema `mbo`, encoding DBN), decompress first, or pipe:

```bash
zstd -dc glbx-mdp3-20260106.mbo.dbn.zst | ./build/futures_backtest --dbn - --futures ZNH6 --out results/zn
```

| Flag | Default | Meaning |
| --- | --- | --- |
| `--dbn` | needed | DBN file, uncompressed, versions 1 to 3; `-` = standard input |
| `--futures` | needed | `ZNH6`, or `ZN` when the file holds one ZN month, or the continuous symbol the file was ordered by (`ZN.c.0`) |
| `--instrument` | from the file's symbol table | Databento instrument id |
| `--date` | from the file's start | trade date, YYYYMMDD. A trade date runs from 18:00 New York time the evening before to 17:00 |
| `--fee` | per contract, below | USD per contract and side, charged on every fill. Add your broker's commission |
| `--qty`, `--max-pos` | 1, 10 | contracts |
| `--start`, `--stop` | 08:20, 15:00 | New York time; flat 30 s after the stop |
| `--max-loss-usd` | 100 ticks on a full position | kill switch |

The quoting options of `backtest` work too. The equity-only ones (`--auction`, `--hedge`, `--portfolio`, `--tape-rebates`,
`--signal-model`) are refused.

In the output a price is the value of one contract in USD, a quantity is contracts, and "per share" means per contract. Next
to the usual files, `<symbol>_contract.json` holds the contract, the fee and counts that describe the data. Recheck a run with
`python3 tools/verify_backtest.py results/zn/ZNH6 --sec-fee-per-million 0 --taf-per-share 0`.

## How a future fits an engine made for shares

A price in the engine is a whole number of 1/10,000 USD per unit of quantity. With one contract as the unit, the price is the
full contract value: ZN at 110-165 is 110.515625 points x $1,000 = $110,515.625 = 1,105,156,250 units, and one tick is
156,250. Every tick is exact, so position, cash, fees and PnL code did not change. `domain/instruments/contract_spec.hpp`
does the conversion and refuses anything off the tick grid.

What assumed equities, and what happens now:

| Assumption | For futures |
| --- | --- |
| lot = 100 shares | 1 contract, in quoting and in risk |
| `gamma`, `k` are per USD on a one-cent tick | multiplied by $0.01 / tick value, so the policy means the same in ticks. Unscaled, ordinary volatility would have skewed ZN quotes by a couple of ticks per contract |
| order limit $500,000 | five ZN would have been refused. Now contracts are the limit, and the money limit only catches a price above 200% of par |
| kill switch at a $50,000 loss | 100 ticks on a full position |
| maker rebate, SEC and TAF fees | no rebate, a fee on every fill, no sale fees. The table's `noreb$` column equals net |
| 09:31 to 15:59 | 08:20 to 15:00. Evening hours are negative times on the engine's clock; they build the book and nothing trades |
| order ids increase with arrival | not at CME, where an order moved to the back keeps its id. The adapter gives each stay in a queue its own increasing number, so the FIFO model and the queue-value estimate both hold |
| 32-bit prices in the order store | not used; the adapter keeps its own store |
| book window of 4,096 ticks | 64 points of ZN, 16 of ZT: enough |
| `--max-pos-usd` | works, on contract value. That is not risk: $1m of ZT moves far less than $1m of UB |
| `--select` | its queue lengths were in shares, so entry and exit depth must be given |
| quotes ignore fees by default | unchanged. The fee is in the PnL, not in the quote, unless `--fee-mode sale` or `--edge-gate 1` is given |
| cancels of orders still in flight | always sent (`--strict-pull 1`); the equity default is off only to keep old journals identical |

Nothing was tuned for futures. The policy's numbers (skew, horizon, size in lots) are the equity ones carried over.

## Contracts

| Product | Point | Tick | Tick value | Matching | Fee per side |
| --- | --- | --- | --- | --- | --- |
| ZT, 2-year | $2,000 | 1/8 of 1/32 | $7.8125 | **split FIFO and pro rata** | $0.67 |
| ZF, 5-year | $1,000 | 1/4 of 1/32 | $7.8125 | FIFO | $0.67 |
| ZN, 10-year | $1,000 | 1/2 of 1/32 | $15.625 | FIFO | $0.82 |
| TN, Ultra 10-year | $1,000 | 1/2 of 1/32 | $15.625 | FIFO | $0.82 |
| ZB, bond | $1,000 | 1/32 | $31.25 | FIFO | $0.89 |
| UB, Ultra bond | $1,000 | 1/32 | $31.25 | FIFO | $0.97 |
| 20U to 70U, 30-year UMBS TBA by coupon | $1,000 | 1/4 of 1/32 | $7.8125 | FIFO | $0.72 (**unconfirmed**) |

Treasury months are March, June, September and December. TBA futures list the nearest three calendar months.

The sources were read as search results on 29 December 2026: cmegroup.com and the brokers' sites cannot be opened from where
this was built. **Check fees and matching against the exchange's current pages before relying on a result.**

- Ticks and size: [ZT](https://cmegroup.com/markets/interest-rates/us-treasury/2-year-us-treasury-note.contractSpecs.html),
  [ZN](https://cmegroup.com/trading/interest-rates/us-treasury/10-year-us-treasury-note_contractSpecs_futures.html),
  [ZF, TN, ZB (Barchart)](https://www.barchart.com/futures/contract-specifications/financials),
  [UB (Ironbeam)](https://www.ironbeam.com/knowledge-base/ultra-u-s-treasury-bond-futures-ub-contract-specifications/),
  [months, hours and face value (CME)](https://www.cmegroup.com/education/brochures-and-handbooks/about-us-treasury-futures-and-options.html).
- TBA: [tick, point and codes](https://cmegroup.com/markets/interest-rates/mortgage/tba.html),
  [FIFO, 100%](https://cftc.gov/filings/ptc/ptc101822cbotdcm002.pdf),
  [the 7% coupon](https://www.cmegroup.com/content/dam/cmegroup/market-regulation/rule-filings/2025/4/25-127.pdf).
- Matching: CME says [every Treasury future's outright but the 2-year's is 100% FIFO](https://www.cmegroup.com/education/articles-and-reports/a-users-guide-to-enhanced-3-year-us-treasury-note-futures.html).
  For the 2-year, [Almgren and Krel](https://static1.squarespace.com/static/5df018ec4c9d61288094246c/t/5e38e6af305ee54401307b9f/1754575862869/Mixed+FIFO+ProRata+Match+Algos.pdf)
  give 40% FIFO and 60% pro rata since 2013, the [CFTC (2019)](https://www.cftc.gov/sites/default/files/2019-03/Two%20Year%20Analysis_updated%20-%20ada.pdf)
  calls it partly pro rata, and [Databento](https://databento.com/blog/cme-matching-algorithms-explained) lists it under
  CME's configurable algorithm. Today's percentages: not found.
- Fees: [Interactive Brokers' list of CBOT exchange fees](https://www.interactivebrokers.com/en/accounts/fees/CBOT.php), first
  tier (not a member): ZT and ZF $0.65, ZN and TN $0.80, ZB $0.87, UB $0.95, plus $0.02 to the NFA. The ZB figure was only seen
  on a non-US version of the page. CME's own schedule could not be read. A member or a firm in an incentive programme pays less.
- TBA fee: $0.70 on Globex appears in [CME's notice of November 2022](https://www.cmegroup.com/notices/ser/2022/11/SER-9093.pdf);
  which customers it applied to, and whether it still holds, could not be confirmed.
- Not confirmed: that 08:20 to 15:00 New York time is the old pit session. It is a default, not a rule; Globex is open 23 hours.

## From records to events

`adapters/inbound/cme/mbo_events.hpp` emits what the ITCH reader emits, so the session, venue and engine run unmodified.

| Record | Becomes |
| --- | --- |
| A add | an order joins the back of its level |
| C cancel | the size goes, less what fills already took |
| M modify | smaller at the same price: keeps its place. Larger, or another price: leaves, and joins the back |
| F fill | the resting order trades, and the size leaves the book now |
| T trade | nothing itself. What it traded beyond the fills of visible orders is one hidden execution at the end of the event |
| R clear | the book empties and quoting stops until the event ends |
| N | nothing |

- **No double removal.** CME data reports an execution as a fill and again as a cancel or modify. The fill is applied and
  remembered, and the cancel or modify takes off only what goes beyond it. An execution therefore moves our simulated order
  forward once.
- **One decision per exchange event.** The engine looks at the book when the "last" flag says it is consistent. A sweep of
  three levels is one step.
- **Snapshots** set levels and never trade with our orders. Their time is when they were received, not when the orders arrived.
- **Lost packets** (the "maybe bad book" flag) stop quoting until the book is reset, which may be the rest of the day. The
  program warns.
- **Dropped and counted:** records without side, size or time, with an id already in use, or describing a level and not an
  order. An order off the tick grid ends the run with an error, because it means the wrong contract.
- DBN version 4 is refused: Databento's own library calls it unfinished.
- Trading halts are not in the `mbo` schema, so they are not seen. No records arrive during one, but a quote stays up.

## How the simulated queue misleads

- **ZT is not FIFO.** With the FIFO rule, "an order behind ours traded, so our turn has come" would fill us on nearly every
  trade, since the pro-rata part reaches orders behind us all the time. ZT therefore runs with `--queue-model prorata`: an
  estimate in which trades eat the queue in front of us first and cancels shrink it in proportion. That ignores the small
  share a pro-rata match would have given us earlier. It gives too few fills, and those it gives come when the level is
  nearly gone, so it leans pessimistic; for sizes well above one contract the error grows. It has not been checked against
  real ZT fills.
- **Implied orders** are not in order-by-order data. The real size at a price can be more than we see, and whether it
  would trade before us is not modelled. It matters most near a quarterly roll and in the back month.
- **Icebergs** look smaller than they are until they refill. Refills go to the back, as at CME.
- **Our own orders leave no trace** in a recorded market. For a few contracts in a queue of hundreds that matters little;
  for size it does (`--impact-half-life-s`).
- **TBA futures trade thinly.** The flatten sends one order, five ticks through the market. If that is not enough the day ends
  with a position, and the program says so.
- **Not modelled:** margin, daily settlement cash flows, delivery, the roll, CME messaging limits and fees.

## The synthetic day

`synth_futures` invents a market one tick wide with some 600 contracts at each price. Some traders know where the price is
going and take out the side it has left, so an order at the back of the queue is mostly filled as its level disappears. Over six
seeds the default quoter ended between -$473 and +$250 a day in ZN, -$111 on average. That shows only that the generator does not
hand out the spread. **A PnL made on it is not evidence**: change the invented rates and it goes wherever you like.

## Tests

- `futures_tests`: contract arithmetic; files written by Databento's own encoder (`tests/fixtures/make_dbn_fixtures.py`) in
  versions 1 to 3; every kind of record; a book kept separately in Python; and seven products' PnL added up from the fill
  list in ticks, equal to the engine's to the cent.
- `dbn_fuzz`: consistent, damaged and random files in random pieces, with a second book kept by the plain rules to compare.

How Databento marks real CME data (which of cancel and modify follows a partial fill, flags after a gap) is taken from its public
notes: [order tracking](https://databento.com/docs/examples/order-book/order-tracking),
[snapshots](https://databento.com/docs/standards-and-conventions/mbo-snapshot),
[flags](https://docs.rs/dbn/0.56.0/src/dbn/flags.rs.html). The adapter accepts both forms. **The first real file should be
checked by hand**: compare `traded` and `filled` in the contract file, and the book with Databento's own top-of-book data.
