import { KeyboardEvent, PointerEvent, ReactNode, useEffect, useMemo, useRef, useState } from 'react'
import { hms } from './api'

export type Point = [x: number, y: number | null]  // x in ms after midnight; null breaks the line
export interface Series { name: string; color: string; points: Point[]; dash?: boolean; width?: number }
export interface Mark { x: number; y: number; up: boolean; hollow?: boolean; color: string; label: string }

/** Largest index with points[i][0] <= x, or -1. */
export function at<T>(a: T[], x: number, key: (t: T) => number): number {
  let lo = 0, hi = a.length
  while (lo < hi) { const m = (lo + hi) >> 1; if (key(a[m]) <= x) lo = m + 1; else hi = m }
  return lo - 1
}

function ticks(lo: number, hi: number, n: number): number[] {
  const raw = (hi - lo) / n
  const mag = 10 ** Math.floor(Math.log10(raw))
  const step = [1, 2, 2.5, 5, 10].map((m) => m * mag).find((s) => s >= raw)!
  const out: number[] = []
  for (let v = Math.ceil(lo / step) * step; v <= hi + step * 1e-6; v += step) out.push(Math.abs(v) < step * 1e-6 ? 0 : v)
  return out
}

const TIME_STEPS = [1, 5, 10, 30, 60, 120, 300, 600, 1800, 3600, 7200].map((s) => s * 1000)
const M = { l: 70, r: 20, t: 10, b: 22 }

/** Lines that hold their value until the next point (prices, positions and PnL change in steps), thinned to pixels. */
function path(points: Point[], x0: number, x1: number, sx: (v: number) => number, sy: (v: number) => number): string {
  let d = '', pen = false, last = 0, col = -1, lo = 0, hi = 0
  const first = Math.max(0, at(points, x0, (p) => p[0]))
  const flush = () => { if (col >= 0 && lo !== hi) d += `V${lo.toFixed(1)}V${hi.toFixed(1)}V${last.toFixed(1)}` }
  for (let i = first; i < points.length; i++) {
    const [x, y] = points[i]
    if (x > x1) break
    const X = sx(Math.max(x, x0))
    if (y === null) { flush(); col = -1; if (pen) d += `H${X.toFixed(1)}`; pen = false; continue }
    const Y = sy(y)
    if (!pen) { flush(); d += `M${X.toFixed(1)} ${Y.toFixed(1)}`; pen = true; col = Math.floor(X); lo = hi = last = Y; continue }
    if (Math.floor(X) === col) { lo = Math.min(lo, Y); hi = Math.max(hi, Y); last = Y; continue }
    flush()
    d += `H${X.toFixed(1)}V${Y.toFixed(1)}`
    col = Math.floor(X); lo = hi = last = Y
  }
  flush()
  if (pen) d += `H${sx(x1).toFixed(1)}`
  return d
}

export function Chart({ title, series, marks = [], x0, x1, format, height = 200, zero = false, cursor, onPick, note }: {
  title: string; series: Series[]; marks?: Mark[]; x0: number; x1: number; format: (v: number) => string
  height?: number; zero?: boolean; cursor?: number; onPick?: (x: number) => void; note?: ReactNode
}) {
  const box = useRef<HTMLDivElement>(null)
  const [w, setW] = useState(600)
  const [hover, setHover] = useState<number | null>(null)
  useEffect(() => {
    const el = box.current
    if (!el) return
    const ro = new ResizeObserver(() => setW(Math.max(220, el.clientWidth)))
    ro.observe(el)
    return () => ro.disconnect()
  }, [])
  const span = Math.max(1, x1 - x0)
  const shown = useMemo(() => marks.filter((m) => m.x >= x0 && m.x <= x1), [marks, x0, x1])
  const [y0, y1] = useMemo(() => {
    let lo = Infinity, hi = -Infinity
    const see = (v: number) => { if (v < lo) lo = v; if (v > hi) hi = v }
    for (const s of series)
      for (let i = Math.max(0, at(s.points, x0, (p) => p[0])); i < s.points.length && s.points[i][0] <= x1; i++) { const v = s.points[i][1]; if (v !== null) see(v) }
    for (const m of shown) see(m.y)
    if (zero) see(0)
    if (lo > hi) return [0, 1]
    const pad = hi === lo ? Math.max(Math.abs(hi) * 0.001, zero ? 1 : 0.01) : (hi - lo) * 0.07
    return [lo - pad, hi + pad]
  }, [series, shown, x0, x1, zero])
  const sx = (v: number) => M.l + ((v - x0) / span) * (w - M.l - M.r)
  const sy = (v: number) => M.t + (1 - (v - y0) / (y1 - y0)) * (height - M.t - M.b)
  const lines = useMemo(() => series.map((s) => path(s.points, x0, x1, sx, sy)), [series, x0, x1, w, y0, y1, height])  // eslint-disable-line
  const step = TIME_STEPS.find((s) => span / s <= Math.max(2, (w - M.l) / 90)) ?? 7_200_000
  const xt: number[] = []
  for (let v = Math.ceil(x0 / step) * step; v <= x1; v += step) xt.push(v)
  const yt = ticks(y0, y1, Math.max(4, Math.floor(height / 45)))

  const move = (e: PointerEvent<SVGSVGElement>) => {
    const r = e.currentTarget.getBoundingClientRect()
    setHover(Math.min(x1, Math.max(x0, x0 + ((e.clientX - r.left - M.l) / (w - M.l - M.r)) * span)))
  }
  const key = (e: KeyboardEvent) => {
    const d = e.key === 'ArrowLeft' ? -1 : e.key === 'ArrowRight' ? 1 : 0
    if (!d) return
    e.preventDefault()
    setHover((h) => Math.min(x1, Math.max(x0, (h ?? (x0 + x1) / 2) + (d * span) / 100)))
  }
  const near = hover === null ? [] : shown.filter((m) => Math.abs(sx(m.x) - sx(hover)) <= 6).slice(0, 4)
  const hx = hover === null ? 0 : sx(hover)

  return (
    <figure className="chart">
      <figcaption>
        <span>{title}</span>
        {series.length > 1 && <span className="legend">{series.map((s) => <span key={s.name}><i style={{ background: s.color }} />{s.name}</span>)}</span>}
        {note && <span className="muted">{note}</span>}
      </figcaption>
      <div ref={box} className="plot">
        <svg width={w} height={height} role="img" aria-label={`${title}, ${hms(x0)} to ${hms(x1)}`} tabIndex={0}
          onPointerMove={move} onPointerLeave={() => setHover(null)} onBlur={() => setHover(null)} onKeyDown={key}
          onClick={() => hover !== null && onPick?.(hover)} style={{ cursor: onPick ? 'pointer' : 'crosshair' }}>
          {yt.map((v) => <g key={v}><line x1={M.l} x2={w - M.r} y1={sy(v)} y2={sy(v)} className={v === 0 && zero ? 'axis' : 'gridline'} />
            <text x={M.l - 8} y={sy(v) + 4} textAnchor="end">{format(v)}</text></g>)}
          {xt.map((v) => <text key={v} x={sx(v)} y={height - 6} textAnchor="middle">{step < 60_000 ? hms(v) : hms(v).slice(0, 5)}</text>)}
          {series.map((s, i) => <path key={s.name} d={lines[i]} fill="none" stroke={s.color} strokeWidth={s.width ?? 2} strokeDasharray={s.dash ? '4 3' : undefined} strokeLinejoin="round" />)}
          {shown.map((m, i) => {
            const X = sx(m.x), Y = sy(m.y), d = m.up ? `M${X} ${Y - 5}l5 9h-10z` : `M${X} ${Y + 5}l5 -9h-10z`
            return <path key={i} d={d} fill={m.hollow ? 'var(--panel)' : m.color} stroke={m.hollow ? m.color : 'var(--panel)'} strokeWidth={m.hollow ? 1.5 : 1} />
          })}
          {cursor !== undefined && cursor >= x0 && cursor <= x1 && <line x1={sx(cursor)} x2={sx(cursor)} y1={M.t} y2={height - M.b} className="cursor" />}
          {hover !== null && <line x1={hx} x2={hx} y1={M.t} y2={height - M.b} className="cross" />}
        </svg>
        {hover !== null && (
          <div className="tip" style={hx > w / 2 ? { right: w - hx + 10 } : { left: hx + 10 }}>
            <div className="muted">{hms(hover)}</div>
            {series.map((s) => {
              const i = at(s.points, hover, (p) => p[0])
              const v = i < 0 ? null : s.points[i][1]
              return <div key={s.name}><i style={{ background: s.color }} /><strong>{v === null ? '–' : format(v)}</strong> {s.name}</div>
            })}
            {near.map((m, i) => <div key={i} className="mark">{m.label}</div>)}
          </div>
        )}
      </div>
    </figure>
  )
}
