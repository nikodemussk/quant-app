# Connectivity: paper trading and the exchange session

Linux and WSL only (POSIX sockets). **Nothing here can trade for real.** `paper_trader` contains no order-entry
code, and the OUCH client refuses every non-loopback address unless a caller passes both an allowlist entry and
`RealOrderEntry::kIUnderstandThisSendsRealOrders` in code. No program, flag or environment variable here does.

| Piece | What it does |
| --- | --- |
| `apps/paper_trader` | MoldUDP64 over UDP -> gap recovery -> market maker -> simulated venue |
| `adapters/inbound/udp_feed` | MoldUDP64 re-request client: chunks, retries, gives up after 100 tries without progress |
| `adapters/outbound/soupbintcp` | SoupBinTCP client: login, heartbeats, timeout, back-off, resume, logout |
| `adapters/outbound/ouch` | OUCH 4.2 encoders and decoder, `OrderClient` (an `OrderGateway`), `OrderTransport` |
| `apps/mock_exchange` | Loopback-only exchange: `feed` (UDP with faults) and `ouch` (TCP with faults) |

## Paper trading

```bash
build/paper_trader --listen 127.0.0.1:18160 --rewinder 127.0.0.1:18161 --session QAMOCK0001 --symbols SYNTH --out results/paper &
build/mock_exchange feed --itch data/synthetic/SYNTH_ITCH50.bin --drop 0.01 --dup 0.1 --reorder 0.01
```

Quotes are pulled when a sequence number jumps, when no valid packet arrives for `--silence-ms` (2000), and for good
if a hole cannot be filled (exit code 4). In that last case the position is **not** flattened, because the book is
unknown; the program says so. A cancel takes effect in the simulation from the moment the hole was
*noticed*, so quotes can still be hit by the messages that were missing, as they would be live.

### Measured (synthetic days, seeds 7, 8, 9; about 350,000 packets each, replayed at about 1,250x)

| Run | Result against `backtest` on the same file |
| --- | --- |
| No faults | fills identical, byte for byte, 3 of 3 days (88, 136 and 119 fills) |
| 30% of packets duplicated | identical (seed 7) |
| 1% lost, 10% duplicated, 1% reordered, 1% garbage, 5% of re-request answers lost; `--pull-on-gap 0` | identical, 3 of 3, through about 5,000 gaps a day |
| The same faults, quotes pulled (the default) | differs: net $66, $105, $86 instead of $205, $437, $534; fills 6, 16, 10 |
| Feed dead for 1.5 s | detected; no working order left; fills identical, 2 extra cancels and 2 extra orders (seed 7) |
| Loss without a re-request server | quoting stops at the first hole |

So the feed layer loses nothing, and the whole difference under faults is the cost of not quoting during gaps. That
cost is exaggerated by the replay speed: a recovery takes about 2 ms of wall time, which at 1,250x is about 2.5 s of
exchange time, 5,000 times a day. At real speed the same recoveries would add up to about 10 s a day (an
extrapolation, not measured). Reordered packets count as gaps; there is no reorder window. Synthetic data: the dollar
figures say nothing about profit.

## Exchange session

The exchange's sequenced stream is the only source of truth: position and cash are sums over its executions. After
a drop the client logs in from the next sequence it needs, and trading stays blocked until

1. the first server heartbeat, which means the exchange had nothing left to send, so the replay is complete;
2. requests still unanswered are given up. They are **never sent again**;
3. every order still open is cancelled (needed when the venue has no cancel-on-disconnect) and confirmed.

A restarted process starts at sequence 1 and rebuilds everything the same way. It halts, and needs a person, on: a
refused login (no retries: they lock accounts), a different session id, messages the exchange cannot replay, a message
it cannot decode three times running, a broken trade, or an execution larger than the order.

### Measured

`ouch_trials`, 10,000 randomised trials over real loopback TCP, half of them driven by the real `MarketMaker`: dropped
connections before, after and in the middle of a message, half-open silence, delayed, damaged and repeated messages, partial
fills, rejects, client crashes, with and without cancel-on-disconnect.

- 134,408 reconnects reconciled and 1.8 million comparisons of open orders, position and cash: no disagreement.
- 2.6 million orders, 2.1 million executions, 49,550 requests given up: no token used twice, no execution counted twice.
- The harness catches deliberate bugs: five of five were found within 60 trials (counting repeats, mishandling
  resumed messages, trading before the replay ends, leaving surviving orders, skipping a damaged message).
- It also found a real one while being written: a restarted client could reuse a token the exchange had consumed
  without mentioning it. Tokens now start from the wall clock in milliseconds, so the clock must not jump backwards
  between restarts.

## Security

- **Closed by default.** Loopback only; other market-data hosts need `--allow-hosts` with exact IPv4 addresses. No name lookups.
- **SoupBinTCP is plaintext**, password included, with no message authentication. Use it only over a private
  cross-connect or inside a VPN or TLS tunnel.
- **MoldUDP64 has no authentication.** Datagrams from any address but `--source` are dropped, but UDP sources can be forged,
  so the network has to be trusted. Pin the session with `--session`; without it the first packet decides.
- **Credentials** come from `QA_SOUP_FILE` (regular file, yours, mode 0600, not a link) or `QA_SOUP_USER` and
  `QA_SOUP_PASSWORD` (removed from the environment once read). Never from arguments, never printed.
- **Bounds.** Every length is checked before use; packets, send buffers, held messages, gap sizes and reports are capped.
- **Fuzzing.** `connectivity_fuzz` ran 150,000 iterations under ASan and UBSan without a finding, and so did 300 session trials
  and 20,000 hostile datagrams sent to a running `paper_trader`.

## Before any real use

- Message layouts were written from knowledge of the OUCH 4.2 and SoupBinTCP 3.00 specifications, which could not be
  downloaded here. The mock shares those layouts, so it cannot reveal a misreading. Check them against the
  exchange's documents and its certification environment, above all that a replace's share count includes executed shares.
- Not built: multicast joins, A/B line sockets, OUCH self-match and routing options, broken-trade reversal.

## Tests

```bash
build/connectivity_tests
build/ouch_trials --trials 1000
tests/connectivity/udp_equivalence.sh build
build-asan/connectivity_fuzz --iterations 50000
```
