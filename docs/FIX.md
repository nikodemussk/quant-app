# FIX 5.0 order entry

`adapters/fix/` lets the market maker trade over FIX 5.0 SP2 (FIXT.1.1 session layer). It plugs into the same
`OrderGateway` port as the OUCH encoder and the simulated venue, so quoting, pre-trade risk and the kill switch work
as before.

**Status: tested against a mock venue and QuickFIX, not certified by any venue.** FIX is a common language, not one
protocol: every venue publishes rules of engagement that add required tags, change enumerations, limit message rates
and prescribe logon and recovery details. Each one needs its own configuration, probably some code, and the venue's
certification test before real orders are sent.

| File | Purpose |
|---|---|
| `codec.hpp` | framing, strict parser, encoder, log redaction |
| `message_store.hpp` | sequence numbers and application messages, on disk |
| `session.hpp` | FIXT.1.1 session, initiator or acceptor, no I/O of its own (`SessionIo`) |
| `order_gateway.hpp` | orders, recovery, translation to the domain's execution reports |
| `trading_loop.hpp` | connects gateway and market maker, trips the kill switch |
| `tcp.hpp`, `credentials.hpp` | loopback TCP, credentials |

## Try it

```bash
export FIX_USERNAME=demo FIX_PASSWORD=$(openssl rand -hex 12)
```
```bash
build/fix_acceptor --port 18270 --seconds 40 &
```
```bash
build/fix_client --port 18270 --store client.fixstore --seconds 20
```

The client quotes on a synthetic random-walk book; it has no market data feed. Kill it with `kill -9` and start it again:
it cancels what was left open and carries on with the right position.

## What is supported

Session: BeginString `FIXT.1.1`; DefaultApplVerID(1137) 9 (SP2) by default, 7 or 8 if configured. Both sides must
use the same value; no other version is spoken.

| Message | Sent | Received |
|---|---|---|
| Logon A | 98=0, 108, 141, 464, 553, 554, 925 | 98, 108, 1137, 141, 464 checked; 1409=1 confirms a new password |
| Heartbeat 0, TestRequest 1 | yes | yes; silence of 1.2 intervals sends a TestRequest, 2.4 disconnects |
| ResendRequest 2 | open-ended (16=0) | answered up to 20,000 messages; the same range at most 11 times in a row |
| Reject 3 | 45, 371, 372, 373 | a rejected order or request is treated as refused |
| SequenceReset 4 | gap fill | gap fill and reset; a reset starts order recovery |
| Logout 5 | yes | yes |
| NewOrderSingle D | limit, day or IOC | mock venue only |
| OrderCancelReplaceRequest G, OrderCancelRequest F | yes | mock venue only |
| OrderStatusRequest H, OrderMassStatusRequest AF (585=7) | yes | mock venue only |
| ExecutionReport 8, OrderCancelReject 9 | mock venue only | yes |
| BusinessMessageReject j | yes | yes |

Other application messages are answered with BusinessMessageReject, reason 3.

Not implemented: TLS, encryption and signatures (98≠0, 89, 93), market and stop orders, short-sale marking (a sell is always 54=2),
session schedules (the operator decides when to connect and reset), trade cancels and corrections (they stop trading,
see below), other repeating groups than the eight in `codec.hpp`, FIX 4.x, and FAST or SBE.

## Decisions worth knowing

- **An order is never sent twice.** On a ResendRequest, orders, cancels and replaces are gap-filled. Only status
  requests are resent. ClOrdIDs contain a tag made when the store file was created, so a new file cannot reuse an old id.
- **Record first.** Each message is written to the store before it is sent or acted on. That survives a killed
  process. Surviving a power cut needs `--sync yes`, which adds an fdatasync per message.
- **After every logon** the gateway asks for the status of each open order and for the venue's list. Until it has the
  answers, new orders are refused and the market maker is switched off.
- **After a restart** orders from before are cancelled, not adopted; the new market maker starts with the rebuilt position.
- **Position follows CumQty.** A repeated report changes nothing. A fill whose report was lost is booked from CumQty
  and AvgPx. Its cash is exact only if AvgPx has enough decimals (eight are read), and it is charged as a maker fill.
- **Quantities.** The domain asks for a new open size; FIX OrderQty(38) includes what has traded. The gateway sends
  CumQty plus the wanted size, so a fill that crosses the replace reduces the rest.
- **A refused cancel** is retried with growing pauses. The market maker is never told an order is gone while the venue may hold it.
- **A person is needed** when the venue reports an order we do not know, cancels or corrects a trade, contradicts
  itself, stops answering or keeps refusing. The kill switch trips, and the reason is printed. If the cause is in
  the stored messages, it is found again at the next start, and the client then refuses to run without `--clear-trouble yes`.
  Clearing changes no numbers: the position after a cancelled trade must be corrected by hand, which this version
  offers no command for.
- **Messages out of sequence** are dropped and requested again, not kept.
- **Sequence resets** are refused by default. `--reset request` sends ResetSeqNumFlag=Y at each logon, for venues that
  start every day at 1. Order recovery then relies on the status requests alone.
- **SendingTime** may be 120 seconds off; more ends the session. Keep the clock synchronised.

## Security

- **Loopback only.** The programs accept 127.x.x.x literals and refuse everything else, with no option to change it,
  because FIX logons and orders are clear text and there is no TLS here. To reach a venue, run a TLS terminator on the
  same machine, for example stunnel:

  ```ini
  [venue]
  client = yes
  accept = 127.0.0.1:18270
  connect = fix.venue.example:443
  verifyChain = yes
  checkHost = fix.venue.example
  CAfile = /etc/ssl/certs/ca-certificates.crt
  ```

  Without `verifyChain` and `checkHost`, stunnel does not check who answers. Other local users can reach the
  loopback port, so use a machine you do not share.
- **Credentials** come from `FIX_USERNAME`, `FIX_PASSWORD` and `FIX_NEW_PASSWORD`, which are removed from the
  environment once read, or from `--credentials FILE`, which must be yours with mode 0600. There is no option for a password.
  After a password change, update the source yourself.
- **Store file**: mode 0600, locked, symbolic links refused, a CRC on every record. Session messages are stored as
  numbers only, so no password gets in. Orders and fills are in it, unencrypted.
- **Logs**: 554, 925, 96 and similar fields are replaced by `***`, control characters by `?`.
- **Outgoing text** must be printable ASCII; a value with SOH or a control character makes the message fail.
- **Limits**: 8 KB a message, 256 fields, 64 group entries, 1 MB waiting to be sent, 10 s to log on, growing pauses between attempts.
- The acceptor closes the connection without a reply when the CompID or password is wrong, and stores nothing.

## Evidence

| Check | Result |
|---|---|
| `fix_tests` under ASan and UBSan | 27 tests, including 35 session scenarios with their expected replies |
| Golden messages | 8, framed separately in Python; simplefix 1.0.17 re-encodes them to the same bytes |
| `fix_trials 5000 50000` | 0 of 5,000 failed: 419,098 orders, 896,616 trades, 125,692 link faults, 20,402 crashes |
| `kill -9` over TCP, 25 times in 40 s | 798 orders, 2,407 trades, same position and cash on both sides, no id repeated |
| QuickFIX 1.16.0 as venue | same position and cash after 3 cut connections and one venue restart, 33 orders, 891 fills |
| QuickFIX 1.16.0 as client of `fix_acceptor` | the expected reply to each of 8 requests |
| `fix_fuzz 60` under ASan and UBSan | 224,431 framed messages, 560,400 session messages, no failure |

A trial compares open orders, position and cash on both sides, and again after the kill switch. To check that the
trials notice mistakes, nine bugs were put in on purpose. Four were caught by 150 trials: resending orders, believing
a refused cancel, ignoring checksums, giving up on a gap. Five were not, because another mechanism repairs
the damage or both sides still agree: counting fills instead of CumQty, no status request after a skipped order, no
recovery at logon, not recording received messages, and OrderQty without CumQty. `fix_tests` covers the first and the last
directly. The mock venue was written by the same author as the client, so shared misreadings of the
specification would not show; QuickFIX is the independent check, and it ran without a data dictionary.

After the engine began cancelling orders that are still in flight (`strict_pull`), a cancel sent behind an unanswered
replace made the gateway report "cancelled" from a state the engine forbids, which tripped the kill switch for nothing.
`StoppingWithOrdersInFlightLeavesNothingBehind` reproduces it; since the fix, 3,000 further trials on new seeds with
`strict_pull` on, 26 `kill -9` restarts and the QuickFIX checks (1.15.1) passed.

Latency per message on a shared cloud machine, 200,000 messages, no network, two runs (`fix_bench`):

| Step | p50 | p99 | p99.9 |
|---|---|---|---|
| encode NewOrderSingle | 165-239 ns | 239-332 ns | 333-418 ns |
| frame and checksum ExecutionReport | 80-133 ns | 134-216 ns | 196-284 ns |
| parse ExecutionReport | 269-433 ns | 467-600 ns | 591-799 ns |
| order, gateway to socket, store in memory | 599-683 ns | 1.9-2.1 µs | 10-14 µs |
| fill, bytes to domain report, store in memory | 1.2-1.6 µs | 2.6-3.2 µs | 17-21 µs |
| order, store in a file (one run) | 804 ns | 2.2 µs | 15 µs |
| fill, store in a file (one run) | 1.5 µs | 3.1 µs | 18 µs |

`--sync yes` was not measured. Encoding and parsing allocate nothing. The store keeps 8 bytes in memory per sent message, reserved for the first 65,536; beyond that the list occasionally grows.

## Run the checks

```bash
build/fix_tests && build/fix_trials 200 1 /tmp && build/fix_fuzz 10
```
```bash
python3 tests/golden/fix_golden.py --check
```

`tests/fix_interop.py` needs `pip install quickfix simplefix` in a virtual environment. They are used only there.
