import { useCallback, useEffect, useMemo, useState } from 'react'
import { AuditEntry, Command, PARAM_INFO, Params, Session, SIGNED_OUT, State, SymbolRow, User, get, int, post, px, safeUrl, usd } from './api'
import { Explorer } from './Explorer'
import { Login } from './Login'
import { Replay } from './Replay'
import { Alerts, Report } from './Report'

const TABS = ['desk', 'news', 'params', 'approvals', 'alerts', 'report', 'replay', 'backtests', 'audit', 'log'] as const
type Tab = (typeof TABS)[number]

function useStream(): { state: State | null; live: boolean } {
  const [state, setState] = useState<State | null>(null)
  const [live, setLive] = useState(false)
  useEffect(() => {
    let es: EventSource | null = null
    let timer = 0
    let over = false
    const out = () => window.dispatchEvent(new Event(SIGNED_OUT))
    const open = () => {
      es = new EventSource('/api/stream')
      es.onmessage = (m) => { setState(JSON.parse(m.data)); setLive(true) }
      es.addEventListener('signedout', out)
      es.onerror = () => {
        // The browser cannot tell a lost server from a refused session, so ask; then try again ourselves.
        setLive(false)
        es?.close()
        window.clearTimeout(timer)
        timer = window.setTimeout(async () => {
          const s = await get<Session>('/api/session').catch(() => null)
          if (over) return
          if (s && !s.authenticated) out()
          else open()
        }, 1500)
      }
    }
    open()
    return () => { over = true; window.clearTimeout(timer); es?.close() }
  }, [])
  return { state, live }
}

function status(s: SymbolRow): { label: string; cls: string } {
  if (s.flattening) return { label: 'Flattening', cls: 'warn' }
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
  const [session, setSession] = useState<Session | null>(null)
  const [notice, setNotice] = useState('')
  const [down, setDown] = useState(false)
  const check = useCallback(() => get<Session>('/api/session').then((s) => { setSession(s); setDown(false) }).catch(() => setDown(true)), [])
  useEffect(() => {
    check()
    const out = () => {
      setSession((s) => {
        if (s?.authenticated) setNotice('You were signed out. Sign in again to continue.')
        return { authenticated: false, setupRequired: false }
      })
    }
    window.addEventListener(SIGNED_OUT, out)
    return () => window.removeEventListener(SIGNED_OUT, out)
  }, [check])
  useEffect(() => {
    if (!down && !(session && !session.authenticated && session.setupRequired)) return
    const t = window.setInterval(check, 3000)
    return () => window.clearInterval(t)
  }, [down, session, check])

  if (session?.authenticated)
    return <Console user={session} refresh={check} signOut={async () => {
      await post('/api/logout', {}).catch(() => {})
      setNotice('')
      setSession({ authenticated: false, setupRequired: false })
    }} />
  if (!session) return <div className="login"><p className="muted">{down ? 'The warm path is not answering. Retrying…' : 'Loading…'}</p></div>
  return <Login setupRequired={session.setupRequired} notice={notice} onSignedIn={(s) => { setNotice(''); setSession(s) }} />
}

function SessionExpiry({ user, refresh }: { user: User; refresh: () => void }) {
  const [now, setNow] = useState(Date.now())
  useEffect(() => {
    const t = window.setInterval(() => { setNow(Date.now()); refresh() }, 60_000)
    return () => window.clearInterval(t)
  }, [refresh])
  const min = Math.ceil((user.expiresMs - now) / 60_000)
  if (min > 10) return null
  return (
    <div className="banner warn">
      Your session ends in {Math.max(0, min)} min, and with it your controls, the kill switch included.{' '}
      <button onClick={() => get('/api/state').then(refresh).catch(() => {})}>Stay signed in</button>{' '}
      <span className="small">(after 12 hours you must sign in again)</span>
    </div>
  )
}

function Console({ user, refresh, signOut }: { user: User; refresh: () => void; signOut: () => void }) {
  const { state, live } = useStream()
  const [tab, setTab] = useState<Tab>('desk')
  const [toast, setToast] = useState<{ text: string; bad: boolean } | null>(null)

  const act: Act = async (path, body, done) => {
    try {
      const failed = [await post<Command | Command[] | null>(path, body)].flat().find((c) => c?.status === 'FAILED')
      if (failed) throw new Error(`Not sent: ${failed.result}`)
      if (done) setToast({ text: done, bad: false })
      return true
    } catch (e) {
      setToast({ text: (e as Error).message, bad: true })
      return false
    }
  }
  useEffect(() => { if (toast) { const t = setTimeout(() => setToast(null), 6000); return () => clearTimeout(t) } }, [toast])

  const killed = state?.engine.killed ?? false
  const firmPnl = state?.risk.status.pnlUsd ?? 0
  const openProposals = state?.proposals.filter((p) => p.status === 'PENDING_APPROVAL').length ?? 0
  const count = (n: number | undefined) => (n ? ` (${n})` : '')
  const label: Record<Tab, string> = {
    desk: 'Desk', news: 'News & events' + count(state?.info.windows.length), params: 'Parameters', approvals: 'Approvals' + count(openProposals),
    alerts: 'Alerts' + count(state?.alerts.recent.length), report: 'Report', replay: 'Session replay', backtests: 'Backtests', audit: 'Audit', log: 'Events',
  }

  return (
    <div className="app">
      <header>
        <div className="brand">
          <strong>Quant App</strong> <span className="muted">market maker console</span>
        </div>
        <EngineStatus state={state} live={live} canTrade={user.canTrade} onSpeed={(v) => act('/api/speed', { speed: v })} />
        <div className={`pnl ${firmPnl < 0 ? 'neg' : 'pos'}`}>
          <span className="muted small">Firm PnL</span> {usd(firmPnl)}
        </div>
        <div className="who">
          <span><strong data-testid="user">{user.user}</strong> <span className="badge">{user.role}</span></span>
          <button className="link" onClick={signOut}>Sign out</button>
        </div>
        <div className="stop">
          {killed && (
            <button className="rearm" disabled={!user.canTrade} title={user.canTrade ? '' : 'A viewer cannot re-arm'} onClick={() => {
              const killId = state?.engine.killId  // the kill on the screen now, not a later one
              const reason = prompt('Re-arm the kill switch. What did you check, and why is it safe?')
              if (reason?.trim()) act('/api/rearm', { reason, killId }, 'Re-arm sent. Refused if there was another kill meanwhile: see Events')
            }}>Re-arm</button>
          )}
          <button className="kill" onClick={() => act('/api/kill', { reason: 'operator kill from console' }, 'Kill sent')}>KILL</button>
        </div>
      </header>

      <SessionExpiry user={user} refresh={refresh} />
      {!live && state && <div className="banner warn">Lost the connection to the warm path: what you see is old. Reconnecting…</div>}
      {killed && <div className="banner bad">Kill switch tripped: every quote pulled, nothing will be sent until a person re-arms it.</div>}
      {state?.risk.status.breach && <div className="banner warn">Aggregate risk: {state.risk.status.breach}</div>}
      {state && !state.engine.connected && <div className="banner warn">Engine not responding: start mm_engine (see README).</div>}

      <nav aria-label="Sections">
        {TABS.map((t) => (
          <button key={t} className={tab === t ? 'on' : ''} aria-current={tab === t ? 'page' : undefined} onClick={() => setTab(t)}>{label[t]}</button>
        ))}
      </nav>

      <main>
        {tab === 'backtests' ? <Explorer />
          : tab === 'replay' ? <Replay liveId={state?.session.id ?? null} />
          : tab === 'audit' ? <Audit />
          : !state ? <p className="muted">Connecting to the warm path…</p>
          : tab === 'desk' ? <Desk state={state} act={act} canTrade={user.canTrade} />
          : tab === 'news' ? <News state={state} act={act} canTrade={user.canTrade} />
          : tab === 'params' ? <ParamsTab state={state} act={act} canTrade={user.canTrade} />
          : tab === 'approvals' ? <Approvals state={state} user={user} act={act} />
          : tab === 'alerts' ? <Alerts alerts={state.alerts} />
          : tab === 'report' ? <Report />
          : <Log state={state} />}
      </main>

      {toast && <div role="status" className={`toast ${toast.bad ? 'bad' : ''}`} onClick={() => setToast(null)}>{toast.text}</div>}
    </div>
  )
}

function EngineStatus({ state, live, canTrade, onSpeed }: { state: State | null; live: boolean; canTrade: boolean; onSpeed: (v: number) => void }) {
  const e = state?.engine
  const speeds = [1, 10, 60, 300, 1000, 0]
  if (e?.speed !== undefined && !speeds.includes(e.speed)) speeds.unshift(e.speed)
  return (
    <div className="engine">
      <span className={`dot ${live && e?.connected ? 'good' : 'bad'}`} />
      <span className="mono">{e?.clock ?? '--:--:--'}</span>
      <span className="muted small">ET (replay)</span>
      <div className="progress"><div style={{ width: `${Math.round((e?.progress ?? 0) * 100)}%` }} /></div>
      <select value={e?.speed ?? 60} onChange={(ev) => onSpeed(Number(ev.target.value))} title="Replay speed" aria-label="Replay speed" disabled={!canTrade}>
        {speeds.map((v) => <option key={v} value={v}>{v === 0 ? 'max' : `${v}×`}</option>)}
      </select>
      {e?.done && <span className="muted small">day complete</span>}
    </div>
  )
}

type Act = (path: string, body: object, done?: string) => Promise<boolean>

function Desk({ state, act, canTrade }: { state: State; act: Act; canTrade: boolean }) {
  const r = state.risk
  const bar = (v: number, lim: number) => <div className="bar"><div className={v > lim ? 'over' : v > 0.8 * lim ? 'near' : ''} style={{ width: `${Math.min(100, (100 * Math.abs(v)) / lim)}%` }} /></div>
  return (
    <>
      <div className="scroll"><table className="desk">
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
                <td className="actions">{canTrade && <>
                  <button onClick={() => act('/api/enable', { symbol: s.symbol, on: !s.operatorOn }, `${s.symbol} ${s.operatorOn ? 'off' : 'on'}`)}>
                    {s.operatorOn ? 'Turn off' : 'Turn on'}
                  </button>
                  <button onClick={() => confirm(`Flatten ${s.symbol}? Quoting stops and the position is crossed out.`) && act('/api/flatten', { symbol: s.symbol }, `${s.symbol}: flatten sent`)}>
                    Flatten
                  </button></>}
                </td>
              </tr>
            )
          })}
        </tbody>
      </table></div>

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

function News({ state, act, canTrade }: { state: State; act: Act; canTrade: boolean }) {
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
          {canTrade && <div className="row" style={{ marginTop: 12 }}>
            <select aria-label="Symbol" value={sym} onChange={(e) => setSym(e.target.value)}>
              <option>ALL</option>{state.symbols.map((s) => <option key={s.id}>{s.symbol}</option>)}
            </select>
            <button onClick={() => act('/api/overlay', { symbol: sym, level: 2, reason: 'set by hand' }, `${sym} paused`)}>Pause</button>
            <button onClick={() => act('/api/overlay', { symbol: sym, level: 1, reason: 'set by hand' }, `${sym} on caution`)}>Caution</button>
            <button onClick={() => act('/api/overlay', { symbol: sym, level: 0, reason: 'cleared by hand' }, `${sym} back to normal`)}>Clear</button>
          </div>}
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
      <section className="scroll" style={{ marginTop: 16 }}>
        <h3>Events</h3>
        <table className="small">
          <thead><tr><th>Published (UTC)</th><th>Source</th><th>Kind</th><th>Symbol</th><th>Headline</th><th className="r">Tone</th><th>Acts</th></tr></thead>
          <tbody>
            {i.events.map((e, k) => (
              <tr key={k}><td className="mono muted">{e.publishedMs ? new Date(e.publishedMs).toISOString().slice(0, 19).replace('T', ' ') : '–'}</td>
                <td>{e.source}</td><td><span className={`kind ${e.material ? 'risk' : ''}`}>{e.kind.toLowerCase()}</span></td><td><strong>{e.symbol}</strong></td>
                <td>{safeUrl(e.url) ? <a href={safeUrl(e.url)!} target="_blank" rel="noopener noreferrer">{e.headline}</a> : e.headline}</td>
                <td className={`r mono ${e.sentiment < 0 ? 'neg' : e.sentiment > 0 ? 'pos' : 'muted'}`}>{e.sentiment ? e.sentiment.toFixed(2) : '–'}</td>
                <td>{e.acts ? 'yes' : <span className="muted">shown only</span>}</td></tr>
            ))}
          </tbody>
        </table>
      </section>
    </>
  )
}

function ParamsTab({ state, act, canTrade }: { state: State; act: Act; canTrade: boolean }) {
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
    <section className="scroll">
      {!canTrade && <p className="muted">Your role may look at parameters but not change them.</p>}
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
                <td><input type="number" aria-label={p.label} disabled={!canTrade} step={p.step} value={edits[p.name] ?? ''} placeholder={String(current[p.name])}
                  onChange={(e) => setEdits({ ...edits, [p.name]: e.target.value })} /></td>
                <td className="small">{up ? <span className="warn">needs approval</span> : changed ? <span className="muted">applies at once</span> : ''}</td>
              </tr>
            )
          })}
        </tbody>
      </table>
      <div className="row">
        <input className="reason" placeholder="Reason (recorded in the audit log)" value={reason} onChange={(e) => setReason(e.target.value)} />
        <button disabled={!canTrade || Object.keys(changes).length === 0} onClick={async () => {
          if (await act('/api/params', { symbol, changes, reason }, raises.length ? 'Sent for approval by a second person' : 'Sent to the engine')) {
            setEdits({}); setReason('')
          }
        }}>{raises.length ? 'Propose' : 'Apply'}</button>
      </div>
    </section>
  )
}

function Approvals({ state, user, act }: { state: State; user: User; act: Act }) {
  const diff = (a: Params, b: Params) => (Object.keys(b) as (keyof Params)[]).filter((k) => a[k] !== b[k]).map((k) => `${k} ${a[k]} → ${b[k]}`).join(', ')
  if (state.proposals.length === 0) return <p className="muted">No proposals. Raising a limit creates one; a second person approves it here.</p>
  return (
    <div className="scroll"><table>
      <thead><tr><th>#</th><th>Symbol</th><th>Change</th><th>Proposed by</th><th>Reason</th><th>Status</th><th></th></tr></thead>
      <tbody>
        {state.proposals.map((p) => {
          const own = p.proposer === user.user
          return (
            <tr key={p.id}>
              <td>{p.id}</td><td>{p.symbol}</td><td className="small mono">{diff(p.before, p.after)}</td>
              <td>{p.proposer}<div className="muted small">{new Date(p.wallMs).toLocaleTimeString()}</div></td>
              <td className="small">{p.reason}</td>
              <td><span className={`badge ${p.status === 'APPROVED' ? 'good' : p.status === 'DECLINED' ? 'bad' : 'warn'}`}>{p.status.replace('_', ' ').toLowerCase()}</span>
                {p.decidedBy && <div className="muted small">by {p.decidedBy}</div>}</td>
              <td className="actions">
                {p.status === 'PENDING_APPROVAL' && <>
                  <button disabled={own || !user.canApprove} title={own ? 'Four eyes: someone else must approve your proposal' : user.canApprove ? '' : 'Needs the approver role'}
                    onClick={() => act(`/api/proposals/${p.id}/approve`, {}, `Proposal ${p.id} approved`)}>Approve</button>
                  <button disabled={!user.canApprove && !(own && user.canTrade)} onClick={() => {
                    const reason = prompt(own ? 'Withdraw this proposal? Say why.' : 'Why decline?')
                    if (reason !== null) act(`/api/proposals/${p.id}/decline`, { reason }, `Proposal ${p.id} declined`)
                  }}>{own ? 'Withdraw' : 'Decline'}</button>
                </>}
              </td>
            </tr>
          )
        })}
      </tbody>
    </table></div>
  )
}

function Audit() {
  const [data, setData] = useState<{ intact: boolean; problem: string | null; file: string; entries: AuditEntry[] } | null>(null)
  useEffect(() => {
    const load = () => get<NonNullable<typeof data>>('/api/audit').then(setData).catch(() => {})
    load()
    const t = setInterval(load, 2000)
    return () => clearInterval(t)
  }, [])
  if (!data) return <p className="muted">Loading…</p>
  return (
    <section className="scroll">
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
