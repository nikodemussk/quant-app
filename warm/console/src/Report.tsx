import { useCallback, useEffect, useState } from 'react'
import { State, get, int, px, usd } from './api'

interface DailyReport {
  sessionDate: string; sessionId: string | null; generatedUtc: string; clock: string; final: boolean
  total: { netPnlUsd: number; feesUsd: number; fills: number; shares: number }
  symbols: { symbol: string; netPnlUsd: number; feesUsd: number; fills: number; makerShares: number; takerShares: number; position: number
    peakAbsPosition: number; positionLimit: number | null; markoutCentsPerShare: number | null; fillsWithoutMarkout: number }[]
  worstFills: { ts: string; symbol: string; side: string; liquidity: string; qty: number; price: number; markoutUsd: number; afterSeconds: number }[]
  limits: { limit: string; peak: number; max: number; used: number }[]
  reconciliation: { checks: number; breaks: number; auditProblem: string | null }
  alerts: { wallMs: number; severity: string; kind: string; title: string; text: string }[]
  actions: { utc: string; operator: string; action: string; detail: string; outcome: string }[]
}
export interface SessionMeta { id: string; sessionDate: string; startedUtc: string; endedUtc: string | null; symbols: string[]; stopped: string | null; hasReport: boolean }

const local = (ms: number) => new Date(ms).toLocaleTimeString()

function AlertTable({ rows }: { rows: { wallMs: number; severity: string; title: string; text: string }[] }) {
  if (rows.length === 0) return <p className="muted">None.</p>
  return (
    <table className="small">
      <thead><tr><th>Time</th><th>Severity</th><th>Alert</th></tr></thead>
      <tbody>{rows.map((a, i) => (
        <tr key={i}><td className="mono muted">{local(a.wallMs)}</td>
          <td><span className={`badge ${a.severity === 'critical' ? 'bad' : 'warn'}`}>{a.severity}</span></td>
          <td><strong>{a.title}</strong><div className="muted">{a.text}</div></td></tr>
      ))}</tbody>
    </table>
  )
}

export function Alerts({ alerts: a }: { alerts: State['alerts'] }) {
  return (
    <div className="grid two">
      <section>
        <h3>Recent alerts</h3>
        <AlertTable rows={a.recent} />
      </section>
      <section>
        <h3>Delivery</h3>
        {a.enabled ? <p><span className="badge good">on</span> sending to {a.sinks.join(', ')}</p>
          : <p><span className="badge muted">off</span> Alerts are listed here only. To send them to a phone or a channel, copy <code>warm/config/alerts.example.properties</code> to <code>data/alerts.properties</code>, fill it in, and start the warm path with <code>--alerts data/alerts.properties</code>.</p>}
        <dl className="risk">
          <dt>Raised</dt><dd>{int(a.raised)}</dd>
          <dt>Held back as repeats</dt><dd>{int(a.suppressed)}</dd>
          <dt>Delivered</dt><dd>{int(a.delivered)}</dd>
          <dt>Failed</dt><dd className={a.failed ? 'bad' : ''}>{int(a.failed)}</dd>
          <dt>Dropped</dt><dd className={a.dropped ? 'bad' : ''}>{int(a.dropped)}</dd>
          {a.lastError && <><dt>Last error</dt><dd className="bad small">{a.lastError}</dd></>}
        </dl>
      </section>
    </div>
  )
}

export function Report() {
  const [sessions, setSessions] = useState<SessionMeta[]>([])
  const [id, setId] = useState('')  // '' = the running session
  const [r, setR] = useState<DailyReport | null>(null)
  const [error, setError] = useState('')
  const base = id ? `/api/sessions/${encodeURIComponent(id)}/report` : '/api/report'
  const load = useCallback(() => {
    const c = new AbortController()
    get<DailyReport>(base, c.signal).then((x) => { setR(x); setError('') }).catch((e) => { if (!c.signal.aborted) { setR(null); setError((e as Error).message) } })
    return () => c.abort()
  }, [base])
  useEffect(load, [load])
  useEffect(() => { get<{ sessions: SessionMeta[] }>('/api/sessions').then((s) => setSessions(s.sessions.filter((x) => x.hasReport))).catch(() => {}) }, [])
  return (
    <>
      <div className="row wrap">
        <label>Session <select value={id} onChange={(e) => setId(e.target.value)}>
          <option value="">Running now</option>
          {sessions.map((s) => <option key={s.id} value={s.id}>{s.id}</option>)}
        </select></label>
        <button onClick={load}>Refresh</button>
        <a href={`${base}?format=md`} download={`report-${id || 'now'}.md`}>Download Markdown</a>
        {r && <span className="muted small">{r.sessionDate}, {r.final ? 'final' : `as of ${r.clock} exchange time`}</span>}
      </div>
      {error && <p className="bad">{error}</p>}
      {r && <>
        <div className="tiles">
          <div><span>Net PnL</span><strong>{usd(r.total.netPnlUsd)}</strong></div>
          <div><span>{r.total.feesUsd < 0 ? 'Rebates, net of fees' : 'Fees'}</span><strong>{usd(Math.abs(r.total.feesUsd))}</strong></div>
          <div><span>Fills</span><strong>{int(r.total.fills)}</strong></div>
          <div><span>Shares</span><strong>{int(r.total.shares)}</strong></div>
          <div><span>Reconciliation</span><strong className={r.reconciliation.breaks ? 'bad' : ''}>{r.reconciliation.breaks ? `✗ ${r.reconciliation.breaks} breaks` : '✓ no breaks'}</strong></div>
        </div>
        {r.reconciliation.auditProblem && <p className="bad">Audit log: {r.reconciliation.auditProblem}</p>}
        <section className="scroll">
          <h3>By symbol</h3>
          <table>
            <thead><tr><th>Symbol</th><th className="r">Net PnL</th><th className="r">Fees</th><th className="r">Fills</th><th className="r">Maker sh</th><th className="r">Taker sh</th>
              <th className="r">Position</th><th className="r">Peak / limit</th><th className="r">Markout ¢/sh</th></tr></thead>
            <tbody>{r.symbols.map((s) => (
              <tr key={s.symbol}><td><strong>{s.symbol}</strong></td><td className={`r mono ${s.netPnlUsd < 0 ? 'neg' : 'pos'}`}>{usd(s.netPnlUsd)}</td><td className="r mono">{usd(s.feesUsd)}</td>
                <td className="r mono">{int(s.fills)}</td><td className="r mono">{int(s.makerShares)}</td><td className="r mono">{int(s.takerShares)}</td><td className="r mono">{int(s.position)}</td>
                <td className="r mono">{int(s.peakAbsPosition)} / {s.positionLimit === null ? '–' : int(s.positionLimit)}</td>
                <td className="r mono" title={`${s.fillsWithoutMarkout} fills could not be marked`}>{s.markoutCentsPerShare === null ? '–' : s.markoutCentsPerShare.toFixed(3)}</td></tr>
            ))}</tbody>
          </table>
        </section>
        <div className="grid two gap">
          <section className="scroll">
            <h3>Limits used (peak)</h3>
            <dl className="risk">{r.limits.map((l) => (
              <div key={l.limit} className="pair"><dt>{l.limit}</dt><dd>{l.peak.toLocaleString('en-US', { maximumFractionDigits: 0 })} <span className="muted">/ {l.max.toLocaleString('en-US')}</span>
                <div className="bar"><div className={l.used > 1 ? 'over' : l.used > 0.8 ? 'near' : ''} style={{ width: `${Math.min(100, 100 * l.used)}%` }} /></div></dd></div>
            ))}</dl>
            <h3 className="next">Worst fills after 10 s</h3>
            {r.worstFills.length === 0 ? <p className="muted">No fill has been marked yet.</p> : (
              <table className="small"><tbody>{r.worstFills.map((f, i) => (
                <tr key={i}><td className="mono muted">{f.ts}</td><td>{f.symbol}</td><td>{f.side}</td><td className="r mono">{int(f.qty)} @ {px(f.price)}</td>
                  <td className={`r mono ${f.markoutUsd < 0 ? 'neg' : 'pos'}`}>{usd(f.markoutUsd)}</td></tr>
              ))}</tbody></table>
            )}
          </section>
          <section className="scroll">
            <h3>Alerts</h3>
            <AlertTable rows={r.alerts} />
            <h3 className="next">Operator actions</h3>
            <table className="small"><tbody>{r.actions.slice(0, 40).map((a, i) => (
              <tr key={i}><td className="mono muted">{a.utc.slice(11, 19)}</td><td>{a.operator}</td><td>{a.action}</td><td>{a.detail}</td><td>{a.outcome}</td></tr>
            ))}</tbody></table>
          </section>
        </div>
      </>}
    </>
  )
}
