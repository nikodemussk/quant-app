# The synthetic market

`apps/synth/synth_market.cpp` writes a whole invented trading day, one ITCH 5.0 file per symbol, so the engine,
the backtester and the console can run on a fresh clone without Nasdaq's data.

**It is not evidence of profit.** How toxic the flow is, how deep the queues are and how fast stale orders leave
are constants in the source. PnL on it measures those constants. Use it to check that software works, never to
choose a parameter or a symbol, and never quote a PnL from it.

```bash
build/synth_market --root data/demo/seed42 --seed 42          # 8 symbols, 85 MB, about 1 s
build/market_stats data/demo/seed42 ZSIDX,ZSBNK,ZSTEL,ZSCAR,ZSOIL,ZSCHP,ZSBIO,ZSNET
build/backtest --portfolio data/demo/seed42 --symbols ZSIDX,ZSBNK --out results/synth
```

`market_stats` reads any folder of `<SYM>_ITCH50.bin` files, so recorded subsets can be measured the same way.

## Model

- **Value.** Each name's latent value is beta times a shared market factor (0.9% daily volatility) plus its own
  random walk, moved every 100 ms. The index ETF ZSIDX follows the factor at once; the others follow a 2 s
  smoothed copy, and the ETF's book clears stale orders four times as fast. So the ETF leads.
- **Liquidity.** New orders join at or behind the best price the latent value allows. Each resting order has a
  constant cancel hazard, 20% of cancels being replaces, which makes queue depth stationary. Six names have a
  zero half-spread (one tick, deep queue); ZSBIO and ZSNET have a wider one.
- **Adverse selection.** Orders that value has moved through by about a third of a tick are cancelled or sniped.
  Half of market orders trade toward the latent value (85% in the two wide names); the rest are random.
- **Day.** Thin premarket from 08:00, U-shaped activity, highest volatility at the open, opening and closing
  cross prints (`Q` messages, which the engine's decoder currently ignores), a few hidden executions (`P`).
- **Deterministic.** Same seed, same bytes, on a given platform. A symbol's file does not depend on which others
  are generated.

## Measured, seed 42

Method: `market_stats` decodes the files with the engine's own ITCH adapter and order book, 09:31 to 15:59.
Spread and depth are time-weighted. Cancel/trade counts messages (partial cancels, deletes and replaces over
displayed executions). Volatility is annualised from 1-minute mid returns. "Lead 1 s" is the correlation of the
ETF's 1-second return with the name's return over the next second; "lag 1 s" is the reverse. Markout is the mid
10 s after each displayed execution against the traded price, signed for the resting side.

| Symbol | Book events | Spread, ticks | One tick, % of time | Touch depth, shares | Cancel/trade | Volume, m | Vol, %/yr | Corr 1 min | Lead 1 s | Lag 1 s | Markout 10 s, ticks |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| ZSIDX | 625325 | 1.04 | 96 | 7473 | 11.2 | 7.54 | 13 | 1.00 | 0.09 | 0.09 | -0.01 |
| ZSBNK | 353605 | 1.02 | 98 | 7699 | 14.8 | 3.15 | 18 | 0.68 | 0.10 | 0.03 | 0.09 |
| ZSTEL | 280779 | 1.03 | 97 | 6383 | 14.4 | 2.41 | 13 | 0.52 | 0.06 | 0.02 | 0.12 |
| ZSCAR | 286243 | 1.01 | 99 | 21656 | 21.6 | 1.98 | 25 | 0.46 | 0.04 | 0.01 | 0.31 |
| ZSOIL | 313254 | 1.06 | 94 | 3365 | 10.5 | 3.32 | 17 | 0.62 | 0.11 | 0.06 | -0.07 |
| ZSCHP | 416931 | 1.08 | 92 | 2805 | 8.4 | 5.23 | 28 | 0.74 | 0.19 | 0.06 | -0.26 |
| ZSBIO | 329692 | 2.31 | 16 | 438 | 6.5 | 3.49 | 25 | 0.54 | 0.17 | 0.09 | -0.27 |
| ZSNET | 397169 | 3.29 | 3 | 452 | 6.4 | 4.24 | 25 | 0.69 | 0.24 | 0.14 | -0.05 |

Messages that left the book crossed: 0

Share of volume per half hour from 09:30, %:

| Symbol | 09:30 | 10:00 | 10:30 | 11:00 | 11:30 | 12:00 | 12:30 | 13:00 | 13:30 | 14:00 | 14:30 | 15:00 | 15:30 |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| ZSIDX | 14.9 | 8.9 | 6.6 | 6.2 | 6.7 | 6.2 | 6.2 | 6.5 | 5.8 | 6.1 | 6.4 | 7.3 | 12.3 |
| ZSBNK | 14.2 | 8.0 | 7.7 | 7.0 | 6.4 | 6.1 | 6.2 | 5.7 | 6.6 | 7.1 | 5.7 | 7.1 | 12.3 |
| ZSTEL | 14.5 | 9.1 | 7.2 | 6.3 | 6.0 | 5.8 | 6.1 | 6.9 | 6.5 | 6.2 | 6.8 | 7.1 | 11.5 |
| ZSCAR | 14.3 | 8.0 | 6.8 | 6.7 | 6.5 | 5.9 | 5.8 | 6.0 | 5.5 | 7.0 | 5.4 | 8.5 | 13.7 |
| ZSOIL | 13.1 | 8.2 | 6.7 | 6.3 | 7.0 | 6.2 | 6.1 | 6.8 | 6.6 | 6.2 | 7.2 | 8.1 | 11.5 |
| ZSCHP | 13.3 | 8.1 | 7.5 | 6.4 | 6.6 | 6.5 | 6.4 | 6.2 | 6.5 | 6.5 | 6.7 | 7.7 | 11.7 |
| ZSBIO | 11.5 | 8.8 | 6.1 | 6.2 | 7.3 | 7.6 | 6.7 | 6.6 | 7.3 | 6.2 | 7.4 | 7.3 | 11.1 |
| ZSNET | 11.6 | 8.3 | 6.9 | 6.5 | 7.1 | 6.8 | 6.8 | 6.6 | 6.7 | 6.5 | 6.9 | 8.3 | 10.9 |

The ETF's lead exceeds its lag for every other name on seeds 1, 7 and 42. The sampling error of a 1-second
correlation is about 0.007 (23,000 seconds), so the small ZSCAR gap is still outside it.

## What the strategy makes on it, and why that means nothing

Default settings, 50 µs, net USD per day:

| Seed | ZSIDX | ZSBNK | ZSTEL | ZSCAR | ZSOIL | ZSCHP | ZSBIO | ZSNET | Total |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| 42 | 11 | 163 | 129 | 123 | 18 | -301 | -575 | 2299 | 1868 |
| 7 | 108 | 123 | 134 | 99 | 111 | -509 | 669 | 2867 | 3605 |
| 1 | -14 | 132 | 128 | 79 | 19 | -139 | 1477 | -619 | 1063 |

The wide names dominate and swing between large gains and losses from seed to seed. On recorded data the opposite
holds: names wider than one tick lose steadily (docs/BACKTEST_RESULTS.md, rounds 3 and 4).

## Known differences from a real market

- The three deepest names have positive resting-side markouts (+0.09 to +0.31 ticks): providers there earn part of the
  spread on average, so the fixture is kinder than the recorded one-tick names, whose 5 s markouts were near zero
  or negative at every queue size (BACKTEST_RESULTS.md, round 4).
- No order splitting, so trade signs are not autocorrelated the way real ones are; no news, halts or price gaps;
  Gaussian value moves, so no fat tails beyond those from the intraday volatility shape.
- Fewer messages (0.3 to 0.6 million per name per day) than an active real name.
- Nothing reacts to the engine's own orders.

The constants were set by hand to give plausible shapes. They were not calibrated to recorded data, because none was
available where this was built.
