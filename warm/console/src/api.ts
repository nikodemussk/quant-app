// Types mirror the JSON the warm path publishes (WarmApp.publishState) and the REST edge (WebServer).

export interface Params {
  gamma: number; k: number; tauSeconds: number; minHalfSpreadTicks: number; skewTicksAtMax: number; pullImbalance: number
  quoteQty: number; maxPosition: number; requoteTicks: number; maxSpreadTicks: number; joinOnly: number
  maxOrderQty: number; maxOrderNotionalUsd: number; riskMaxPosition: number; collarTicks: number; maxMsgsPerSecond: number
}

export interface SymbolRow {
  id: number; symbol: string; name: string; venue: string; tick: number; lot: number
  ts?: string; overlay?: number; operatorOn?: boolean; inSession?: boolean; quoting?: boolean; killed?: boolean; feedOk?: boolean; sessionOver?: boolean
  working?: number; bid?: number; bidQty?: number; ask?: number; askQty?: number
  ourBid?: number; ourBidQty?: number; ourAsk?: number; ourAskQty?: number
  position?: number; pnl?: number; fees?: number; fair?: number
  ordersSent?: number; cancels?: number; replaces?: number; riskRejects?: number; fills?: number; makerShares?: number; takerShares?: number
  warmPosition?: number; warmPnl?: number; reconciled?: 'agree' | 'pending' | 'break'; params?: Params
}

export interface Proposal {
  id: number; symId: number; symbol: string; proposer: string; reason: string | null
  before: Params; after: Params; raised: string[]; wallMs: number; status: string; decidedBy: string | null
}

export interface Command { seq: number; operator: string; action: string; detail: string; wallMs: number; status: string; result: string }

export interface State {
  version: number
  engine: { connected: boolean; clock?: string; speed?: number; progress?: number; messages?: number; done?: boolean; killed: boolean; telemetryRecords: number }
  symbols: SymbolRow[]
  risk: {
    status: { grossUsd: number; netUsd: number; pnlUsd: number; peakPnlUsd: number; drawdownUsd: number; rejectsPerMinute: number; breach: string | null }
    limits: { maxGrossUsd: number; maxNetUsd: number; maxDrawdownUsd: number; maxRejectsPerMinute: number }
  }
  reconciliation: { checks: number; breaks: number }
  proposals: Proposal[]
  commands: Command[]
  events: { wallMs: number; ts: string; symbol: string; kind: string; text: string }[]
  fills: { ts: string; symbol: string; side: string; liquidity: string; price: number; qty: number; position: number }[]
  tickStore: string
  info: {
    enabled: boolean; actMode: string; clockMs: number
    events: { publishedMs: number; seenMs: number; source: string; kind: string; symbol: string; headline: string; url: string; sentiment: number; material: boolean; acts: boolean }[]
    windows: { key: string; symbol: string; level: number; untilMs: number; reason: string }[]
    sources: { name: string; everySeconds: number; lastOkMs: number; polls: number; events: number; errors: number; lastError: string }[]
  }
  refDataWarnings: string[]
}

export interface AuditEntry { seq: number; utc: string; operator: string; action: string; detail: string; outcome: string; hash: string }

export async function post<T = unknown>(path: string, body: object): Promise<T> {
  const r = await fetch(path, { method: 'POST', headers: { 'Content-Type': 'application/json' }, body: JSON.stringify(body) })
  const j = await r.json()
  if (!j.ok) throw new Error(j.error ?? `HTTP ${r.status}`)
  return j.result as T
}

export const PARAM_INFO: { name: keyof Params; label: string; limit: boolean; step: number; help: string }[] = [
  { name: 'quoteQty', label: 'Quote size (shares)', limit: true, step: 100, help: 'Size of each bid and offer; whole lots' },
  { name: 'maxPosition', label: 'Quoting position limit', limit: true, step: 100, help: 'Inventory where the skew reaches its maximum and the adding side stops' },
  { name: 'riskMaxPosition', label: 'Risk position limit', limit: true, step: 100, help: 'Hard limit checked on every order' },
  { name: 'maxOrderQty', label: 'Max order size', limit: true, step: 100, help: 'Hard limit per order' },
  { name: 'maxOrderNotionalUsd', label: 'Max order notional (USD)', limit: true, step: 10000, help: 'Hard limit per order' },
  { name: 'collarTicks', label: 'Price collar (ticks)', limit: true, step: 1, help: 'Max distance of an order from fair value' },
  { name: 'maxMsgsPerSecond', label: 'Message throttle (/s)', limit: true, step: 10, help: 'Orders, replaces and cancels per second' },
  { name: 'gamma', label: 'Risk aversion γ', limit: false, step: 0.01, help: 'Avellaneda–Stoikov inventory penalty' },
  { name: 'k', label: 'Arrival decay k', limit: false, step: 10, help: 'Per USD of distance from mid' },
  { name: 'tauSeconds', label: 'Horizon τ (s)', limit: false, step: 1, help: 'Holding horizon for the inventory penalty' },
  { name: 'minHalfSpreadTicks', label: 'Min half-spread (ticks)', limit: false, step: 0.5, help: 'Never quote tighter than this around fair value' },
  { name: 'skewTicksAtMax', label: 'Skew at max position (ticks)', limit: false, step: 0.5, help: 'Linear inventory skew' },
  { name: 'pullImbalance', label: 'R2 pull imbalance', limit: false, step: 0.1, help: 'Pull a side whose queue imbalance is below −x (2 disables)' },
  { name: 'joinOnly', label: 'R1 join only (0/1)', limit: false, step: 1, help: 'Never quote better than the best other traders show' },
  { name: 'requoteTicks', label: 'Requote threshold (ticks)', limit: false, step: 1, help: 'Keep queue priority unless the target moves this far' },
  { name: 'maxSpreadTicks', label: 'R3 max spread (ticks)', limit: false, step: 1, help: 'Quote only while the spread is at most this' },
]

export const usd = (v: number | undefined, d = 2) =>
  v === undefined || Number.isNaN(v) ? '–' : (v < 0 ? '−$' : '$') + Math.abs(v).toLocaleString('en-US', { minimumFractionDigits: d, maximumFractionDigits: d })
export const px = (v: number | undefined) => (!v ? '–' : v.toFixed(2))
export const int = (v: number | undefined) => (v === undefined ? '–' : v.toLocaleString('en-US'))
