# Backtest results: Nasdaq TotalView-ITCH sample days

> **Withdrawn on 30 December 2026.** The dollar results below came from a simulator that gave fills a plain order of ours could not have had. Corrected, the desk loses
> money on every recorded day: [FILL_ERROR.md](FILL_ERROR.md). Kept as a record.

## Round 7 (14 Nov 2026): market impact, regulatory fees, and a correction

**Correction to every earlier round.** Rounds 1 to 6 left out two fees every US seller pays: the SEC
Section 31 fee ($20.60 per $1m sold) and the FINRA trading activity fee ($0.000195 per share sold). On the
51 names the desk sold $464m of stock over the three days, so these come to about $9,560 and $975: roughly
half of the $21,759 reported in round 6. The engine, the backtester and the Java position keeper now charge
both on every sale (`--sec-fee-per-million`, `--taf-per-share`), and the golden journals were re-recorded.

Earlier rounds also assumed a flat 0.20¢ maker rebate. Nasdaq's published default for a firm with no volume
tier is 0.18¢ on Tape A and B and 0.13¢ on Tape C; the desk adds about 0.015% of consolidated volume, far
below the 0.10% the first tier needs.

### Market-impact model

New in the simulated venue (`--impact-half-life-s`, 0 = off). When we are filled because an order that joined
the queue behind us was executed, in the real market that order would still be resting. The model keeps the
displaced size at the level, ahead of our later quotes, so the next aggressors must consume it first. It decays
with the half-life and is cleared when the market trades through the level. The half-life is an assumption.

| 3 days, net PnL after regulatory fees | No impact | 60 s half-life | 10 min half-life |
| --- | --- | --- | --- |
| All 51 names, 0.20¢ flat rebate | $11,221 | $9,624 | $8,491 |
| All 51 names, Nasdaq default rebate | $7,586 | $6,132 | $5,045 |
| **Desk list (45 names), 0.20¢ flat** | $15,189 | $13,777 | $12,852 |
| **Desk list (45 names), Nasdaq default** | $12,628 | **$11,331** | $10,444 |

Impact costs 10% to 15% of the pre-fee result (51 names, before regulatory fees: $21,759, $19,678, $18,408).
Regulatory fees under impact are scaled by filled volume rather than re-run per fill.

### Desk list: 45 names

SPY, TQQQ, MU, XOM, XLP and TLT lose money once sales are charged (SPY alone about $3,300 at the default
rebate: high price, so the per-dollar fee outweighs a per-share rebate) and are no longer quoted by default.
This selection used the same three days it is scored on, so the desk-list rows are in-sample. The honest
central estimate is the bold cell: about **$3,800 a day** before fixed costs, and lower live.

### Calculator

`tools/calculator/index.html` (also published as the "Desk break-even calculator" artifact) recomputes all of
this for any rebate per tape, fee rates, clearing cost, fixed costs and live haircut, with a per-name table.

### Fresh days

Since run on seven unseen days from 2019 to 2021: mean $1,177 a day, 95% interval -$888 to $3,242, so the edge is not settled and the
$3,777 a day found here was too high. On eight days of December 2025 it lost $30,290 a day on average, every day: the edge does not
carry over. See [FRESH_DAYS.md](FRESH_DAYS.md).

## Round 6 (14 Nov 2026): what did not work, and 35 more names

Same three days, 50 µs, FIFO venue, round-5 settings. New this round: a portfolio backtest
(`backtest --portfolio DIR`) that replays every name together, merged by exchange timestamp, so cross-asset
ideas can be tested the way a live engine would see them.

### Tested and rejected (code kept, switched off)

All figures are edge (10 s markout + fees) over three days on the 16 round-5 names; the baseline is $8,241.

| Idea | Best variant | Verdict |
| --- | --- | --- |
| Lead-lag: shift each name's fair value by beta x the recent move of SPY or QQQ, less its own move (24 variants) | $7,051 | Worse in every variant, and worse the more weight it gets |
| Lead-lag used only to pull the threatened side (18 variants) | $7,246 | Worse in every variant |
| Portfolio skew: every name leans against the book's net beta exposure (3 strengths) | $7,765 | Worse; trades more for less |
| Later start (09:35, 09:45, 10:00) or earlier stop (15:50, 15:30) | $8,170 | No better |

Leave-one-day-out selection picked the baseline on every day. With round 4's order-book signal, that is three
families of prediction that fail the same way: in one-tick names the profit is the queue position, and every
rule that moves or cancels a quote on a forecast gives up more queue position than the forecast is worth.
In this simulation, at these latencies, with these inputs. A real desk leads with index futures, which lead
the ETFs used here; that data is not free, so the question stays open for futures.

### Adopted: a wider universe

44 more liquid names were chosen before any result was seen, extracted from the same three files, and run with
the unchanged round-5 settings.

| 44 new names, net PnL | 30 Jul | 30 Jan | 30 Dec | 3 days | Without rebate |
| --- | --- | --- | --- | --- | --- |
| All 44 | $2,131 | $2,965 | $3,980 | $9,076 | −$5,297 |
| **Out of sample** (each day quotes only names that made edge on the other two days: 32 to 36 names) | $3,616 | $3,574 | $5,301 | **$12,491** | +$2,856 |

- The names dropped were the same ones almost every time: GILD, QCOM, WBA, ATVI, MRK, DAL, KHC, AAL, which
  trade wider than one tick. The rule from round 4 holds: one-tick names pay, wider names lose.
- **One outlier:** NIO made $1,957 on 30 Dec, a day it rose about 50%. Without it the out-of-sample figure is about $10,500.
- Under the same selection, the old settings (size 100, limit 1,000, R2 on) made $7,171: the round-5 settings
  win on unseen names again.

**The desk is now 51 names**: the 16 from round 5 plus the 35 with positive three-day edge. Out-of-sample
net over the three days is about **$20,300** ($7,850 on the 16 plus $12,491 here), against $7,850 before this
round. The desk list itself was fixed using all three days, so the two unseen days remain the real test.

Caveats are unchanged and still matter: three days; profit depends on the assumed 0.20¢ rebate (the 51 names are
about break-even without it); no market impact; more names means more gross exposure (firm limits are now
$8m gross, $3m net, $7,500 drawdown stop).

### Information layer and event overlay

Built this round (see README): filings, halts, news and scheduled events are ingested and can pause or
de-risk a name. **It is not in any PnL number above and has not been validated as a strategy**: three days
contain one scheduled macro event (the FOMC statement on 30 Jan 2019) and no halts in our names, which is
no sample at all. It is a risk control, the same way the kill switch is.

---

## Round 5 (13 Nov 2026): more names, bigger quotes, R2 off

Everything is at 50 µs latency, on the FIFO venue, over the same three days. Parameters were chosen
leave-one-day-out on the round-4 names (INTC, CSCO, AMD, QQQ).

The twelve new names were then used only as a test. They were picked before looking at any results: liquid
names that usually trade with a one-cent spread on Nasdaq. No parameter was tuned on them. Whether to quote
each one on a given day was decided from the other two days only.

### What changed

| | Round 4 | Round 5 | Evidence |
| --- | --- | --- | --- |
| Quote size | 100 | **200** | Better on every day. 300 and 500 were worse: fills got larger and more toxic. |
| Position limit (quoting and risk) | 1,000 | **2,000** | Better on every day. 500 was worse; 3,000 was no better. |
| R2: pull a side whose queue is thin | on (0.5) | **off** | Better on every day for one-tick names under the exact queue model. R2 was chosen under the old pro-rata model, mostly on AAPL. |
| Universe | 4 names | **16 names** | Adds SPY, PFE, T, BAC, CMCSA, TQQQ, SQQQ, MU, GE, XLF, F, SIRI. |
| Ladder (second order one tick behind) | – | built, **off** | No better than the same settings without it. The code stays for later. |
| Stickier requotes (2 or 3 ticks) | – | rejected | Much worse: a stale quote gets picked off. |

### Results

| Net PnL, 50 µs | 30 Jul | 30 Jan | 30 Dec | 3 days | ¢/share | Losing name-days |
| --- | --- | --- | --- | --- | --- | --- |
| Round 4 desk (4 names, old settings) | $461 | $1,146 | $262 | **$1,869** | 0.231 | 1 of 12 |
| 4 names, new settings | $695 | $1,782 | $816 | $3,293 | 0.191 | 1 of 12 |
| 12 new names, old settings | $1,787 | $979 | $1,172 | $3,937 | 0.225 | 5 of 36 |
| 12 new names, new settings | $2,276 | $933 | $2,149 | $5,358 | 0.155 | 7 of 36 |
| **Round 5 desk (16 names, new settings)** | **$2,971** | **$2,715** | **$2,965** | **$8,651** | 0.167 | 8 of 48 |

**Strictly out of sample: about $7,850.** That is $2,508 on the four names (settings picked each time on the
other two days) plus $5,342 on the twelve new names (settings never tuned on them; each name dropped on any
day where the other two days lost). Round 4's comparable figure was $1,761. The new settings also beat the
old ones on the twelve unseen names ($5,358 against $3,937), which is the cleanest sign they generalise.

### The catch: the rebate

The new settings trade twice the volume at a thinner edge per share, so more of the profit is rebate.

| Net PnL over 3 days, by maker rebate | 0.00¢ | 0.10¢ | 0.15¢ | 0.20¢ (assumed) | 0.25¢ | 0.30¢ |
| --- | --- | --- | --- | --- | --- | --- |
| Round 4 desk | $258 | $1,063 | $1,466 | $1,869 | $2,271 | $2,674 |
| 16 names, old settings | $724 | $3,265 | $4,535 | $5,806 | $7,076 | $8,347 |
| 16 names, new settings | −$1,668 | $3,491 | $6,071 | $8,651 | $11,231 | $13,810 |

- **The wider universe is the robust gain.** It makes money at any rebate.
- **The new settings only pay with a rebate.** They are ahead only above about 0.09¢ a share; with no rebate they lose.
- **The rebate depends on volume.** Nasdaq's rebate tiers depend on the firm's volume, so the rebate you
  actually get is a business question, not a backtest one.

If the rebate is low, go back to the old settings from the console: quote size 100, position limit 1,000,
R2 0.5 (pull imbalance). Lowering limits applies at once, without approval.

### Other limits

- **Latency.** The new settings are better at 5 to 200 µs and worse at 500 µs (round-4 names: −$42 against +$275).
- **Bigger positions.** The largest single-name position is now 1,965 shares (was 698). Firm risk defaults
  rose to match: $4m gross, $2m net, and a $5,000 drawdown stop.
- **Sample size.** Three days is still a small sample. The two unseen days (not 01302019, 07302019 or
  12302019) remain the real test, and the 16-name settings are frozen for them.

---

## Round 4 (12 Nov 2026): signal, queue model, universe

Everything below is leave-one-day-out over the three days we have (30 Jul, 30 Jan, 30 Dec 2019): any model or
choice scored on a day was fitted or picked on the other two. Six names, 50 µs unless stated. "Edge" is the
10-second markout of every fill plus fees. It leaves out inventory PnL, which over three days is mostly luck
(one variant made +$4,038 on AAPL with a −1.1¢ markout because it sat on 988 shares while the price rose).
Choices are made on edge, never on net PnL.

### 1. The signal: real, but small

`domain/pricing/signal.hpp` computes ten features. The same class runs in research and on the hot path:
- touch imbalance, and touch imbalance on one-tick spreads only
- 3-level depth imbalance
- order-flow imbalance (Cont–Kukanov–Stoikov) with 1 s and 10 s decay
- signed trade flow with 1 s and 10 s decay
- 5 s momentum
- spread
- microprice deviation

`apps/research/signal_research` samples them every 100 ms (5.3M samples) and fits ridge regressions.

| Out-of-sample R² (corr) | 30 Jul | 30 Jan | 30 Dec |
| --- | --- | --- | --- |
| 1 s, imbalance only | 3.3% (0.18) | 1.9% (0.14) | 1.4% (0.12) |
| 1 s, microprice only | 2.7% (0.17) | 1.5% (0.12) | 1.1% (0.11) |
| 1 s, all features | 3.3% (0.18) | 2.1% (0.15) | 1.7% (0.13) |
| 5 s, imbalance only | 1.5% (0.13) | 0.6% (0.08) | 0.5% (0.07) |
| 5 s, all features | 1.5% (0.12) | 0.8% (0.09) | 0.6% (0.08) |

- **Microprice is the weakest predictor here.** The engine had been using it as fair value. Plain imbalance
  beats it on every day.
- **Trade flow and OFI add a little.** On 2 of 3 days, the all-feature model is better.
- **The predicted moves are small.** When the model says ≥ +0.25 ticks, the price moves +0.3 ticks on average.

In the strategy, fair value becomes mid + prediction, with an edge gate (R4) on top. This cut losses under the
old fill model, from −$6,259 to −$3,000 edge. Under the corrected fill model (next section) it adds nothing
once the universe is right. The signal is therefore off by default. On the i7-7700HQ (2-vCPU VM, AAPL feed) it costs about 35–40 ns at
p50: 118–124 ns without it, 154–161 ns with it. The round-2 binary measured 118–137 ns in the same session, so
the new rules did not slow the default path.

### 2. The fill model was too pessimistic

The simulator used to advance our queue position pro rata on cancels. ITCH is an order-level feed, so we can do
better. The simulator now knows exactly which orders were ahead of us: those resting at our price when we
joined. Only their cancels and executions move us forward. If the engine executes an order that joined after
us, that trade would really have been ours.

Same strategy, same data; only the fill model changes (edge, 50 µs, 3 days):

| | All 6 names | 4 one-tick names |
| --- | --- | --- |
| Pro rata (old) | −$6,259 | −$521 |
| **FIFO, exact (new default)** | **−$1,736** | **+$2,130** |

Orders that join behind us cancel far more often than the pro-rata rule assumed, so we reach the front sooner.
All rounds before this one understated what a passive quote earns. Ledgers still reconcile independently
(`tools/verify_backtest.py`: MATCH). Use `--queue-model prorata` to reproduce the old numbers.

### 3. What decides a fill's outcome

`tools/fill_state_markouts.py` breaks 2.8M queue fills down by the book's state at the moment of the fill.
The cleanest separator is the size still resting at our price. It is monotonic in every name:

| Others at our level | ≤200 | ≤500 | ≤1,000 | ≤3,000 | >3,000 |
| --- | --- | --- | --- | --- | --- |
| 5 s markout, ¢/share | −0.48 | −0.43 | −0.28 | −0.12 | +0.02 |

A fill on a thin level is the level being cleared through us.

Rule R5 (`--min-level-qty`) acts on this: don't rest at a thin touch, or step back one tick. Its first result
looked like +$5,455. That came entirely from AAPL inventory luck, because R5 pulled one side and stranded the
position. With the side that reduces inventory exempt, the gain disappears. R5 stays off.

The real lesson is per name. AAPL (spread 1.5–2.6 ticks, thin touch) loses on every day under every rule.
The one-tick names win.

### 4. Result: choose the names, then quote with the existing rules

`tools/nested_symbol_select.py`: for each test day, quote a name only if its edge on the other two days was
positive. The selection picked INTC, AMD and QQQ every time, and CSCO once. It never picked AAPL or MSFT.

| Out-of-sample, 50 µs | 30 Jul | 30 Jan | 30 Dec | 3 days |
| --- | --- | --- | --- | --- |
| Net PnL | +$420 | +$1,146 | +$194 | **+$1,761** |
| Edge | +$348 | +$1,246 | +$400 | +$1,993 |
| Round 3 default, same days | −$721 | −$2,318 | −$3,540 | −$6,579 |

That is +0.23¢/share net on 774k shares. **This is the first configuration that makes money on every day.**
More elaborate per-name choices of rule (signal, R5) scored no better out of sample (+$1,485 to +$2,621, with
a different pick each day), so we keep the simple one.

Latency, four one-tick names (FIFO; universe chosen at 50 µs):

| | 5 µs | 50 µs | 200 µs | 500 µs |
| --- | --- | --- | --- | --- |
| Net, 3 days | +$2,208 | +$1,869 | +$1,253 | +$275 |
| ¢/share | +0.270 | +0.231 | +0.138 | +0.024 |

The edge is about queue position. It is worth something below ~200 µs and gone by 500 µs. Under the old fill
model, every row would be negative.

### Frozen for the next fresh days

- Engine defaults (R1 + R2, FIFO venue).
- Symbols `INTC,CSCO,AMD,QQQ`.
- Signal off, R5 off.
- `models/signal_{1s,5s}_all_days.txt` are frozen too, for a signal-on comparison.

Nothing will be changed after looking at the new days.

### Caveats

- Three days is a small sample. +$1,761 is about 2–3 days' worth of AAPL inventory noise.
- Fees are flat assumptions (0.20¢ rebate, 0.30¢ take). The four-name result is +$258 before rebates.
  **Without the rebate there is essentially no edge.**
- Our fills do not consume the historical book. Hidden and midpoint orders are only partly modelled.

---

## Round 3 (11 Nov 2026): out-of-sample days

Two days none of the choices had seen: 30 January 2019 (368M messages; Apple and AMD the day after earnings,
FOMC at 14:00) and 30 December 2019 (269M messages, holiday-week trading). Same six names, full session,
old default (no R1/R2) against the new default (R1 + R2). All 120 runs reconcile; replayed closes match the
public record (AAPL $165.29 vs $165.25 on 30 Jan, $291.51 vs $291.52 on 30 Dec).

| Net PnL, six names | 30 Jul old | 30 Jul new | 30 Jan old | 30 Jan new | 30 Dec old | 30 Dec new | 3 days old | 3 days new |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |
| 0 µs | −$1,453 | −$189 | −$8,389 | −$773 | −$10,803 | −$1,778 | −$20,645 | −$2,740 |
| 50 µs | −$2,371 | −$721 | −$11,515 | −$2,318 | −$13,296 | −$3,540 | −$27,183 | −$6,579 |
| 500 µs | −$4,431 | −$1,731 | −$16,620 | −$4,181 | −$18,502 | −$5,716 | −$39,553 | −$11,628 |
| 5 ms | −$6,282 | −$3,360 | −$20,832 | −$7,544 | −$23,021 | −$10,173 | −$50,135 | −$21,077 |
| 35 ms | −$7,658 | −$4,605 | −$21,928 | −$9,208 | −$24,869 | −$12,216 | −$54,455 | −$26,029 |

30 July counts as in-sample for the new default (its rules were chosen on that morning); 30 Jan and 30 Dec do not.

On the unseen days the new default also loses less per share, not just less in total: at 50 µs, −0.223¢ vs
−0.387¢ (30 Jan) and −0.554¢ vs −0.777¢ (30 Dec). It is still negative on every day at every latency.

| New default, 50 µs | 30 Jul | 30 Jan | 30 Dec | 3 days |
| --- | --- | --- | --- | --- |
| AAPL | −$507 | −$1,461 | −$2,978 | −$4,946 |
| MSFT | −$208 | −$498 | −$152 | −$857 |
| AMD | −$38 | −$290 | −$163 | −$492 |
| QQQ | +$49 | +$9 | −$234 | −$176 |
| INTC | −$30 | −$12 | −$15 | −$57 |
| CSCO | +$13 | −$65 | +$1 | −$51 |

AAPL is three quarters of what is left: a high-priced name with a multi-tick spread, where passive quotes are
picked off hardest. The one-tick names (INTC, CSCO) are close to break-even. Next steps, in order: decide per name
whether to quote at all (spread in ticks and queue length, measured live, not a hard-coded list), then a
short-horizon signal for skew, each tested on new sample days before adoption.

---

## Round 2 (10 Nov 2026): optimisation

### Hot path: about 2x faster, identical results

Profiled with callgrind on the real AAPL feed (1.32M messages). Changes: the feed adapter now sends level
deltas straight into the market maker's book (it kept a second book before); overflow extremes are cached so
`top()` never walks a `std::map`; the re-centre check is two integer compares; the L3 order table uses
24-byte records sized for the measured peak (33k live AAPL orders) so it fits in cache (3 MB, was 32 MB);
the duplicate ITCH book builder was removed so the benchmark measures the backtester's exact code path.
All 30 backtests are bit-identical before and after.

| Real AAPL feed, ITCH to encoded order | Median | p99 | p99.9 |
| --- | --- | --- | --- |
| i7-7700HQ, before | 192 ns | 569 ns | 1.45 µs |
| i7-7700HQ, after | 95 ns | 269 ns | 650 ns |
| Cloud Xeon VM, before | 161 ns | 449 ns | 647 ns |
| Cloud Xeon VM, after | 59–80 ns | 273–295 ns | 517–581 ns |

### Strategy: losses cut, no edge yet

Method: fill attribution on the morning (09:31–12:45) only, three rules declared up front, choice made on the
morning total at 50 µs, then the afternoon (12:45–15:59) run once as a holdout.

Morning attribution (baseline, 50 µs, 615,780 shares): quotes 2–4 ticks better than the rest of the book
lost 1.0–3.5¢/share within 10 s; trade-through fills −1.43¢; fills on a thin own-side queue −0.70¢ (−1.03¢ at
60 s); ordinary fills at the touch −0.40¢.

| Morning, 50 µs | Net | Shares | Max drawdown (sum) |
| --- | --- | --- | --- |
| Baseline | −$1,970 | 615,780 | $2,166 |
| R1 join, don't lead | −$698 | 307,626 | $1,023 |
| R2 pull on thin queue (imbalance < −0.5) | −$1,938 | 555,204 | $2,166 |
| R3 one-tick spreads only | −$621 | 184,356 | $769 |
| **R1 + R2 (chosen)** | **−$452** | 247,944 | $837 |
| R1 + R2 + R3 | −$462 | 172,022 | $634 |
| Toxicity monitor (100 fills, 5 min pause), alone | −$1,081 | 431,094 | $1,247 |
| R1 + R2 + toxicity monitor | −$477 | 217,154 | $861 |

| Afternoon holdout | Baseline | R1 + R2 |
| --- | --- | --- |
| 0 µs | −$214 | −$35 |
| 50 µs | −$421 | −$244 |
| 500 µs | −$968 | −$575 |
| 5 ms | −$1,599 | −$1,047 |
| 35 ms | −$1,836 | −$1,405 |

R1 + R2 is now the default. It beat the baseline on the holdout at every latency, but by trading less: at 50 µs
the afternoon loss per share was −0.156¢ against −0.140¢ for the baseline. It reduces risk; it does not create
an edge. Fills still lose about 0.3–0.45¢/share to adverse selection, against a 0.2¢ rebate, so profitability
needs a predictive signal or a much earlier queue position, not more filters. The toxicity monitor stays in the
code (off by default, `--toxicity 1`). Next check: a different trading day, which none of these choices have seen.

---

## Round 1 (9 Nov 2026): baseline

Data: Nasdaq's free sample day `07302019.NASDAQ_ITCH50.gz` (282.2M messages), replayed order by order.
Six names, five order latencies, one pass. Quoting 09:31–15:59, flat by 15:59:30.
Strategy: microprice fair value, Avellaneda–Stoikov spread (gamma 0.05, k 300, tau 30 s), linear inventory skew
(3 ticks at 1,000 shares), 100-share quotes, re-price on any 1-tick change (`--requote-ticks 1`).
Fees: $0.0020/share maker rebate, $0.0030/share taker fee (assumptions, not a fee schedule).
Every run reconciles: position and PnL rebuilt from the fill log match the summary (`tools/verify_backtest.py`).

## Headline

The strategy loses money after rebates at every latency. It is close to break-even at co-location latency on
one-tick names, and profitable only on QQQ (and INTC/AMD at zero latency). The loss is adverse selection:
fills are followed by a 0.4–0.5¢/share move against us within a second, more than the 0.15–0.18¢/share rebate.

| Order latency | Shares traded | Taken (crossed spread) | Gross PnL | Rebates − fees | Net PnL | 1 s markout |
| --- | --- | --- | --- | --- | --- | --- |
| 0 µs | 781,386 | 0.1% | −$3,013 | +$1,559 | −$1,453 | −0.375¢/sh |
| 50 µs (co-located) | 919,744 | 8.0% | −$3,843 | +$1,472 | −$2,371 | −0.403¢/sh |
| 500 µs | 1,113,030 | 13.3% | −$5,919 | +$1,488 | −$4,431 | −0.514¢/sh |
| 5 ms | 1,606,330 | 14.9% | −$8,296 | +$2,014 | −$6,282 | −0.516¢/sh |
| 35 ms (London to New York) | 1,911,026 | 16.9% | −$9,868 | +$2,210 | −$7,658 | −0.533¢/sh |

## Per symbol at 50 µs

| Symbol | Net PnL | Net ¢/share | Rebate ¢/share | 1 s markout ¢/share | Avg spread (ticks) | Max drawdown | Max position |
| --- | --- | --- | --- | --- | --- | --- | --- |
| QQQ | +$100.88 | +0.150 | 0.160 | −0.074 | 1.11 | $54 | 203 |
| AMD | −$73.93 | −0.083 | 0.136 | −0.211 | 1.01 | $116 | 289 |
| INTC | −$59.29 | −0.114 | 0.126 | −0.145 | 1.01 | $64 | 224 |
| MSFT | −$423.89 | −0.258 | 0.145 | −0.418 | 1.23 | $442 | 361 |
| CSCO | −$85.62 | −0.287 | 0.124 | −0.374 | 1.04 | $102 | 551 |
| AAPL | −$1,829.18 | −0.354 | 0.175 | −0.501 | 1.50 | $1,897 | 796 |

## What the numbers say

- Latency costs money in two ways: more of our orders arrive after the market has moved and cross the spread
  (0.1% of volume at 0 µs, 16.9% at 35 ms), and resting quotes are stale for longer.
- One-tick, high-volume names (QQQ, AMD, INTC) are where a passive maker has a chance; higher-priced names with
  wider spreads (AAPL, MSFT) are picked off hardest.
- Holding quotes to keep queue priority (`--requote-ticks 2`) traded 1.1–12× more volume at about the same adverse
  selection per share, so losses grew at every latency (net −$4,958 at 0 µs, −$6,065 at 50 µs). Priority only
  helps when paired with a signal for when to stay and when to leave.

## Limits

One day, six names, 2019 data: not enough to conclude anything about profitability, and enough to overfit if
parameters were tuned on it (they were not). Our fills do not move the historical book. Queue position after
cancels is estimated pro rata. Fees are flat assumptions; real Nasdaq tiers differ. Apple and AMD reported
earnings after the close that day.

## Next experiments (out-of-sample days first)

1. Queue-aware quoting: stay in the queue while the queue ahead is large relative to the level, leave when the level is thinning.
2. Short-horizon signal for skew: book imbalance and trade flow, measured by markout reduction.
3. Per-name participation: quote QQQ/AMD/INTC-type names, skip or widen on AAPL/MSFT-type names.
4. Evaluate on the other Nasdaq sample days (Jan, Mar, Aug, Oct, Dec 2019) before trusting any change.
