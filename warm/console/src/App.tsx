import { useEffect, useMemo, useState } from 'react'
import { AuditEntry, PARAM_INFO, Params, State, SymbolRow, int, post, px, usd } from './api'

type Tab = 'desk' | 'news' | 'params' | 'approvals' | 'audit' | 'log'

function useStream(): { state: State | null; live: boolean } {
  const [state, setState] = useState<State | null>(null)
  const [live, setLive] = useState(false)
  useEffect(() => {
    const es = new EventSource('/api/stream')
    es.onmessage = (m) => { setState(JSON.parse(m.data)); setLive(true) }
    es.onerror = () => setLive(false)
    return () => es.close()
  }, [])
  return { state, live }
}

function useOperator(): [string, (s: string) => void] {
  const [op, setOp] = useState(() => localStorage.getItem('qa.operator') ?? '')
  return [op, (s: string) => { setOp(s); localStorage.setItem('qa.operator', s) }]
}

function status(s: SymbolRow): { label: string; cls: string } {
  if (s.killed) return { label: 'Killed', cls: 'bad' }
  if (s.feedOk === false) return { label: 'Feed gap', cls: 'warn' }
  if (s.overlay === 2 && s.operatorOn && s.inSession) return { label: 'Event pause', cls: 'warn' }
  if (s.overlay === 1 && s.quoting && s.inSession) return { label: 'Caution', cls: 'warn' }
  if (s.sessionOver) return { label: 'Closed', cls: 'muted' }
  if (!s.operatorOn) return { label: 'Off', cls: 'muted' }
  if (!s.inSession) return { label: 'Pre-open', cls: 'muted' }
  if (s.quoting) return { label: 'Quoting', cls: 'good' }
  return { label: 'Idle', cls: 'muted' }
}

export default function App() {
  const { state, live } = useStream()
  const [operator, setOperator] = useOperator()
  const [tab, setTab] = useState<Tab>('desk')
  const [toast, setToast] = useState<{ text: string; bad: boolean } | null>(null)

  const act = async (path: string, body: object, done?: string) => {
    if (!operator.trim()) { setToast({ text: 'Enter your operator name first (top right).', bad: true }); return }
    try {
      await post(path, { operator: operator.trim(), ...body })
      if (done) setToast({ text: done, bad: false })
    } catch (e) {
      setToast({ text: (e as Error).message, bad: true })
    }
  }
  useEffect(() => { if (toast) { const t = setTimeout(() => setToast(null), 6000); return () => clearTimeout(t) } }, [toast])

  const killed = state?.engine.killed ?? false
  const firmPnl = state?.risk.status.pnlUsd ?? 0
  const openProposals = state?.proposals.filter((p) => p.status === 'PENDING_APPROVAL').length ?? 0

  return (
    <div className="app">
      <header>
        <div className="brand">
          <strong>Quant App</strong> <span className="muted">market maker console</span>
        </div>
        <EngineStatus state={state} live={live} onSpeed={(v) => act('/api/speed', { speed: v })} />
        <div className={`pnl ${firmPnl < 0 ? 'neg' : 'pos'}`}>
          <span className="muted small">Firm PnL</span> {usd(firmPnl)}
        </div>
        <label className="operator">
          <span className="muted small">Operator</span>
          <input value={operator} onChange={(e) => setOperator(e.target.value)} placeholder="your name" maxLength={32} />
        </label>
        {killed ? (
          <button className="rearm" onClick={() => {
            const reason = prompt('Re-arm the kill switch. What did you check, and why is it safe?')
            if (reason) act('/api/rearm', { reason }, 'Kill switch re-armed')
          }}>Re-arm</button>
        ) : (
          <button className="kill" onClick={() => act('/api/kill', { reason: 'operator kill from console' }, 'Kill switch tripped')}>
            KILL
          </button>
        )}
      </header>

      {killed && <div className="banner bad">Kill switch tripped: every quote pulled, nothing will be sent until a person re-arms it.</div>}
      {state?.risk.status.breach && <div className="banner warn">Aggregate risk: {state.risk.status.breach}</div>}
      {state && !state.engine.connected && <div className="banner warn">Engine not responding: start mm_engine (see README).</div>}

      <nav>
        {(['desk', 'news', 'params', 'approvals', 'audit', 'log'] as Tab[]).map((t) => (
          <button key={t} className={tab === t ? 'on' : ''} onClick={() => setTab(t)}>
            {{ desk: 'Desk', news: `News & events${state?.info.windows.length ? ` (${state.info.windows.length})` : ''}`, params: 'Parameters', approvals: `Approvals${openProposals ? ` (${openProposals})` : ''}`, audit: 'Audit', log: 'Events' }[t]}
          </button>
        ))}
      </nav>

      <main>
        {!state ? <p className="muted">Connecting to the warm path…</p>
          : tab === 'desk' ? <Desk state={state} act={act} />
          : tab === 'news' ? <News state={state} act={act} />
          : tab === 'params' ? <ParamsTab state={state} act={act} />
          : tab === 'approvals' ? <Approvals state={state} operator={operator} act={act} />
          : tab === 'audit' ? <Audit />
          : <Log state={state} />}
      </main>

      {toast && <div className={`toast ${toast.bad ? 'bad' : ''}`} onClick={() => setToast(null)}>{toast.text}</div>}
    </div>
  )
}

function EngineStatus({ state, live, onSpeed }: { state: State | null; live: boolean; onSpeed: (v: number) => void }) {
  const e = state?.engine
  return (
    <div className="engine">
      <span className={`dot ${live && e?.connected ? 'good' : 'bad'}`} />
      <span className="mono">{e?.clock ?? '--:--:--'}</span>
      <span className="muted small">ET (replay)</span>
      <div className="progress"><div style={{ width: `${Math.round((e?.progress ?? 0) * 100)}%` }} /></div>
      <select value={e?.speed ?? 60} onChange={(ev) => onSpeed(Number(ev.target.value))} title="Replay speed">
        {[1, 10, 60, 300, 1000, 0].map((v) => <option key={v} value={v}>{v === 0 ? 'max' : `${v}×`}</option>)}
      </select>
      {e?.done && <span className="muted small">day complete</span>}
    </div>
  )
}

type Act = (path: string, body: object, done?: string) => Promise<void>

function Desk({ state, act }: { state: State; act: Act }) {
  const r = state.risk
  const bar = (v: number, lim: number) => <div className="bar"><div className={v > lim ? 'over' : v > 0.8 * lim ? 'near' : ''} style={{ width: `${Math.min(100, (100 * Math.abs(v)) / lim)}%` }} /></div>
  return (
    <>
      <table className="desk">
        <thead>
          <tr>
            <th>Symbol</th><th>State</th><th className="r">Bid</th><th className="r">Ask</th><th className="r">Our bid</th><th className="r">Our ask</th>
            <th className="r">Position</th><th className="r">PnL</th><th className="r">Check</th><th className="r">Fills</th>
            <th className="r">Maker sh</th><th className="r">Orders / cxl</th><th className="r">Rejects</th><th></th>
          </tr>
        </thead>
        <tbody>
          {state.symbols.map((s) => {
            const st = status(s)
            return (
              <tr key={s.id}>
                <td><strong>{s.symbol}</strong><div className="muted small">{s.name}</div></td>
                <td><span className={`badge ${st.cls}`}>{st.label}</span></td>
                <td className="r mono">{px(s.bid)}<div className="muted small">{int(s.bidQty)}</div></td>
                <td className="r mono">{px(s.ask)}<div className="muted small">{int(s.askQty)}</div></td>
                <td className="r mono">{s.ourBidQty ? <>{px(s.ourBid)}<div className="muted small">{int(s.ourBidQty)}</div></> : '–'}</td>
                <td className="r mono">{s.ourAskQty ? <>{px(s.ourAsk)}<div className="muted small">{int(s.ourAskQty)}</div></> : '–'}</td>
                <td className={`r mono ${(s.position ?? 0) < 0 ? 'neg' : ''}`}>{int(s.position)}</td>
                <td className={`r mono ${(s.pnl ?? 0) < 0 ? 'neg' : 'pos'}`}>{usd(s.pnl)}</td>
                <td className="r" title={`warm ${int(s.warmPosition)} sh, ${usd(s.warmPnl)}`}>{s.reconciled === 'agree' ? <span className="good">✓</span> : s.reconciled === 'break' ? <span className="bad">≠</span> : <span className="muted">…</span>}</td>
                <td className="r mono">{int(s.fills)}</td>
                <td className="r mono">{int(s.makerShares)}</td>
                <td className="r mono">{int(s.ordersSent)} / {int(s.cancels)}</td>
                <td className="r mono">{int(s.riskRejects)}</td>
                <td className="actions">
                  <button onClick={() => act('/api/enable', { symbol: s.symbol, on: !s.operatorOn }, `${s.symbol} ${s.operatorOn ? 'off' : 'on'}`)}>
                    {s.operatorOn ? 'Turn off' : 'Turn on'}
                  </button>
                  <button onClick={() => confirm(`Flatten ${s.symbol}? Quoting stops and the position is crossed out.`) && act('/api/flatten', { symbol: s.symbol }, `${s.symbol} flattening`)}>
                    Flatten
                  </button>
                </td>
              </tr>
            )
          })}
        </tbody>
      </table>

      <div className="grid">
        <section>
          <h3>Firm risk</h3>
          <dl className="risk">
            <dt>Gross exposure</dt><dd>{usd(r.status.grossUsd, 0)} <span className="muted">/ {usd(r.limits.maxGrossUsd, 0)}</span>{bar(r.status.grossUsd, r.limits.maxGrossUsd)}</dd>
            <dt>Net exposure</dt><dd>{usd(r.status.netUsd, 0)} <span className="muted">/ ±{usd(r.limits.maxNetUsd, 0)}</span>{bar(r.status.netUsd, r.limits.maxNetUsd)}</dd>
            <dt>Drawdown</dt><dd>{usd(r.status.drawdownUsd)} <span className="muted">/ {usd(r.limits.maxDrawdownUsd)} (peak {usd(r.status.peakPnlUsd)})</span>{bar(r.status.drawdownUsd, r.limits.maxDrawdownUsd)}</dd>
            <dt>Risk rejects</dt><dd>{r.status.rejectsPerMinute.toFixed(0)}/min <span className="muted">/ {r.limits.maxRejectsPerMinute}</span></dd>
            <dt>Reconciliation</dt><dd>{int(state.reconciliation.checks)} checks, <span className={state.reconciliation.breaks ? 'bad' : 'good'}>{state.reconciliation.breaks} breaks</span></dd>
            <dt>Tick store</dt><dd className="small">{state.tickStore}</dd>
          </dl>
          {state.refDataWarnings.map((w) => <p key={w} className="warn small">{w}</p>)}
        </section>
        <section>
          <h3>Fills</h3>
          <table className="small">
            <tbody>
              {state.fills.slice(0, 14).map((f, i) => (
                <tr key={i}>
                  <td className="mono muted">{f.ts}</td><td>{f.symbol}</td>
                  <td className={f.side === 'buy' ? 'pos' : 'neg'}>{f.side}</td>
                  <td className="r mono">{int(f.qty)} @ {px(f.price)}</td><td className="muted">{f.liquidity}</td>
                  <td className="r mono">{int(f.position)}</td>
                </tr>
              ))}
            </tbody>
          </table>
        </section>
        <section>
          <h3>Events</h3>
          <ul className="events">
            {state.events.slice(0, 12).map((e, i) => (
              <li key={i}><span className="mono muted">{e.ts}</span> <strong>{e.symbol}</strong> <span className={`kind ${e.kind}`}>{e.kind}</span> {e.text}</li>
            ))}
          </ul>
        </section>
      </div>
    </>
  )
}

function News({ state, act }: { state: State; act: Act }) {
  const i = state.info
  const [sym, setSym] = useState('ALL')
  const t = (ms: number) => (ms ? new Date(ms).toISOString().slice(11, 19) : '–')
  if (!i.enabled) return <p className="muted">The information layer is off (start the warm path without --ingest off).</p>
  return (
    <>
      <div className="grid two">
        <section>
          <h3>Open windows</h3>
          <p className="muted small">
            Acting mode: <strong>{i.actMode}</strong>
            {i.actMode === 'replay' ? ' (only the replay calendar acts, on the replayed clock; live feeds are shown, not acted on)' : i.actMode === 'live' ? ' (every source acts, on the wall clock)' : ' (nothing acts)'}
          </p>
          {i.windows.length === 0 ? <p className="muted">None: every symbol is quoting normally.</p> : (
            <table className="small"><tbody>
              {i.windows.map((w) => (
                <tr key={w.key}><td><strong>{w.symbol || 'ALL'}</strong></td>
                  <td><span className={`badge ${w.level === 2 ? 'bad' : 'warn'}`}>{w.level === 2 ? 'paused' : 'caution'}</span></td>
                  <td>{w.reason}</td><td className="mono muted">until {t(w.untilMs)} UTC</td></tr>
              ))}
            </tbody></table>
          )}
          <div className="row" style={{ marginTop: 12 }}>
            <select value={sym} onChange={(e) => setSym(e.target.value)}>
              <option>ALL</option>{state.symbols.map((s) => <option key={s.id}>{s.symbol}</option>)}
            </select>
            <button onClick={() => act('/api/overlay', { symbol: sym, level: 2, reason: 'set by hand' }, `${sym} paused`)}>Pause</button>
            <button onClick={() => act('/api/overlay', { symbol: sym, level: 1, reason: 'set by hand' }, `${sym} on caution`)}>Caution</button>
            <button onClick={() => act('/api/overlay', { symbol: sym, level: 0, reason: 'cleared by hand' }, `${sym} back to normal`)}>Clear</button>
          </div>
        </section>
        <section>
          <h3>Sources</h3>
          <table className="small">
            <thead><tr><th>Source</th><th className="r">Every</th><th className="r">Polls</th><th className="r">Events</th><th className="r">Errors</th><th>Last OK (UTC)</th></tr></thead>
            <tbody>
              {i.sources.map((s) => (
                <tr key={s.name}><td>{s.name}{s.lastError && <div className="bad small">{s.lastError}</div>}</td>
                  <td className="r">{s.everySeconds}s</td><td className="r mono">{int(s.polls)}</td><td className="r mono">{int(s.events)}</td>
                  <td className={`r mono ${s.errors ? 'bad' : ''}`}>{int(s.errors)}</td><td className="mono">{t(s.lastOkMs)}</td></tr>
              ))}
            </tbody>
          </table>
        </section>
      </div>
      <section style={{ marginTop: 16 }}>
        <h3>Events</h3>
        <table className="small">
          <thead><tr><th>Published (UTC)</th><th>Source</th><th>Kind</th><th>Symbol</th><th>Headline</th><th className="r">Tone</th><th>Acts</th></tr></thead>
          <tbody>
            {i.events.map((e, k) => (
              <tr key={k}><td className="mono muted">{e.publishedMs ? new Date(e.publishedMs).toISOString().slice(0, 19).replace('T', ' ') : '–'}</td>
                <td>{e.source}</td><td><span className={`kind ${e.material ? 'risk' : ''}`}>{e.kind.toLowerCase()}</span></td><td><strong>{e.symbol}</strong></td>
                <td>{e.url ? <a href={e.url} target="_blank" rel="noreferrer">{e.headline}</a> : e.headline}</td>
                <td className={`r mono ${e.sentiment < 0 ? 'neg' : e.sentiment > 0 ? 'pos' : 'muted'}`}>{e.sentiment ? e.sentiment.toFixed(2) : '–'}</td>
                <td>{e.acts ? 'yes' : <span className="muted">shown only</span>}</td></tr>
            ))}
          </tbody>
        </table>
      </section>
    </>
  )
}

function ParamsTab({ state, act }: { state: State; act: Act }) {
  const [symbol, setSymbol] = useState(state.symbols[0]?.symbol ?? '')
  const row = state.symbols.find((s) => s.symbol === symbol) ?? state.symbols[0]
  const current = row?.params
  const [edits, setEdits] = useState<Partial<Record<keyof Params, string>>>({})
  const [reason, setReason] = useState('')
  useEffect(() => setEdits({}), [symbol])
  const changes = useMemo(() => {
    const c: Record<string, number> = {}
    if (!current) return c
    for (const [k, v] of Object.entries(edits)) {
      const n = Number(v)
      if (v !== '' && !Number.isNaN(n) && n !== current[k as keyof Params]) c[k] = n
    }
    return c
  }, [edits, current])
  const raises = current ? PARAM_INFO.filter((p) => p.limit && changes[p.name] !== undefined && changes[p.name] > current[p.name]) : []
  if (!current) return <p className="muted">The engine has not reported parameters yet.</p>
  return (
    <section>
      <div className="row">
        <label>Symbol <select value={symbol} onChange={(e) => setSymbol(e.target.value)}>
          {state.symbols.map((s) => <option key={s.id}>{s.symbol}</option>)}
          <option value="ALL">ALL</option>
        </select></label>
        <span className="muted small">{symbol === 'ALL' ? `Changes apply to every symbol (showing ${row?.symbol}'s current values).` : ''}</span>
      </div>
      <table className="params">
        <thead><tr><th>Parameter</th><th className="r">Current</th><th>New value</th><th></th></tr></thead>
        <tbody>
          {PARAM_INFO.map((p) => {
            const changed = changes[p.name] !== undefined
            const up = raises.some((x) => x.name === p.name)
            return (
              <tr key={p.name} className={changed ? 'changed' : ''}>
                <td>{p.label}{p.limit && <span className="lock" title="Raising this needs a second person">🔒</span>}<div className="muted small">{p.help}</div></td>
                <td className="r mono">{current[p.name].toLocaleString('en-US')}</td>
                <td><input type="number" step={p.step} value={edits[p.name] ?? ''} placeholder={String(current[p.name])}
                  onChange={(e) => setEdits({ ...edits, [p.name]: e.target.value })} /></td>
                <td className="small">{up ? <span className="warn">needs approval</span> : changed ? <span className="muted">applies at once</span> : ''}</td>
              </tr>
            )
          })}
        </tbody>
      </table>
      <div className="row">
        <input className="reason" placeholder="Reason (recorded in the audit log)" value={reason} onChange={(e) => setReason(e.target.value)} />
        <button disabled={Object.keys(changes).length === 0} onClick={async () => {
          await act('/api/params', { symbol, changes, reason }, raises.length ? 'Sent for approval by a second person' : 'Sent to the engine')
          setEdits({}); setReason('')
        }}>{raises.length ? 'Propose' : 'Apply'}</button>
      </div>
    </section>
  )
}

function Approvals({ state, operator, act }: { state: State; operator: string; act: Act }) {
  const diff = (a: Params, b: Params) => (Object.keys(b) as (keyof Params)[]).filter((k) => a[k] !== b[k]).map((k) => `${k} ${a[k]} → ${b[k]}`).join(', ')
  if (state.proposals.length === 0) return <p className="muted">No proposals. Raising a limit creates one; a second person approves it here.</p>
  return (
    <table>
      <thead><tr><th>#</th><th>Symbol</th><th>Change</th><th>Proposed by</th><th>Reason</th><th>Status</th><th></th></tr></thead>
      <tbody>
        {state.proposals.map((p) => {
          const own = p.proposer.toLowerCase() === operator.trim().toLowerCase()
          return (
            <tr key={p.id}>
              <td>{p.id}</td><td>{p.symbol}</td><td className="small mono">{diff(p.before, p.after)}</td>
              <td>{p.proposer}<div className="muted small">{new Date(p.wallMs).toLocaleTimeString()}</div></td>
              <td className="small">{p.reason}</td>
              <td><span className={`badge ${p.status === 'APPROVED' ? 'good' : p.status === 'DECLINED' ? 'bad' : 'warn'}`}>{p.status.replace('_', ' ').toLowerCase()}</span>
                {p.decidedBy && <div className="muted small">by {p.decidedBy}</div>}</td>
              <td className="actions">
                {p.status === 'PENDING_APPROVAL' && <>
                  <button disabled={own} title={own ? 'Four eyes: someone else must approve your proposal' : ''}
                    onClick={() => act(`/api/proposals/${p.id}/approve`, {}, `Proposal ${p.id} approved`)}>Approve</button>
                  <button onClick={() => act(`/api/proposals/${p.id}/decline`, { reason: prompt('Why decline?') ?? '' }, `Proposal ${p.id} declined`)}>Decline</button>
                </>}
              </td>
            </tr>
          )
        })}
      </tbody>
    </table>
  )
}

function Audit() {
  const [data, setData] = useState<{ intact: boolean; problem: string | null; file: string; entries: AuditEntry[] } | null>(null)
  useEffect(() => {
    const load = () => fetch('/api/audit').then((r) => r.json()).then(setData).catch(() => {})
    load()
    const t = setInterval(load, 2000)
    return () => clearInterval(t)
  }, [])
  if (!data) return <p className="muted">Loading…</p>
  return (
    <section>
      <p className={data.intact ? 'good' : 'bad'}>
        {data.intact ? '✓ Hash chain intact' : `✗ Audit log tampered: ${data.problem}`} <span className="muted small">{data.file}</span>
      </p>
      <table className="small">
        <thead><tr><th>#</th><th>UTC</th><th>Operator</th><th>Action</th><th>Detail</th><th>Outcome</th></tr></thead>
        <tbody>
          {data.entries.map((e) => (
            <tr key={e.seq}><td>{e.seq}</td><td className="mono">{e.utc.replace('T', ' ').slice(0, 23)}</td><td>{e.operator}</td>
              <td>{e.action}</td><td>{e.detail}</td><td className={e.outcome.startsWith('REJECTED') || e.outcome.startsWith('REFUSED') ? 'bad' : ''}>{e.outcome}</td></tr>
          ))}
        </tbody>
      </table>
    </section>
  )
}

function Log({ state }: { state: State }) {
  return (
    <div className="grid two">
      <section>
        <h3>Events</h3>
        <ul className="events">{state.events.map((e, i) => <li key={i}><span className="mono muted">{e.ts}</span> <strong>{e.symbol}</strong> <span className={`kind ${e.kind}`}>{e.kind}</span> {e.text}</li>)}</ul>
      </section>
      <section>
        <h3>Commands</h3>
        <table className="small">
          <tbody>{state.commands.map((c) => (
            <tr key={c.seq}><td>{c.seq}</td><td>{c.operator}</td><td>{c.action}</td><td>{c.detail}</td>
              <td className={c.status === 'REJECTED' || c.status === 'FAILED' ? 'bad' : c.status === 'APPLIED' ? 'good' : ''}>{c.status.toLowerCase()}</td><td className="muted">{c.result}</td></tr>
          ))}</tbody>
        </table>
      </section>
    </div>
  )
}
