# HTTP API of the warm path

Served by `WebServer` on `http://localhost:PORT` (default 8080), loopback only. The console uses nothing else.

## Rules for every request

- **Host** must be `localhost:PORT` or `127.0.0.1:PORT`; anything else gets 403.
- **POST** needs `Content-Type: application/json` (else 415) and at most 64 KB (else 413). If the browser sends `Origin`
  or `Sec-Fetch-Site` they must be this console's own (else 403). Only GET and POST exist (else 405).
- **Session cookie** `qa_session_PORT`: HttpOnly, SameSite=Strict. Scripts cannot read it; `fetch` to the same origin sends it.
  Without a valid session every `/api/` call except `/api/session`, `/api/login` and `/api/logout` gets **401**: show the sign-in form.
- **The operator is the signed-in user.** An `operator` field in a body is ignored.
- Commands answer `{"ok": true, "result": ...}`. Every error is `{"ok": false, "error": "text to show"}` with status
  400 bad input or refused by a rule, 401 not signed in, 403 role or origin, 404 not found, 429 wait, 504 no answer in time
  (the command may still have run: look at the state). Read endpoints answer the object itself, without `ok`.
- For `npm run dev`, start the warm path with `--allow-origin http://localhost:5173`.

| Role | Read | Kill | Other commands, propose a limit increase | Approve someone else's proposal |
| --- | --- | --- | --- | --- |
| viewer | yes | yes | no | no |
| trader | yes | yes | yes | no |
| approver | yes | yes | yes | yes |

## Signing in

`GET /api/session` always answers 200:

```json
{"authenticated": false, "setupRequired": false}
{"authenticated": true, "user": "alice", "role": "trader", "canTrade": true, "canApprove": false, "expiresMs": 1798492587141}
```

`setupRequired: true` means no account exists yet; show how to create one with `UserAdmin` (it cannot be done over HTTP).
`expiresMs` moves forward with use (idle limit 4 h) up to 12 h after signing in. Only requests other than `/api/session`
and the open stream count as use.

`POST /api/login` `{"user": "alice", "password": "..."}` → 200 with the cookie and

```json
{"ok": true, "result": {"authenticated": true, "user": "alice", "role": "trader", "canTrade": true, "canApprove": false, "expiresMs": 1798492587141}}
```

401 `wrong user name or password`; 429 with `Retry-After` in seconds after 5 failures for a name (30 s, doubling to 15 min).

`POST /api/logout` `{}` → `{"ok": true}`.

## Live state

`GET /api/state` is the whole picture; `GET /api/stream` sends the same object as Server-Sent Events whenever it changes.
When the session ends the stream sends `event: signedout` and closes: go to the sign-in form. (EventSource cannot see a
401, so on `onerror` ask `/api/session`.) The object is `State` in `warm/console/src/api.ts` plus:

```json
{
  "alerts": {"enabled": false, "sinks": ["webhook hooks.example.com"], "raised": 1, "suppressed": 0, "delivered": 0, "failed": 0, "dropped": 0, "lastError": "",
             "recent": [{"wallMs": 1798478187251, "severity": "critical", "kind": "kill_switch", "key": "kill", "title": "Kill switch tripped", "text": "Every quote is pulled. A person must re-arm it."}]},
  "session": {"id": "2019-01-30_20261228-171617", "recording": true, "problem": null, "reportReady": false}
}
```

`severity` is `critical` or `warning`; `kind` is `kill_switch`, `limit_breach`, `limit_warning` (80% of a limit), `feed_gap`,
`reconciliation` or `engine_disconnect`. `recent` holds the newest 20, newest first, and fills even when no sink is configured.

`GET /api/audit` → `{"intact": true, "problem": null, "file": "...", "entries": [{"seq", "utc", "operator", "action", "detail", "outcome", "prevHash", "hash"}]}`, newest first.

## Commands

| POST | Body | Result |
| --- | --- | --- |
| `/api/kill` | `{"reason": "..."}` (optional) | command |
| `/api/rearm` | `{"reason": "...", "killId": 1798478187218}` (both required; `killId` is `engine.killId` of the state the person looked at) | command. Refused by the engine after another kill |
| `/api/enable` | `{"symbol": "INTC", "on": true}` | list of commands |
| `/api/flatten` | `{"symbol": "INTC"}` | list of commands |
| `/api/overlay` | `{"symbol": "INTC", "level": 0, "reason": "..."}`, level 0 normal, 1 caution, 2 paused | list of commands |
| `/api/speed` | `{"speed": 60}` | command |
| `/api/params` | `{"symbol": "INTC", "changes": {"maxPosition": 3000}, "reason": "..."}` | list of commands (sent) or proposals (raises a limit) |
| `/api/proposals/{id}/approve` | `{}` | command. Approver role, and not the proposer |
| `/api/proposals/{id}/decline` | `{"reason": "..."}` | proposal. Approver, or the proposer withdrawing |

`symbol` may be `"ALL"`. Approval applies the proposed changes to the parameters in force at that moment, so a limit
lowered since the proposal stays lowered.

```json
{"ok": true, "result": {"seq": 1, "operator": "alice", "action": "kill", "detail": "check", "wallMs": 1798478187218, "status": "SENT", "result": ""}}
{"ok": true, "result": [{"id": 1, "symId": 0, "symbol": "INTC", "proposer": "alice", "reason": "more room", "before": {"maxPosition": 2000, "...": 0}, "after": {"maxPosition": 3000, "...": 0}, "raised": ["maxPosition"], "wallMs": 1798478187285, "status": "PENDING_APPROVAL", "decidedBy": null}]}
```

A command is `SENT` first; its final status (`APPLIED`, `REJECTED`) shows up in `state.commands`.

## Backtest explorer

A run is a folder under `--results-dir` (default `results`) holding what `backtest --out` wrote. `name` is the symbol, with
`_lat50us` after it for latency sweeps. Lists are capped (500 runs, 1,000 results) and then say `"truncated": true`.

`GET /api/backtests`, newest first (`_root` is the results folder itself):

```json
{"runs": [{"run": "itch/20190130", "results": 2, "modifiedMs": 1798478176960}], "truncated": false}
```

`GET /api/backtests/summary?run=itch/20190130` gives each `*_summary.json` as written, plus `name`. A file that cannot be
read is `{"name": "X", "error": "unreadable summary"}`:

```json
{"run": "synth", "results": [{"name": "SYNTH_lat50us", "symbol": "SYNTH_lat50us", "order_latency_us": 50.0, "events": 371476,
  "open_usd": 50.0, "close_usd": 48.515, "high_usd": 50.205, "low_usd": 48.425, "avg_spread_ticks": 1.016, "market_volume": 7756900,
  "gross_pnl_usd": 377.0, "fees_usd": -24.98, "net_pnl_usd": 401.98, "net_pnl_no_rebate_usd": 376.7, "fills": 155, "maker_shares": 18100,
  "taker_shares": 100, "orders": 84, "replaces": 1666, "cancels": 2, "risk_rejects": 0, "kill_switch": false, "final_position": 0,
  "max_abs_position": 400, "avg_abs_position": 83.4, "quoted_two_sided_pct": 99.64, "spread_capture_per_share": 0.00536,
  "markout_1s": 0.00585, "markout_10s": 0.00706, "markout_60s": 0.0089, "max_drawdown_usd": 8.21, "pnl_per_min_mean": 1.044,
  "pnl_per_min_std": 2.249, "params": {"gamma": 0.05, "k": 300.0, "tau_s": 30.0, "quote_qty": 200, "max_position": 2000, "skew_ticks_at_max": 3.0, "maker_fee_e4": -20, "taker_fee_e4": 30}}],
 "truncated": false}
```

`GET /api/backtests/fills?run=synth&name=SYNTH_lat50us&offset=0&limit=1000` (limit at most 5,000). Find columns by name,
not position; `time_s` is seconds after midnight, New York:

```json
{"run": "synth", "name": "SYNTH_lat50us", "columns": ["time_s", "side", "price_usd", "qty", "liquidity", "reason", "imbalance_before", "ticks_from_touch", "level_others", "queue_ahead", "spread_ticks", "alpha_ticks"],
 "total": 155, "offset": 0, "rows": [[34270.780167274, "S", 49.92, 200, "make", "queue", -0.111, 0, 500, 0, 1, 0.0]]}
```

`GET /api/backtests/pnl?run=synth&name=SYNTH_lat50us&points=1500` (10 to 5,000). Thinned to about that many rows, keeping the
lowest and highest PnL of each stretch, so rows are not evenly spaced; `total` is the count before thinning:

```json
{"run": "synth", "name": "SYNTH_lat50us", "columns": ["time_s", "net_pnl_usd", "position", "mid_usd"], "total": 21928, "rows": [[34201.013, 0.0, 0, 49.9955]]}
```

## Session replay

Every run of the warm path is recorded under `--sessions-dir` (default `data/sessions`; `--record off` stops it). Times ending
in `Ms` that belong to the exchange are milliseconds after midnight, New York; `wallMs` is epoch time.

`GET /api/sessions` (newest first, at most 200), and `GET /api/sessions/{id}` for one:

```json
{"sessions": [{"id": "2019-01-30_20261228-171617", "sessionDate": "2019-01-30", "startedUtc": "2026-12-28T17:16:17.759Z", "endedUtc": null, "symbols": ["CSCO", "INTC"], "stopped": null, "hasReport": false}], "truncated": false}
```

`endedUtc` is null while running (or after a crash). `stopped` is text when recording ended early (disk error or size cap).

`GET /api/sessions/{id}/timeline?symbol=INTC&from=34800000&to=35400000&limit=1000` covers `[from, to)`; limit at most 5,000:

```json
{"id": "2019-01-30_20261228-171617", "symbol": "INTC", "fromMs": 34800000, "toMs": 35400000, "nextFromMs": null,
 "before": {"tsMs": 34799000, "...": "same fields as a snapshot, or null"},
 "snapshots": [{"tsMs": 34800014, "wallMs": 1798478177086, "bid": 49.72, "bidQty": 800, "ask": 49.73, "askQty": 7400, "ourBid": 49.71, "ourBidQty": 200,
   "ourAsk": 49.73, "ourAskQty": 200, "fair": 49.721, "position": 100, "pnl": 87.82, "fills": 57, "riskRejects": 0, "quoting": true, "killed": false,
   "feedOk": true, "overlay": 0, "operatorOn": true, "inSession": true}],
 "decisions": [{"tsMs": 34812015, "side": "buy", "action": "moved", "fromPrice": 49.71, "fromQty": 200, "toPrice": 49.72, "toQty": 200, "reason": "the market moved", "inferred": true}],
 "log": [{"tsMs": 34807688, "wallMs": 1798478179025, "type": "fill", "symbol": "INTC", "side": "sell", "liquidity": "make", "price": 49.73, "qty": 200, "position": -100}]}
```

- **State at time T:** ask with `from=T`; `before` is the last snapshot earlier than T. Step backwards the same way.
- **Paging:** when `nextFromMs` is not null the window was cut at `toMs`; continue with `from=nextFromMs`.
- **Price 0 with quantity 0** in `ourBid`/`ourAsk` means no order on that side.
- **decisions:** `action` is `placed`, `moved`, `resized` or `pulled`. The engine does not report its reasons, so `reason` is
  inferred from its flags and counters (always `"inferred": true`); label it so. It can be `not explained by the recorded state`.
- **log** `type`: `fill`; `event` (`kind`, `text`); `audit` (`operator`, `action`, `detail`, `outcome`). Symbol `*` concerns every symbol.
- **Resolution:** the engine reports about ten times a second of wall time, so at 60x one snapshot covers about 6 s of the
  day and quote changes in between are not recorded. Fills and events always are.

## Daily report

Written to the session's folder as `report.md` and `report.json` when the day ends, or when the warm path stops.

- `GET /api/report` for the running session, now, `?format=md` for Markdown
- `GET /api/sessions/{id}/report` for a stored one, `?format=md` for Markdown; 404 until `hasReport`

```json
{"sessionDate": "2019-01-30", "sessionId": "2019-01-30_20261228-171617", "generatedUtc": "2026-12-28T17:16:29Z", "clock": "10:04:02.219", "final": false,
 "total": {"netPnlUsd": 243.4, "feesUsd": -26.44, "fills": 159, "shares": 18800},
 "symbols": [{"symbol": "INTC", "netPnlUsd": 117.4, "feesUsd": -13.08, "fills": 78, "makerShares": 9300, "takerShares": 0, "position": 100,
   "peakAbsPosition": 200, "positionLimit": 2000, "markoutCentsPerShare": 0.692, "fillsWithoutMarkout": 55}],
 "worstFills": [{"ts": "09:41:48.439", "symbol": "CSCO", "side": "buy", "liquidity": "make", "qty": 200, "price": 49.85, "markoutUsd": -6.0, "afterSeconds": 13.7}],
 "limits": [{"limit": "gross exposure, USD", "peak": 29847.2, "max": 8000000.0, "used": 0.0037}],
 "reconciliation": {"checks": 242, "breaks": 0, "auditProblem": null},
 "alerts": [{"wallMs": 1798478187251, "severity": "critical", "kind": "kill_switch", "title": "Kill switch tripped", "text": "..."}],
 "actions": [{"utc": "2026-12-28T17:16:27Z", "operator": "alice", "action": "kill", "detail": "check", "outcome": "sent as command 1"}],
 "eventCounts": {"kill_switch": 2}}
```

Markouts use the first snapshot 10 to 30 s after a fill. Fills with none (during the fast-forward before `--start-at`, or in
very fast replays) are counted in `fillsWithoutMarkout`, and `markoutCentsPerShare` is null when no fill has one. `actions` covers the last 500 audit entries.
