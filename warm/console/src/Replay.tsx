import { useEffect, useMemo, useRef, useState } from 'react'
import { Chart, Mark, Series, at } from './Chart'
import { get, hms, int, px, usd } from './api'
import { SessionMeta } from './Report'

interface Snap {
  tsMs: number; bid: number; bidQty: number; ask: number; askQty: number; ourBid: number; ourBidQty: number; ourAsk: number; ourAskQty: number
  fair: number; position: number; pnl: number; fills: number; riskRejects: number; quoting: boolean; killed: boolean; feedOk: boolean; overlay: number; operatorOn: boolean; inSession: boolean
}
interface Decision { tsMs: number; side: string; action: string; fromPrice: number | null; fromQty: number; toPrice: number | null; toQty: number; reason: string }
interface Entry { tsMs: number; type: string; symbol: string; side?: string; liquidity?: string; price?: number; qty?: number; position?: number; kind?: string; text?: string; operator?: string; action?: string; detail?: string; outcome?: string }
interface Page { toMs: number; nextFromMs: number | null; snapshots: Snap[]; decisions: Decision[]; log: Entry[] }
interface Tape { snaps: Snap[]; decisions: Decision[]; log: Entry[]; cutAt: number | null }

const MAX_PAGES = 12
const WINDOWS = [[60_000, '1 min'], [600_000, '10 min'], [3_600_000, '1 hour'], [0, 'all']] as const

function stateOf(s: Snap): [string, string] {
  if (s.killed) return ['Killed', 'bad']
  if (!s.feedOk) return ['Feed gap', 'warn']
  if (!s.operatorOn) return ['Off', 'muted']
  if (!s.inSession) return ['Outside hours', 'muted']
  if (s.overlay === 2) return ['Event pause', 'warn']
  if (s.overlay === 1) return ['Caution', 'warn']
  return s.quoting ? ['Quoting', 'good'] : ['Idle', 'muted']
}

const describe = (e: Entry) =>
  e.type === 'fill' ? `${e.side === 'buy' ? 'bought' : 'sold'} ${int(e.qty)} @ ${px(e.price)} (${e.liquidity === 'take' ? 'taker' : 'maker'}), position ${int(e.position)}`
    : e.type === 'audit' ? `${e.operator}: ${e.action} ${e.detail ?? ''}${e.outcome ? `: ${e.outcome}` : ''}` : e.text ?? ''

export function Replay({ liveId }: { liveId: string | null }) {
  const [sessions, setSessions] = useState<SessionMeta[] | null>(null)
  const [id, setId] = useState('')
  const [symbol, setSymbol] = useState('')
  const [tape, setTape] = useState<Tape | null>(null)
  const [loading, setLoading] = useState(false)
  const [error, setError] = useState('')
  const [nonce, setNonce] = useState(0)
  const [t, setT] = useState(0)
  const [playing, setPlaying] = useState(0)  // -1 back, 0 paused, 1 forward
  const [speed, setSpeed] = useState(60)
  const [win, setWin] = useState<number>(600_000)
  const keep = useRef('')

  useEffect(() => {
    get<{ sessions: SessionMeta[] }>('/api/sessions').then((r) => {
      setSessions(r.sessions)
      setId((x) => x || r.sessions[0]?.id || '')
    }).catch((e) => setError((e as Error).message))
  }, [nonce])
  const session = sessions?.find((s) => s.id === id)
  const syms = useMemo(() => [...(session?.symbols ?? [])].sort(), [session])
  const sym = syms.includes(symbol) ? symbol : syms[0] ?? ''

  useEffect(() => {
    if (!id || !sym) return
    const ac = new AbortController()
    const load = async () => {
      setLoading(true); setError(''); setPlaying(0)
      const out: Tape = { snaps: [], decisions: [], log: [], cutAt: null }
      let from: number | null = 0
      for (let i = 0; i < MAX_PAGES && from !== null; i++) {
        const p: Page = await get<Page>(`/api/sessions/${encodeURIComponent(id)}/timeline?symbol=${encodeURIComponent(sym)}&from=${from}&limit=5000`, ac.signal)
        for (const x of p.snapshots) out.snaps.push(x)
        for (const x of p.decisions) out.decisions.push(x)
        for (const x of p.log) out.log.push(x)
        from = p.nextFromMs
      }
      // Records from before the first book carry no market and would stretch the time axis back to midnight.
      const open = out.snaps.findIndex((s) => s.bid > 0 || s.ask > 0)
      if (open > 0) out.snaps.splice(0, open)
      out.cutAt = from
      setTape(out)
      setLoading(false)
      const same = keep.current === id
      keep.current = id
      const a = out.snaps[0]?.tsMs ?? 0, b = out.snaps[out.snaps.length - 1]?.tsMs ?? 0
      // Another symbol of the same session keeps the moment; a new session starts at its first quote.
      setT((old) => (same && old >= a ? Math.min(old, b) : out.snaps.find((s) => s.quoting)?.tsMs ?? a))
    }
    load().catch((e) => { if (!ac.signal.aborted) { setError((e as Error).message); setTape(null); setLoading(false) } })
    return () => ac.abort()
  }, [id, sym, nonce])

  const snaps = tape?.snaps ?? []
  const first = snaps[0]?.tsMs ?? 0, last = snaps[snaps.length - 1]?.tsMs ?? 0
  useEffect(() => {
    if (!playing) return
    let prev = performance.now(), raf = 0
    const tick = (now: number) => {
      const dt = Math.min(250, now - prev)
      if (dt >= 40) {
        prev = now
        setT((x) => Math.min(last, Math.max(first, x + playing * dt * speed)))
      }
      raf = requestAnimationFrame(tick)
    }
    raf = requestAnimationFrame(tick)
    return () => cancelAnimationFrame(raf)
  }, [playing, speed, first, last])
  useEffect(() => { if ((playing > 0 && t >= last) || (playing < 0 && t <= first)) setPlaying(0) }, [t, playing, first, last])

  const ts = (x: { tsMs: number }) => x.tsMs
  const i = at(snaps, t, ts)
  const now = i >= 0 ? snaps[i] : undefined
  const step = (d: number) => { setPlaying(0); const j = Math.min(snaps.length - 1, Math.max(0, i + d)); if (snaps[j]) setT(snaps[j].tsMs) }
  const jump = (d: number) => {
    const f = (tape?.log ?? []).filter((e) => e.type === 'fill')
    const j = d > 0 ? at(f, t, ts) + 1 : at(f, t - 1, ts)
    if (f[j]) { setPlaying(0); setT(f[j].tsMs) }
  }

  const lines = useMemo(() => {
    const s = tape?.snaps ?? []
    const col = (f: (x: Snap) => number | null) => s.map((x) => [x.tsMs, f(x)] as [number, number | null])
    const price: Series[] = [
      { name: 'market bid', color: 'var(--ink-3)', width: 1.25, points: col((x) => x.bid || null) },
      { name: 'market ask', color: 'var(--ink-2)', width: 1.25, points: col((x) => x.ask || null) },
      { name: 'our bid', color: 'var(--buy)', points: col((x) => (x.ourBidQty ? x.ourBid : null)) },
      { name: 'our ask', color: 'var(--sell)', points: col((x) => (x.ourAskQty ? x.ourAsk : null)) },
    ]
    return { price, position: [{ name: 'position', color: 'var(--accent)', points: col((x) => x.position) }], pnl: [{ name: 'net PnL', color: 'var(--accent)', points: col((x) => x.pnl) }] }
  }, [tape])
  const marks: Mark[] = useMemo(() => (tape?.log ?? []).filter((e) => e.type === 'fill').map((e) => ({ x: e.tsMs, y: e.price!, up: e.side === 'buy',
    hollow: e.liquidity === 'take', color: e.side === 'buy' ? 'var(--buy)' : 'var(--sell)', label: describe(e) })), [tape])
  // The window follows the clock in jumps of a quarter, so the picture holds still while the cursor moves.
  const [x0, x1] = useMemo(() => {
    if (!win || last - first <= win) return [first, Math.max(first + 1, last)]
    const a = Math.min(last - win, Math.max(first, Math.floor(t / (win / 4)) * (win / 4) - win / 2))
    return [a, a + win]
  }, [win, first, last, Math.floor(t / ((win || 1) / 4))])  // eslint-disable-line

  const recent = <T extends { tsMs: number }>(a: T[], n: number) => { const e = at(a, t, ts) + 1; return a.slice(Math.max(0, e - n), e).reverse() }

  if (error && !sessions) return <p className="bad">{error}</p>
  if (!sessions) return <p className="muted">Loading…</p>
  if (sessions.length === 0) return <p className="muted">No recorded sessions yet.</p>
  const [stLabel, stCls] = now ? stateOf(now) : ['–', 'muted']
  return (
    <>
      <div className="row wrap">
        <label>Session <select value={id} onChange={(e) => setId(e.target.value)}>
          {sessions.map((s) => <option key={s.id} value={s.id}>{s.sessionDate}, run {new Date(s.startedUtc).toLocaleString()}{s.id === liveId ? ' (running)' : ''}</option>)}
        </select></label>
        <label>Symbol <select value={sym} onChange={(e) => setSymbol(e.target.value)}>{syms.map((s) => <option key={s}>{s}</option>)}</select></label>
        <label>Show <select value={win} onChange={(e) => setWin(Number(e.target.value))}>{WINDOWS.map(([v, n]) => <option key={v} value={v}>{n}</option>)}</select></label>
        <button onClick={() => setNonce(nonce + 1)}>{id === liveId ? 'Load latest' : 'Reload'}</button>
        {loading && <span className="muted">Loading…</span>}
      </div>
      {error && <p className="bad">{error}</p>}
      {session?.stopped && <p className="warn">Recording ended early: {session.stopped}</p>}
      {tape?.cutAt != null && <p className="warn">Very long recording: loaded up to {hms(tape.cutAt)}.</p>}
      {snaps.length === 0 ? !loading && <p className="muted">Nothing was recorded for this symbol yet.</p> : (
        <div style={{ opacity: loading ? 0.5 : 1 }}>
          <div className="player">
            <div className="row wrap">
              <button onClick={() => jump(-1)} title="Previous fill">⏮ fill</button>
              <button onClick={() => step(-1)} title="One record back">◀</button>
              <button aria-pressed={playing < 0} onClick={() => setPlaying(playing < 0 ? 0 : -1)}>⏪ Rewind</button>
              <button className="primary" onClick={() => setPlaying(playing > 0 ? 0 : 1)}>{playing > 0 ? '⏸ Pause' : '▶ Play'}</button>
              <button onClick={() => step(1)} title="One record forward">▶</button>
              <button onClick={() => jump(1)} title="Next fill">fill ⏭</button>
              <label>Speed <select value={speed} onChange={(e) => setSpeed(Number(e.target.value))}>{[1, 10, 60, 300, 1000].map((v) => <option key={v} value={v}>{v}×</option>)}</select></label>
              <strong className="mono clock" data-testid="replay-clock">{hms(t)}</strong><span className="muted small">ET</span>
            </div>
            <input type="range" aria-label="Moment" min={first} max={last} step={100} value={t} onChange={(e) => { setPlaying(0); setT(Number(e.target.value)) }} />
          </div>
          {now && (
            <div className="tiles" data-testid="replay-state" data-ts={now.tsMs}>
              <div><span>State</span><strong><span className={`badge ${stCls}`}>{stLabel}</span></strong></div>
              <div><span>Market bid</span><strong>{px(now.bid)}</strong><small>{int(now.bidQty)}</small></div>
              <div><span>Market ask</span><strong>{px(now.ask)}</strong><small>{int(now.askQty)}</small></div>
              <div><span>Our bid</span><strong>{now.ourBidQty ? px(now.ourBid) : 'none'}</strong><small>{now.ourBidQty ? int(now.ourBidQty) : ''}</small></div>
              <div><span>Our ask</span><strong>{now.ourAskQty ? px(now.ourAsk) : 'none'}</strong><small>{now.ourAskQty ? int(now.ourAskQty) : ''}</small></div>
              <div><span>Position</span><strong>{int(now.position)}</strong></div>
              <div><span>Net PnL</span><strong>{usd(now.pnl)}</strong></div>
              <div><span>Fills</span><strong>{int(now.fills)}</strong></div>
            </div>
          )}
          <section>
            <Chart title={`${sym} prices, USD`} series={lines.price} marks={marks} x0={x0} x1={x1} cursor={t} onPick={(x) => { setPlaying(0); setT(x) }} format={(v) => v.toFixed(2)} height={260}
              note={<span className="legend"><span><b style={{ color: 'var(--buy)' }}>▲</b> bought</span><span><b style={{ color: 'var(--sell)' }}>▼</b> sold</span></span>} />
            <div className="grid two">
              <Chart title="Position, shares" series={lines.position} x0={x0} x1={x1} cursor={t} onPick={(x) => { setPlaying(0); setT(x) }} format={(v) => int(Math.round(v))} zero height={130} />
              <Chart title="Net PnL, USD" series={lines.pnl} x0={x0} x1={x1} cursor={t} onPick={(x) => { setPlaying(0); setT(x) }} format={usd} zero height={130} />
            </div>
          </section>
          <div className="grid two gap">
            <section className="scroll">
              <h3>Quote decisions up to now</h3>
              <p className="muted small">The reasons are inferred from the recorded state; the engine does not report its own.</p>
              <table className="small"><tbody>{recent(tape!.decisions, 14).map((d, k) => (
                <tr key={k}><td className="mono muted">{hms(d.tsMs)}</td><td>{d.side}</td><td>{d.action}</td>
                  <td className="mono">{d.fromPrice === null ? '' : `${int(d.fromQty)} @ ${px(d.fromPrice)}`}{d.fromPrice !== null && d.toPrice !== null ? ' → ' : ''}{d.toPrice === null ? '' : `${int(d.toQty)} @ ${px(d.toPrice)}`}</td>
                  <td>{d.reason} <span className="muted">(inferred)</span></td></tr>
              ))}</tbody></table>
            </section>
            <section className="scroll">
              <h3>Log up to now</h3>
              <table className="small"><tbody>{recent(tape!.log, 14).map((e, k) => (
                <tr key={k}><td className="mono muted">{hms(e.tsMs)}</td><td><span className="kind">{e.kind ?? e.type}</span></td><td>{describe(e)}</td></tr>
              ))}</tbody></table>
            </section>
          </div>
        </div>
      )}
    </>
  )
}
