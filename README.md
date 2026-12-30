# Quant App: equities market maker

C++23 market-making engine: domain-driven, hexagonal, with a single-threaded hot path. Around it: a Java warm
path (risk, accounts, audit, alerts, reports), a React console, a backtester with research tools, paper trading,
and exchange sessions that are tested against mocks only.

**There is no live trading here, and no evidence yet that the strategy makes money.** See `docs/STATISTICS.md`.

## Try it on a fresh clone

```bash
tools/demo.sh
```

Builds the engine and warm path, generates a synthetic day for eight invented symbols, opens the desk at
http://localhost:8080 and prints throwaway sign-ins (Ctrl+C stops it). Needs CMake 3.25+, a C++23 compiler, JDK 21+
and Python 3; downloads nothing. `--smoke` checks that every symbol quotes and trades, then exits. The market is
invented, so its PnL means nothing (`docs/SYNTHETIC_MARKET.md`). `run_demo.ps1` is the Windows version, not yet tested.

## Layout

```
domain/        pure C++: shared kernel, order book, L3 order store, fair value, quoter, risk, orders, position, futures contract specifications
application/   ports (C++20 concepts) and the MarketMaker use case
adapters/      inbound: itch/ (ITCH 5.0 book builder, event source, .gz reader), lobster/, cme/ (Databento DBN order-by-order files)
               outbound: ouch/ (OUCH 4.2), sim_venue/, journal/
platform/      TSC clock, SPSC ring, CPU pinning (Windows and Linux)
apps/          simulation/ (a replayed session), backtest, futures_backtest, synth (made-up futures days), mm_engine, paper_trader, bench, synth_gen, itch_extract, research/signal_research, pcap_tools/ (composition roots)
models/        fitted drift-signal models (leave-one-day-out and all-days)
warm/          the desk's warm path (Java) and console (React)
longterm/      long-term research: weather and trend rules on natural gas (Python); places no orders
rates/         Treasury curve research: trend, carry and curve-shape rules (Python); places no orders
assetbacked/   what auto loan and credit card ABS are worth, and what losses they survive (Python); places no orders
mbs/           agency MBS: model value, rate risk and Treasury hedge (Python); places no orders
shopwatch/     online shop prices: how much and how long a company's goods are discounted (Python); places no orders
statements/    a company's situation from its SEC filings, graded, with warnings (Python); says nothing about share prices
retail/        do discounts foretell falling margins, profits and share prices of shops? (Python); places no orders
quality/       do good financial statements earn money? evidence and a labelled paper portfolio (Python); places no orders
etf/           ETF lead-lag research (Python, fast evaluator in apps/etf_quotes); places no orders
tests/         unit, recovery and connectivity tests, fault injection, browser test, fuzz/, golden/golden_replay + recorded journal hashes
tools/         verify_backtest.py (independent PnL check), check_domain_purity.py (which layer may use which),
               fill_attribution.py, fill_state_markouts.py (markout by book state), compare_variants.py,
               profit_levers.py (what better fees, speed or size would be worth; docs/PROFIT_LEVERS.md),
               cv_signal.py (leave-one-day-out grid), nested_symbol_select.py (per-name selection)
docs/          ARCHITECTURE.md: contexts, layers and rules. BACKTEST_RESULTS.md: every result so far, with method and caveats
bin/windows/   prebuilt backtest.exe, bench.exe, signal_research.exe, synth_gen.exe for this PC (Kaby Lake, AVX2)
bin/linux/     static Linux builds (WSL), backtest with gzip support
```

## Run it without building

From `D:\Quant App` in PowerShell:

```powershell
.\bin\windows\synth_gen.exe data\synthetic 42 15                  # synthetic test day (LOBSTER + ITCH)
.\bin\windows\bench.exe data\synthetic\SYNTH_ITCH50.bin SYNTH --cpu 2
.\bin\windows\backtest.exe --dir data\lobster --out results --sweep-latency 0,50,500,5000,35000
python tools\verify_backtest.py results\AAPL_lat50us
```

Real data: Nasdaq's free TotalView-ITCH sample days (https://emi.nasdaq.com/ITCH/Nasdaq%20ITCH/).
One pass over a full day backtests every symbol and latency at once:

```bash
# WSL / Linux build reads the .gz directly
bin/linux/backtest --itch data/itch/07302019.NASDAQ_ITCH50.gz --symbols AAPL,MSFT,INTC,CSCO,AMD,QQQ \
    --sweep-latency 0,50,500,5000,35000 --out results/itch --subset-dir data/itch/subsets
```

`--subset-dir` also writes each symbol's messages to a small ITCH file, so later runs skip the full day.
To split a day where a command can only run for a few minutes, use the resumable extractor; it checkpoints
and exits with code 2, and the same command continues where it stopped (0 = finished):

```bash
bin/linux/itch_extract data/itch/01302019.NASDAQ_ITCH50.gz data/itch/subsets/20190130 AAPL,MSFT,INTC,CSCO,AMD,QQQ --budget-s 150
```
The Windows build has no zlib: decompress with 7-Zip first, or pass the subset files. LOBSTER
files work too (`--dir data\lobster`). For benchmark runs: mains power,
High Performance power plan, maximum processor state 99% (Turbo off) so the clock stays fixed.

## Run the desk (phase 4: engine, warm path, console)

```powershell
.\run_desk.cmd                              # Windows: replays 30 Jan 2019 for INTC CSCO AMD QQQ at 60x, opens the console
.\run_desk.cmd -Day 20191230 -Speed 10       # another day, slower
# run_desk.cmd runs run_desk.ps1 with -ExecutionPolicy Bypass for that one process, so the PC's script policy is untouched
```

The script starts three things:

1. `bin\windows\mm_engine.exe` replays the recorded day through the market maker and simulated venue.
2. `bin\warm\quant-warm.jar` runs the warm path; it needs JDK 21+ on the PATH.
3. The console opens at http://localhost:8080.

The console asks you to sign in. Create at least two people, because raising a limit needs a second one; it asks for
the password (12 characters or more) and stores only a salted hash in `data/auth/users.json`:

```bash
java -cp bin/warm/quant-warm.jar com.quantapp.warm.auth.UserAdmin add NAME --role trader
```

Roles are `viewer`, `trader` and `approver`. Give each person one account: two accounts defeat the second-person rule.
From the console you can:

- **Kill switch and re-arm:** anyone signed in can trip the kill switch. Re-arming needs a trader or approver and a reason.
- **Per symbol:** turn quoting on or off, or flatten the position.
- **Parameters:** edit the strategy and risk parameters per symbol. Raising a limit creates a proposal that a second person has to approve (four eyes).
- **Backtests, Session replay, Report, Alerts:** compare runs under `results/`, step through a recorded session, read the
  day's summary (kept in `data/sessions/`), and see alert status.
- **Audit log:** append-only and hash-chained. The console shows whether the chain still verifies.

The warm path also does three things on its own:

- rebuilds positions and PnL from the fills and reconciles them with the engine (the Check column);
- watches firm-wide gross and net exposure, drawdown and reject rate, and trips the kill switch itself if a limit is crossed;
- writes quotes, fills and events to QuestDB (`-TickStore questdb`) or to `data\tickstore\*.ilp`.

The engine and the warm path talk through two memory-mapped rings in `run\`, and either can be restarted alone.

- **Watchdog.** The engine needs the warm path. If it dies, every quote is pulled within `--warm-timeout-ms` (default
  2000) and a person must re-arm. `--no-warm 1` runs the engine alone.
- **Crash recovery.** Start a crashed engine again with the same options: it rebuilds its books from
  `run/engine.journal` and starts killed. `--new-session 1` ignores an unfinished journal (the desk scripts pass it).
- **A killed engine sends nothing by itself,** not even the 15:59:30 flatten, so a position can stay open overnight unless
  someone flattens it or re-arms. `--flatten-when-killed 1` restores the old behaviour. See `docs/RECOVERY.md`.
- **Alerts** (webhook or ntfy) are off until you copy `warm/config/alerts.example.properties` to `data/alerts.properties`
  and pass `--alerts data/alerts.properties` to the warm path.

HTTP API: `docs/API.md`.

Building the warm path from source: `warm\build.sh` (JDK only, no Gradle) and `cd warm\console && npm ci && npm run build`. `docs/adr/0001-...md` explains why there are no Maven dependencies yet.

## Information layer (filings, halts, news, calendar)

The warm path ingests free public information and turns it into an **event overlay** per symbol:
paused (no quotes), caution (half size, one tick back), or normal. It is defensive, the way market makers use
news: information that is public but not yet in the price is a reason to stop quoting cheaply, not a signal to bet on.

| Source | What | Needs |
| --- | --- | --- |
| `sec-edgar` | every filing by the companies quoted, with acceptance time; 8-Ks with price-moving items pause the name | `-SecUserAgent "Your Name you@example.com"` (the SEC requires it; off without it) |
| `nasdaq-halts` | trading halts and resumptions, all US listings | internet |
| `gdelt-news` | headlines mentioning each company (phrases in `warm\config\news_queries.csv`), scored with a finance word list | internet |
| feeds in `warm\config\feeds.csv` | any RSS/Atom feed; ships with the Fed's press releases | internet |
| `calendar` | scheduled events you maintain in `warm\config\calendar.csv` (FOMC, CPI, earnings times) | nothing |
| `replay-calendar` | scheduled events of the recorded days (`replay_events.csv`), on the replayed clock | nothing |

| social: Reddit, X, Threads, Instagram, Facebook Pages, Bluesky, Mastodon, YouTube | how often each company is mentioned; an unusual burst means caution, never a direction | your own keys, see below |

**Social sources** are off until you configure them. Copy `warm/config/social.example.properties` to `data/social.properties` and
pass `--social data/social.properties`, or set `QA_SOCIAL_…` variables. Only the platforms' official APIs are used. Reddit needs an
approved application, X charges per request, Instagram allows 30 hashtags a week, and Facebook has no public search, only named Pages.
Post texts are not stored. The adapters were tested on sample answers, not against the live services.

- **Rules** (`EventRules.java`): halt = paused until it resumes; hot 8-K = paused 3 min then caution;
  material filing or headline = caution; four headlines in ten minutes = caution; central-bank release = caution
  for all; calendar events use the level and window in the file. Items older than five minutes open nothing.
- **Acting mode.** In a replay only the replay calendar acts (`-IngestAct replay`, the default): today's news
  says nothing about a 2019 tape, so live feeds are shown on the console's *News & events* tab but not acted on.
  `-IngestAct live` makes every source act, for paper or live trading.
- **Control.** The overlay goes through the control plane as operator `events` and is in the audit log. That
  operator can set overlays and nothing else; a person can pause, caution or clear by hand from the console.
- **Storage.** Every event is appended to `data\events\YYYY-MM-DD.jsonl` and to the tick store.
- **Check the feeds on this PC** (they could not be reached from where this was built, so the parsers are
  tested on recorded samples only):

```powershell
java -cp bin\warm\quant-warm.jar com.quantapp.warm.app.IngestCheck --sec-user-agent "Your Name you@example.com"
```

An optional fair-value bias from headline sentiment exists (`--news-bias-ticks`), is off, and is unvalidated.

## Tests and CI

`tools/ci.sh` runs the whole gate (the same steps as `.github/workflows/ci.yml`):

1. Release build, unit, crash-recovery and connectivity tests, randomised order-session faults, and the statistics tools.
2. Hexagon rule: `domain/` and `application/` include no OS, socket or venue header.
3. GCC ASan + UBSan build: unit tests again, then `itch_fuzz`. The fuzzer feeds structured, mutated-real and random ITCH messages through the decoder, the book, the market maker and the simulated venue. After every message it checks that events and level deltas agree, and that each level equals the sum of the live orders.
4. `golden_replay`: 12 recorded sessions, each checked three ways:
   - two runs must produce byte-identical journals (determinism);
   - each journal must match its recorded hash and net PnL in `tests/golden/journal_hashes.txt`;
   - the book must equal the sum of live orders at every message.

   After an intended behaviour change, rerun with `--update 1` and review the diff.
5. pcap round trip: `itch_to_pcap` packs a day into MoldUDP64 packets with 0.1% loss and 30% duplicates. `pcap_replay` must rebuild the identical full-depth book at every checkpoint, through gap detection and rewinder recovery. Quotes are pulled while a gap is open.
6. Benchmark: clock read, SPSC ring (same core and cross-core hop) and the market-data path. Results are appended to `results/bench_history.csv`. With `QA_BENCH_GATE=1`, a run fails if a metric in `tests/bench_baseline.txt` is more than 10% worse.

7. Warm path:
   - `WarmSelfTest` (feed parsers on recorded samples, event rules, four eyes, audit tamper detection, reconciliation, aggregate risk, tick store, ring wrap);
   - the cross-language codec check between `ipc_selftest` and Java;
   - `tools/phase4_gate.py`, which drives the running stack as two operators. It checks the roadmap gate, that the kill switch cancels every resting order, and then re-arming, approvals, engine-side validation, the risk layer's own kill, the audit chain and reconciliation (including an event pause and the FOMC window on the replayed day).

   - `tests/fault_injection.py`, which kills the real processes at random moments, and `tests/console_e2e.cjs`, a browser test (skipped without Playwright).

Steps that need `data/itch/subsets` skip themselves when it is absent (the phase 4 gate then uses synthetic days), so hosted CI runs the rest.

```bash
bin/linux/itch_to_pcap data/itch/subsets/20190730/CSCO_ITCH50.bin csco.pcap --drop 0.001 --dup 0.3
bin/linux/pcap_replay csco.pcap data/itch/subsets/20190730/CSCO_ITCH50.bin CSCO
bin/linux/golden_replay            # from the repo root
```

## Build from source

Visual Studio 2022 (Desktop C++ workload) and CMake 3.25+:

```powershell
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release
ctest --test-dir build -C Release
```

Linux or WSL: `cmake -S . -B build -G Ninja -DCMAKE_CXX_COMPILER=clang++ && cmake --build build && ./build/domain_tests`.
Sanitizers: add `-DQA_SANITIZE=ON -DCMAKE_BUILD_TYPE=Debug`.

## Backtester options

| Flag | Default | Meaning |
| --- | --- | --- |
| `--dir` | `data/lobster` | folder searched for `*_message_N.csv` / `*_orderbook_N.csv` pairs |
| `--latency-us` | 50 | decision to order live at the venue, including feed delay |
| `--sweep-latency` | none | comma list of latencies to run, e.g. `0,50,500,5000,35000` |
| `--gamma`, `--k`, `--tau` | 0.05, 300, 30 | Avellaneda–Stoikov risk aversion, arrival decay (per USD), horizon (s) |
| `--skew-ticks` | 3 | linear inventory skew at maximum position |
| `--qty`, `--max-pos` | 200, 2000 | quote size and position limit (shares) |
| `--rebate`, `--take-fee` | 0.0020, 0.0030 | USD per share; assumptions, not a fee schedule |
| `--sec-fee-per-million`, `--taf-per-share` | 20.60, 0.000195 | SEC Section 31 and FINRA TAF, charged on every sale |
| `--impact-half-life-s` | 0 (off) | market-impact model: size our fills displaced stays ahead of our later quotes, decaying with this half-life |
| `--join-only` | 1 | R1: never quote better than the best price other traders show |
| `--pull-imbalance` | 2 (off) | R2: no quote on a side whose queue imbalance is below −x (0.5 was the default before round 5) |
| `--max-spread-ticks` | off | R3: quote only while the spread is at most N ticks |
| `--toxicity`, `--tox-window`, `--tox-pause-s` | 0, 100, 300 | pause a name whose recent fills lose money after the rebate |
| `--requote-ticks` | 1 | keep a resting quote unless the target moves this many ticks |
| `--start`, `--stop` | 09:31, 15:59 | quoting window (New York time); flat 30 s after the stop |
| `--queue-model` | fifo | `fifo`: exact queue position from order ids (ITCH); `prorata`: the old estimate |
| `--signal-model` | off | drift model file from `signal_research`; fair value becomes mid + prediction |
| `--edge-gate`, `--min-edge-ticks` | 0, 0 | R4: quote a side only if edge vs reservation price + rebate ≥ N ticks |
| `--min-level-qty`, `--thin-step-back`, `--thin-exempt-reducing` | 0, 1, 1 | R5: thin-touch rule (off) |
| `--queue-hold`, `--queue-hold-margin`, `--queue-max-behind`, `--queue-adverse-ticks` | 0, 0, 3, 0.5 | keep an order when its queue place looks worth more than re-pricing; lost money in synthetic tests |
| `--queue-max-loss` | off | pull a side whose expected loss exceeds N ticks |
| `--fee-mode`, `--rebate-weight` | off, 1 | `sale` or `opening`: quotes cover sale fees and give back the rebate |
| `--tape-rebates`, `--tapes` | off | maker rebate for tapes A,B,C and the symbol list (`tools/tapes.csv`) |
| `--select-max-price`, `--max-pos-usd`, `--stop-loss-usd` | 0 (off) | round 8: highest share price to quote, position limit in money, daily loss at which a name only unwinds |
| `--select`, `--hedge SYM`, `--auction` | off | live symbol selection, index hedge, closing-auction unwind; none improved net PnL on held-out synthetic days |

The last six rows are experiments: see `docs/QUOTING_EXPERIMENTS.md`, `docs/PORTFOLIO_EXPERIMENTS.md` and `docs/ROUND8.md`.

Recommended run (round 7): the 45 names in `tools/desk_symbols.txt` with the defaults, plus `--impact-half-life-s 60`
for a conservative figure. See docs/BACKTEST_RESULTS.md and the break-even calculator in `tools/calculator/index.html`.

Signal research: `signal_research --root data/itch/subsets --days 20190730,20190130,20191230 --out models`
(expects one folder per day holding `<SYM>_ITCH50.bin` subsets; prints leave-one-day-out R² and writes models).

## Statistics

```bash
python3 tools/uncertainty.py results/DAY1 results/DAY2
```
```bash
python3 tools/stress_grid.py --data data/itch/subsets/DAY --verify 1
```
```bash
python3 tools/pnl_attribution.py results/DAY
```
```bash
python3 tools/fresh_day.py data/itch/subsets/YYYYMMDD
```

Error bars, break-even grid, PnL breakdown, and one frozen-configuration run per unseen day. See `docs/STATISTICS.md`.
Unseen days: 2019 to 2021 (7 days) mean $1,177 a day, not settled; December 2025 (8 days) mean -$30,290 a day, refuted.
Do not trade that configuration (round 7, `docs/FRESH_DAYS.md`). Its successor, round 8, earned a simulated $2,029 a day on
three unseen days of 2026 (95% $760 to $3,297), nearly all of it exchange rebate: promising, thin, not ready for real money (`docs/ROUND8.md`).

## Treasury and mortgage futures

```bash
./build/synth_futures day.dbn --futures ZNH6        # a made-up day to try it on
./build/futures_backtest --dbn day.dbn --futures ZNH6
```
Replays a Databento `mbo` file for ZT, ZF, ZN, TN, ZB, UB or a UMBS TBA contract through the same market maker. Tested on made-up data
only: no result on real futures data exists, so nothing is known about its profit. Formats, fees and what is unverified: `docs/FUTURES.md`.

## Long-term research

```bash
python3 -m longterm test
```
A weather rule for natural gas, chosen on 1997 to 2010 and tested once on 2011 to 2024: 0.06% a year, 95% -3.72% to 3.83%. No edge;
do not trade it. Method and data sources: `docs/LONG_TERM.md`.

```bash
python3 -m rates test
```
Treasury curve rules, one of eight chosen on 1987 to 2009 (63-day trend) and tested once on 2010 to 2026: 3.14% a year after costs,
95% -1.54% to 7.82%. Not settled; do not trade it. Method: `docs/RATES.md`.

```bash
python3 -m assetbacked value
```
Values example auto loan and card deals under loss scenarios. The deals and most inputs are assumed, and there are no free ABS prices, so
nothing here tests a profit. Method, sources and the charge-off study: `docs/ABS.md`.

```bash
python3 -m mbs hedge
```
Model value and Treasury hedge of a mortgage pass-through. Prepayments, volatility and spread are assumed, and no mortgage price is used, so
nothing here tests a profit. On real rates, a 10-year hedge removed 64% to 73% of mortgage rate variance in 2015 to 2026: `docs/MBS.md`.

```bash
python3 -m shopwatch check
```
Collects shop prices through official APIs (your own keys) or pages whose terms and robots.txt allow it, and flags persistent discounting.
Never run against a real shop, and no claim that the signal makes money: `docs/SHOPWATCH.md`.

```bash
python3 -m statements analyse TGT
python3 -m statements compare TGT WMT COST
```
A company's situation from its SEC filings: figures, scores, strengths and warnings, each with the filing it comes from, as known on any past
day (`--as-of`). Warnings are common at healthy companies too, so they are a reason to read the filing, not a forecast: `docs/STATEMENTS.md`.

```bash
python3 -m retail study
python3 -m retail watch
```
Ten points more inventory growth than sales growth are followed by 0.8 points less gross margin next quarter (128 companies, 2012 to 2026).
Share prices fall with margins in the same year, but no later reaction was found, and the one rule tested on industries lost 3.2% a year
(95% -5.95% to -0.51%): refuted. `docs/RETAIL.md`.

```bash
python3 -m quality portfolio
```
Buying companies with good statements against bad ones: not settled in either test. Published portfolios, 2015 to 2026: -0.80% a year (97.5%
-6.22% to 4.62%). Own scores on SEC data, 2011 to 2025: 3.31% (99.5% -9.64% to 16.26%). Do not trade it: `docs/QUALITY.md`.

```bash
python3 -m etf run --data data/itch/subsets --binary build/etf_quotes --cache /tmp/etf
```
Taking the lagging quote of a related ETF: -$2,062 a day on the 13 later days at 50 µs (95% -$2,642 to -$1,481), refuted at every latency
tested. The lag is real but smaller than spread and fees. Method: `docs/ETF.md`.

## Paper trading and exchange sessions (Linux/WSL)

`paper_trader` runs the market maker on a MoldUDP64 feed against the simulated venue and pulls its quotes on gaps or
silence. An OUCH 4.2/SoupBinTCP client reconciles with the exchange after every disconnect. Order entry is loopback
only and no flag enables real trading; the message layouts still need checking against the exchange's own documents.
See `docs/CONNECTIVITY.md`.

**FIX 5.0 SP2 order entry** (`adapters/fix/`): the market maker can trade over a FIXT.1.1 session with durable sequence
numbers and order recovery after a disconnect or crash. Loopback only; reaching a venue needs a TLS terminator. Tested
against a mock venue and QuickFIX, not certified by any venue. Try it with `fix_acceptor` and `fix_client`; see
`docs/FIX.md`.

## Formal verification

TLA+ models of order flow, rings, crash recovery and the watchdog, Lean proofs of the books and price conversions, and a program that ties both to
the C++ code: `python3 formal/check.py`. They found that our own buy and sell can meet and that a replace can pass the position limit:
both are fixed in the
engine and the paper trader, and the backtest takes `--count-in-flight 1` to match them. Other gaps are still open. Findings, an eval with planted bugs, and TLA+ against Lean: `docs/FORMAL.md`.

## Fill model and its limits

Our order joins the back of its price level. Because ITCH carries order ids, the simulator knows exactly which
orders were ahead of us; only their cancels and executions move us forward, and an execution of an order that
joined after us fills us (FIFO). Aggressors that trade through our price fill us, and so do incoming
orders on the other side that cross us. (`--queue-model prorata` restores the older pro-rata estimate.) Market impact of our own fills
is modelled only with `--impact-half-life-s` (off by default). Not modelled: hidden-order priority subtleties and
fee tiers (the calculator covers tiers). Expect live results
to be worse than replay.
