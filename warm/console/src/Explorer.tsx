import { useEffect, useMemo, useState } from 'react'
import { Chart, Mark, Point, Series } from './Chart'
import { get, hms, int, px, usd } from './api'

interface Run { run: string; results: number; modifiedMs: number }
interface Summary {
  name: string; error?: string; order_latency_us: number; net_pnl_usd: number; gross_pnl_usd: number; fees_usd: number; net_pnl_no_rebate_usd: number
  fills: number; maker_shares: number; taker_shares: number; max_drawdown_usd: number; markout_10s: number; max_abs_position: number; avg_spread_ticks: number
  kill_switch: boolean; params?: Record<string, number>
}
interface Rows { columns: string[]; rows: (number | string)[][]; total: number }
interface Pick { run: string; lat: number | null; slot: number }

// Slots 1-3 of the validated dark palette: any two of them can sit side by side. Hence at most three runs.
const COLORS = ['#338ced', '#e76624', '#00a888']
const symbolOf = (name: string) => name.replace(/_lat[0-9.]+us$/, '')
const PAGE = 200

export function Explorer() {
  const [runs, setRuns] = useState<{ runs: Run[]; truncated: boolean } | null>(null)
  const [picks, setPicks] = useState<Pick[]>([])
  const [data, setData] = useState<Record<string, Summary[]>>({})
  const [symbol, setSymbol] = useState('')
  const [filter, setFilter] = useState('')
  const [error, setError] = useState('')
  const fail = (e: unknown) => setError((e as Error).message)

  const reload = () => { get<{ runs: Run[]; truncated: boolean }>('/api/backtests').then((r) => { setRuns(r); setError('') }).catch(fail) }
  useEffect(reload, [])

  const toggle = async (run: string) => {
    if (picks.some((p) => p.run === run)) { setPicks(picks.filter((p) => p.run !== run)); return }
    if (picks.length >= COLORS.length) return
    const slot = COLORS.findIndex((_, i) => !picks.some((p) => p.slot === i))
    setPicks([...picks, { run, lat: null, slot }])  // tick the box at once; the numbers follow
    try {
      const s = data[run] ?? (await get<{ results: Summary[] }>(`/api/backtests/summary?run=${encodeURIComponent(run)}`)).results
      const lats = latencies(s)
      setData((d) => ({ ...d, [run]: s }))
      setPicks((ps) => ps.map((p) => (p.run === run ? { ...p, lat: lats.includes(50) ? 50 : lats[0] ?? null } : p)))
    } catch (e) {
      setPicks((ps) => ps.filter((p) => p.run !== run))
      fail(e)
    }
  }

  const cols = useMemo(() => picks.map((p) => {
    const rows = (data[p.run] ?? []).filter((s) => !s.error && (p.lat === null || s.order_latency_us === p.lat))
    return { ...p, color: COLORS[p.slot], label: p.lat === null || latencies(data[p.run] ?? []).length < 2 ? p.run : `${p.run} @ ${p.lat} µs`,
      bad: (data[p.run] ?? []).filter((s) => s.error).length, by: new Map(rows.map((s) => [symbolOf(s.name), s])) }
  }), [picks, data])
  const symbols = useMemo(() => [...new Set(cols.flatMap((c) => [...c.by.keys()]))].sort(), [cols])
  const sel = symbols.includes(symbol) ? symbol : symbols[0] ?? ''
  const top = Math.max(1, ...cols.flatMap((c) => [...c.by.values()].map((s) => Math.abs(s.net_pnl_usd))))

  const sum = (c: (typeof cols)[number], f: (s: Summary) => number) => [...c.by.values()].reduce((a, s) => a + f(s), 0)
  const metrics: [string, (c: (typeof cols)[number]) => string][] = [
    ['Net PnL', (c) => usd(sum(c, (s) => s.net_pnl_usd))],
    ['Net PnL without the maker rebate', (c) => usd(sum(c, (s) => s.net_pnl_no_rebate_usd))],
    ['Gross PnL', (c) => usd(sum(c, (s) => s.gross_pnl_usd))],
    ['Fees (negative: rebates)', (c) => usd(sum(c, (s) => s.fees_usd))],
    ['Net per share', (c) => { const q = sum(c, (s) => s.maker_shares + s.taker_shares); return q ? `${((100 * sum(c, (s) => s.net_pnl_usd)) / q).toFixed(3)}¢` : '–' }],
    ['Fills', (c) => int(sum(c, (s) => s.fills))],
    ['Shares, maker / taker', (c) => `${int(sum(c, (s) => s.maker_shares))} / ${int(sum(c, (s) => s.taker_shares))}`],
    ['Markout after 10 s, per share', (c) => { const q = sum(c, (s) => s.maker_shares + s.taker_shares); return q ? `${((100 * sum(c, (s) => s.markout_10s * (s.maker_shares + s.taker_shares))) / q).toFixed(3)}¢` : '–' }],
    ['Losing symbols', (c) => `${[...c.by.values()].filter((s) => s.net_pnl_usd < 0).length} of ${c.by.size}`],
    ['Largest single-symbol drawdown', (c) => usd(Math.max(0, ...[...c.by.values()].map((s) => s.max_drawdown_usd)))],
    ['Quote size, position limit', (c) => { const p = [...c.by.values()][0]?.params; return p ? `${int(p.quote_qty)}, ${int(p.max_position)}` : '–' }],
  ]

  if (error && !runs) return <p className="bad">{error}</p>
  if (!runs) return <p className="muted">Loading…</p>
  if (runs.runs.length === 0) return <p className="muted">No backtest results yet. Run <code>backtest --out results/NAME</code> and they appear here. <button onClick={reload}>Look again</button></p>
  const list = runs.runs.filter((r) => r.run.toLowerCase().includes(filter.toLowerCase()))
  return (
    <div className="split">
      <section className="runs">
        <h3>Runs</h3>
        <div className="row"><input aria-label="Filter runs" placeholder="Filter" value={filter} onChange={(e) => setFilter(e.target.value)} /><button onClick={reload}>Refresh</button></div>
        <ul>{list.map((r) => {
          const p = picks.find((x) => x.run === r.run)
          const lats = p ? latencies(data[r.run] ?? []) : []
          return (
            <li key={r.run}>
              <label><input type="checkbox" checked={!!p} disabled={!p && picks.length >= COLORS.length} onChange={() => toggle(r.run)} />
                {p && <i className="key" style={{ background: COLORS[p.slot] }} />}<span>{r.run === '_root' ? '(results folder)' : r.run}
                  <span className="muted small"> {r.results} result{r.results === 1 ? '' : 's'}, {new Date(r.modifiedMs).toLocaleString()}</span></span></label>
              {p && lats.length > 1 && <select aria-label={`Latency for ${r.run}`} value={p.lat ?? ''} onChange={(e) => setPicks(picks.map((x) => (x === p ? { ...x, lat: Number(e.target.value) } : x)))}>
                {lats.map((l) => <option key={l} value={l}>{l} µs</option>)}
              </select>}
            </li>
          )
        })}</ul>
        {runs.truncated && <p className="muted small">Only the newest runs are listed.</p>}
        <p className="muted small">Pick up to three to compare.</p>
      </section>
      <div className="results">
        {error && <p className="bad">{error}</p>}
        {cols.length === 0 ? <p className="muted">Pick a run on the left.</p> : <>
          <section className="scroll">
            <h3>Comparison</h3>
            <table><thead><tr><th></th>{cols.map((c) => <th key={c.run} className="r"><i className="key" style={{ background: c.color }} />{c.label}</th>)}</tr></thead>
              <tbody>{metrics.map(([name, f]) => <tr key={name}><td>{name}</td>{cols.map((c) => <td key={c.run} className="r mono">{f(c)}</td>)}</tr>)}</tbody></table>
            {cols.some((c) => c.bad > 0) && <p className="warn small">Some results could not be read and are left out.</p>}
          </section>
          <section className="scroll">
            <h3>Net PnL by symbol</h3>
            <table className="pick"><thead><tr><th>Symbol</th>{cols.map((c) => <th key={c.run} className="r" colSpan={2}><i className="key" style={{ background: c.color }} />{c.label}</th>)}</tr></thead>
              <tbody>{symbols.map((s) => (
                <tr key={s} className={s === sel ? 'changed' : ''}>
                  <td><button className="link" aria-pressed={s === sel} onClick={() => setSymbol(s)}>{s}</button></td>
                  {cols.map((c) => {
                    const v = c.by.get(s)
                    return [<td key={c.run + 'b'} className="barcell">{v && <span className="diverge"><i style={{ background: c.color, width: `${(50 * Math.abs(v.net_pnl_usd)) / top}%`, [v.net_pnl_usd < 0 ? 'right' : 'left']: '50%' }} /></span>}</td>,
                      <td key={c.run} className="r mono">{v ? usd(v.net_pnl_usd) : '–'}{v?.kill_switch && <span className="bad small"> killed</span>}</td>]
                  })}
                </tr>
              ))}</tbody></table>
          </section>
          {sel && <Detail symbol={sel} cols={cols.filter((c) => c.by.has(sel)).map((c) => ({ run: c.run, label: c.label, color: c.color, name: c.by.get(sel)!.name }))} />}
        </>}
      </div>
    </div>
  )
}

function latencies(s: Summary[]): number[] { return [...new Set(s.filter((x) => !x.error).map((x) => x.order_latency_us))].sort((a, b) => a - b) }

interface Col { run: string; label: string; color: string; name: string }
const q = (c: Col) => `run=${encodeURIComponent(c.run)}&name=${encodeURIComponent(c.name)}`

function Detail({ symbol, cols }: { symbol: string; cols: Col[] }) {
  const id = cols.map(q).join('|')
  const [pnl, setPnl] = useState<Record<string, Rows>>({})
  const [run, setRun] = useState('')
  const [fills, setFills] = useState<{ key: string; data: Rows } | null>(null)
  const [page, setPage] = useState(0)
  const [error, setError] = useState('')
  const c = cols.find((x) => x.run === run) ?? cols[0]
  const key = q(c)
  useEffect(() => {
    const ac = new AbortController()
    setError('')
    for (const x of cols) get<Rows>(`/api/backtests/pnl?${q(x)}&points=3000`, ac.signal).then((r) => setPnl((p) => ({ ...p, [q(x)]: r }))).catch((e) => { if (!ac.signal.aborted) setError((e as Error).message) })
    return () => ac.abort()
  }, [id])  // eslint-disable-line
  useEffect(() => {
    const ac = new AbortController()
    setPage(0)
    get<Rows>(`/api/backtests/fills?${key}&limit=5000`, ac.signal).then((data) => setFills({ key, data })).catch((e) => { if (!ac.signal.aborted) setError((e as Error).message) })
    return () => ac.abort()
  }, [key])

  const column = (r: Rows | undefined, name: string): Point[] => {
    if (!r) return []
    const t = r.columns.indexOf('time_s'), v = r.columns.indexOf(name)
    return t < 0 || v < 0 ? [] : r.rows.map((x) => [Number(x[t]) * 1000, Number(x[v])])
  }
  const curves: Series[] = useMemo(() => cols.map((x) => ({ name: x.label, color: x.color, points: column(pnl[q(x)], 'net_pnl_usd') })), [pnl, id])  // eslint-disable-line
  const mid: Series[] = useMemo(() => [{ name: 'mid price', color: 'var(--ink-2)', width: 1.5, points: column(pnl[key], 'mid_usd') }], [pnl, key])
  const pos: Series[] = useMemo(() => [{ name: 'position', color: c.color, points: column(pnl[key], 'position') }], [pnl, key, c.color])
  const list = useMemo(() => {
    if (!fills || fills.key !== key) return []
    const i = (n: string) => fills.data.columns.indexOf(n)
    const [t, s, p, n, l] = [i('time_s'), i('side'), i('price_usd'), i('qty'), i('liquidity')]
    return fills.data.rows.map((x) => ({ ms: Number(x[t]) * 1000, buy: x[s] === 'B', price: Number(x[p]), qty: Number(x[n]), maker: x[l] === 'make' }))
  }, [fills, key])
  const marks: Mark[] = useMemo(() => list.map((f) => ({ x: f.ms, y: f.price, up: f.buy, hollow: !f.maker, color: f.buy ? 'var(--buy)' : 'var(--sell)',
    label: `${f.buy ? 'bought' : 'sold'} ${int(f.qty)} @ ${px(f.price)}, ${f.maker ? 'maker' : 'taker'}` })), [list])
  const xs = curves.flatMap((s) => (s.points.length ? [s.points[0][0], s.points[s.points.length - 1][0]] : []))
  const x0 = xs.length ? Math.min(...xs) : 34_200_000, x1 = xs.length ? Math.max(...xs) : 57_600_000

  return (
    <section>
      <h3>{symbol}</h3>
      {error && <p className="bad">{error}</p>}
      <Chart title={`${symbol} net PnL, USD`} series={curves} x0={x0} x1={x1} format={usd} zero height={220} />
      {cols.length > 1 && <div className="row"><label>Price and fills of <select value={c.run} onChange={(e) => setRun(e.target.value)}>{cols.map((x) => <option key={x.run} value={x.run}>{x.label}</option>)}</select></label></div>}
      <Chart title={`${symbol} mid price and fills, USD`} series={mid} marks={marks} x0={x0} x1={x1} format={(v) => v.toFixed(2)} height={260}
        note={<span className="legend"><span><b style={{ color: 'var(--buy)' }}>▲</b> bought</span><span><b style={{ color: 'var(--sell)' }}>▼</b> sold</span><span>hollow: taker</span></span>} />
      <Chart title={`${symbol} position, shares`} series={pos} x0={x0} x1={x1} format={(v) => int(Math.round(v))} zero height={130} />
      {fills && fills.key === key && fills.data.total > fills.data.rows.length && <p className="warn small">Showing the first {int(fills.data.rows.length)} of {int(fills.data.total)} fills.</p>}
      <details>
        <summary>Fills as a table ({int(list.length)})</summary>
        <div className="scroll"><table className="small"><thead><tr><th>Time (ET)</th><th>Side</th><th className="r">Shares</th><th className="r">Price</th><th>Liquidity</th></tr></thead>
          <tbody>{list.slice(page * PAGE, (page + 1) * PAGE).map((f, i) => <tr key={i}><td className="mono">{hms(f.ms)}</td><td>{f.buy ? 'buy' : 'sell'}</td><td className="r mono">{int(f.qty)}</td><td className="r mono">{px(f.price)}</td><td>{f.maker ? 'maker' : 'taker'}</td></tr>)}</tbody></table></div>
        {list.length > PAGE && <div className="row"><button disabled={page === 0} onClick={() => setPage(page - 1)}>Previous</button><span className="muted">page {page + 1} of {Math.ceil(list.length / PAGE)}</span>
          <button disabled={(page + 1) * PAGE >= list.length} onClick={() => setPage(page + 1)}>Next</button></div>}
      </details>
    </section>
  )
}
