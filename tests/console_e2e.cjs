#!/usr/bin/env node
// Drives the console in a real browser against the real engine and warm path, on synthetic data.
//
//   node tests/console_e2e.cjs [--bin build] [--jar warm/out/quant-warm.jar] [--port 18250] [--shots DIR] [--headed]
//
// Needs mm_engine, synth_market and backtest in --bin, the jar, warm/console-dist and Playwright with Chromium.
// Skips (exit 0) when Playwright or a binary is missing. Everything it writes goes to a temporary folder, with random passwords.
// Besides each step it fails on any uncaught page error, console error, CSP violation or request to another host.
const { spawn, spawnSync } = require('child_process')
const crypto = require('crypto')
const fs = require('fs')
const os = require('os')
const path = require('path')

const opt = { bin: 'build', jar: 'warm/out/quant-warm.jar', port: '18250', shots: '' }
for (let i = 2; i < process.argv.length; i++) {
  const k = process.argv[i].replace(/^--/, '')
  if (k === 'headed') opt.headed = true
  else if (k in opt && process.argv[i + 1]) opt[k] = process.argv[++i]
  else { console.error(`unknown option ${process.argv[i]}`); process.exit(2) }
}
process.chdir(path.join(__dirname, '..'))
const skip = (why) => { console.log(`console_e2e: skipped, ${why}`); process.exit(0) }
let chromium
try { ({ chromium } = require('playwright')) } catch { skip('Playwright is not installed') }
const exe = (n) => [n, `${n}.exe`, `Release/${n}.exe`].map((x) => path.join(opt.bin, x)).find((p) => fs.existsSync(p)) ?? skip(`no ${n} in ${opt.bin}`)
const [ENGINE, SYNTH, BACKTEST] = ['mm_engine', 'synth_market', 'backtest'].map(exe)
if (!fs.existsSync(opt.jar)) skip(`no ${opt.jar}`)

const tmp = fs.mkdtempSync(path.join(os.tmpdir(), 'qa-console-'))
const at = (...p) => path.join(tmp, ...p)
const URL_ = `http://localhost:${opt.port}`
const SYMS = ['ZSIDX', 'ZSBNK', 'ZSTEL', 'ZSCAR']
const PW = Object.fromEntries(['alice', 'bob', 'vic'].map((u) => [u, crypto.randomBytes(15).toString('base64url')]))
const HOSTILE = '<img src=x onerror=alert(1)>'
const procs = []
let failed = 0, passed = 0
const check = (ok, what) => { ok ? passed++ : failed++; console.log(`  ${ok ? 'ok   ' : 'FAIL '} ${what}`); return ok }
const run = (cmd, args, extra = {}) => {
  const r = spawnSync(cmd, args, { encoding: 'utf8', ...extra })
  if (r.status !== 0) throw new Error(`${cmd} ${args[0]} failed: ${r.stderr || r.stdout || r.error}`)
}
const start = (name, cmd, args) => {
  const log = fs.openSync(at(`${name}.log`), 'a')
  const p = spawn(cmd, args, { stdio: ['ignore', log, log] })
  procs.push(p)
  return p
}
const sleep = (ms) => new Promise((r) => setTimeout(r, ms))

const problems = []
const allowed = []  // [status, path] of refusals a step provokes on purpose; the browser logs each as an error
function watch(page, who) {
  page.on('pageerror', (e) => problems.push(`${who}: ${e.message}`))
  page.on('console', (m) => {
    if (m.type() !== 'error') return
    const u = m.location().url
    const i = allowed.findIndex(([s, p]) => u.endsWith(p) && m.text().includes(String(s)))
    if (i >= 0) allowed.splice(i, 1)
    else problems.push(`${who}: ${m.text()} (${u})`)
  })
  page.on('request', (r) => { if (!r.url().startsWith(URL_) && !r.url().startsWith('data:')) problems.push(`${who}: request to ${r.url()}`) })
}
const page = async (browser, who, options = {}) => {
  const ctx = await browser.newContext({ viewport: { width: 1440, height: 900 }, acceptDownloads: true, ...options })
  await ctx.addInitScript(() => document.addEventListener('securitypolicyviolation', (e) => console.error(`CSP violation: ${e.violatedDirective} ${e.blockedURI}`)))
  const p = await ctx.newPage()
  p.setDefaultTimeout(15000)
  watch(p, who)
  await p.goto(URL_)
  return p
}
const signIn = async (p, user, pw = PW[user]) => {
  await p.getByLabel('User name').fill(user)
  await p.getByLabel('Password').fill(pw)
  await p.getByRole('button', { name: 'Sign in' }).click()
}
const shot = async (p, name, full = true) => {
  if (!opt.shots) return
  fs.mkdirSync(opt.shots, { recursive: true })
  await p.mouse.move(0, 0)
  await p.evaluate(() => window.scrollTo(0, 0))
  await p.screenshot({ path: path.join(opt.shots, `${name}.png`), fullPage: full })
}
const tab = (p, name) => p.getByRole('navigation').getByRole('button', { name, exact: typeof name === 'string' }).click()
const seen = async (loc, what, timeout = 15000) => check(await loc.first().waitFor({ timeout }).then(() => true, () => false), what)
const api = (p, url) => p.evaluate(async (u) => (await fetch(u)).json(), url)
const until = async (f, ms = 15000) => { for (const end = Date.now() + ms; Date.now() < end; await sleep(150)) { const v = await f(); if (v) return v } return null }

async function main() {
  console.log(`console_e2e: preparing in ${tmp}`)
  run(SYNTH, ['--root', at('day'), '--seed', '42'])
  for (const [name, qty, lat] of [['size200', '200', ['--latency-us', '50']], ['size100', '100', ['--latency-us', '50']], ['sweep', '200', ['--sweep-latency', '50,500']]])
    for (const s of SYMS.slice(0, 3)) {
      fs.mkdirSync(at('results', 'demo', name), { recursive: true })
      run(BACKTEST, ['--itch', at('day', `${s}_ITCH50.bin`), '--symbols', s, '--qty', qty, ...lat, '--out', at('results', 'demo', name)])
    }
  const replay = 'date,time,zone,scope,kind,level,before_min,after_min,title\n2020-01-02,09:45,America/New_York,ALL,MACRO,1,1,3,' + HOSTILE + '\n'
  fs.mkdirSync(at('run'))
  fs.writeFileSync(at('run', 'replay_events.csv'), replay)
  start('engine', ENGINE, ['--root', at('day'), '--symbols', SYMS.join(','), '--run-dir', at('run'), '--new-session', '1', '--speed', '60', '--start-at', '09:29'])
  start('warm', 'java', ['-jar', opt.jar, '--run-dir', at('run'), '--port', opt.port, '--console', 'warm/console-dist', '--session-date', '2020-01-02',
    '--instruments', at('day', 'instruments.csv'), '--replay-events', at('run', 'replay_events.csv'), '--ingest', 'replay-only', '--users', at('users.json'),
    '--results-dir', at('results'), '--sessions-dir', at('sessions'), '--tickstore-dir', at('ticks'), '--events-dir', at('events')])
  if (!(await until(() => fetch(`${URL_}/api/session`).then((r) => r.ok, () => false), 30000))) throw new Error('the warm path did not start')

  const browser = await chromium.launch({ headless: !opt.headed })
  try {
    // ---- first run and signing in
    const a = await page(browser, 'alice')
    await seen(a.getByText('No accounts exist yet'), 'first run explains how to create accounts')
    check((await a.getByLabel('Password').count()) === 0, 'and offers no sign-in form or default password')
    await shot(a, '01-setup')
    for (const [u, role] of [['alice', 'trader'], ['bob', 'approver'], ['vic', 'viewer']])
      run('java', ['-cp', opt.jar, 'com.quantapp.warm.auth.UserAdmin', 'add', u, '--role', role, '--users', at('users.json'), '--password-stdin'], { input: PW[u] + '\n' })
    await seen(a.getByLabel('Password'), 'the page notices the new accounts by itself')
    allowed.push([401, '/api/login'])
    await signIn(a, 'alice', 'not the password')
    await seen(a.getByRole('alert').getByText('wrong user name or password'), 'a wrong password is refused')
    check((await a.getByLabel('Password').inputValue()) === '', 'and the password field is cleared')
    await shot(a, '02-login')
    await signIn(a, 'alice')
    await seen(a.getByTestId('user').getByText('alice'), 'alice signs in and sees their name and role')
    const cookies = await a.context().cookies()
    check(cookies.length === 1 && cookies[0].httpOnly && cookies[0].sameSite === 'Strict', 'the session cookie is HttpOnly and SameSite=Strict')
    check((await a.evaluate(() => localStorage.length + sessionStorage.length + document.cookie.length)) === 0, 'nothing is kept where a script could read it')
    await a.reload()
    await seen(a.getByTestId('user'), 'a reload keeps alice signed in')

    // ---- desk
    await seen(a.locator('.badge', { hasText: 'Quoting' }), 'symbols are quoting')
    check((await a.locator('table.desk tbody tr').count()) === SYMS.length, `the desk lists ${SYMS.length} symbols`)
    await until(async () => (await api(a, '/api/state')).symbols.every((s) => s.fills > 0), 40000)
    await shot(a, '03-desk')

    // ---- a viewer may look and kill, nothing else
    const v = await page(browser, 'vic')
    await signIn(v, 'vic')
    await seen(v.locator('table.desk tbody tr'), 'the viewer sees the desk')
    check((await v.getByRole('button', { name: /Turn o|Flatten/ }).count()) === 0, 'but no trading buttons')
    check(await v.getByLabel('Replay speed').isDisabled(), 'and cannot change the speed')
    await tab(v, 'Parameters')
    check((await v.locator('.params input:enabled').count()) === 0 && (await v.getByRole('button', { name: 'Apply' }).isDisabled()), 'and cannot edit parameters')
    allowed.push([403, '/api/flatten'])
    check((await v.evaluate(async () => (await fetch('/api/flatten', { method: 'POST', headers: { 'Content-Type': 'application/json' }, body: '{"symbol":"ALL","operator":"alice"}' })).status)) === 403,
      'and the server refuses a forged command, whatever name it carries')

    // ---- four eyes
    await tab(a, 'Parameters')
    await a.getByLabel('Quoting position limit').fill('3000')
    await a.getByPlaceholder('Reason (recorded').fill('more room')
    await shot(a, '04-parameters')
    await a.getByRole('button', { name: 'Propose' }).click()
    await tab(a, /Approvals/)
    await seen(a.getByText('maxPosition 2000 → 3000'), 'raising a limit becomes a proposal')
    check(await a.getByRole('button', { name: 'Approve' }).isDisabled(), 'the proposer cannot approve it')
    const b = await page(browser, 'bob')
    await signIn(b, 'bob')
    await tab(b, /Approvals/)
    await shot(b, '05-approvals')
    await b.getByRole('button', { name: 'Approve' }).click()
    await seen(b.locator('.badge', { hasText: 'approved' }), 'bob approves it')
    check(!!(await until(async () => (await api(b, '/api/state')).symbols[0].params.maxPosition === 3000)), 'and the engine runs with the new limit')
    await tab(a, 'Parameters')
    await a.getByLabel('Quoting position limit').fill('1000')
    await a.getByRole('button', { name: 'Apply' }).click()
    check(!!(await until(async () => (await api(a, '/api/state')).symbols[0].params.maxPosition === 1000)), 'lowering a limit applies at once')

    // ---- kill and re-arm
    await v.getByRole('button', { name: 'KILL' }).click()
    await seen(a.locator('.banner.bad', { hasText: 'Kill switch tripped' }), 'the viewer trips the kill switch and everyone sees it')
    check(!!(await until(async () => (await api(a, '/api/state')).symbols.every((s) => s.working === 0))), 'no order is left working')
    check(await v.getByRole('button', { name: 'Re-arm' }).isDisabled(), 'the viewer cannot re-arm')
    await a.waitForTimeout(500)
    await tab(a, 'Desk')
    await shot(a, '06-killed')
    a.once('dialog', (d) => d.accept('checked by the test'))
    await a.getByRole('button', { name: 'Re-arm' }).click()
    check(!!(await until(async () => !(await api(a, '/api/state')).engine.killed)), 'alice re-arms with a reason')

    // ---- alerts, news, audit, events
    await tab(a, /Alerts/)
    await seen(a.getByText('Kill switch tripped', { exact: true }), 'the alert list shows the kill')
    await shot(a, '07-alerts')
    await until(async () => (await api(a, '/api/state')).info.events.length > 0, 30000)
    await tab(a, /News/)
    await seen(a.getByText(HOSTILE), 'a headline with markup in it is shown as text')
    check((await a.locator('main img').count()) === 0, 'and never becomes an element')
    await shot(a, '08-news')
    await tab(a, 'Audit')
    await seen(a.getByText('Hash chain intact'), 'the audit log verifies')
    check((await a.locator('td', { hasText: /^vic$/ }).count()) > 0, 'and names who tripped the switch')
    await tab(a, 'Events')

    // ---- report
    await tab(a, 'Report')
    await seen(a.getByRole('heading', { name: 'By symbol' }), 'the daily report opens')
    const [dl] = await Promise.all([a.waitForEvent('download'), a.getByRole('link', { name: 'Download Markdown' }).click()])
    check(fs.readFileSync(await dl.path(), 'utf8').includes('ZSBNK'), 'and downloads as Markdown')
    await shot(a, '09-report')

    // ---- explorer
    await tab(a, 'Backtests')
    for (const r of ['size200', 'size100', 'sweep']) await a.getByRole('checkbox', { name: new RegExp(`demo/${r}`) }).check()
    await seen(a.getByRole('heading', { name: 'Net PnL by symbol' }), 'three backtest runs compare side by side')
    await a.getByRole('button', { name: 'ZSBNK', exact: true }).click()
    const svg = a.locator('svg[role=img]')
    await seen(svg.nth(2), 'PnL, price and position charts are drawn')
    check(!!(await until(async () => (await svg.first().locator('path[stroke-width="2"]').evaluateAll((l) => l.filter((x) => x.getAttribute('d').length > 50).length)) === 3)), 'with one curve per run')
    const want = JSON.parse(fs.readFileSync(at('results', 'demo', 'size200', 'ZSBNK_summary.json')))
    const row = await a.locator('table.pick tr', { hasText: 'ZSBNK' }).innerText()
    const shown = want.net_pnl_usd.toLocaleString('en-US', { minimumFractionDigits: 2, maximumFractionDigits: 2 }).replace('-', '−$')
    check(row.includes(shown), `the table shows the backtester's own number (${shown})`)
    check((await a.locator('summary', { hasText: 'Fills as a table' }).innerText()).includes(want.fills.toLocaleString('en-US')), `and every one of its ${want.fills} fills`)
    await a.getByLabel('Latency for demo/sweep').selectOption('500')
    await seen(a.getByText('demo/sweep @ 500 µs'), 'a latency sweep can be switched to another latency')
    await svg.first().hover({ position: { x: 500, y: 100 } })
    await seen(a.locator('.tip'), 'hovering shows the values')
    await shot(a, '10-backtests')

    // ---- session replay
    await tab(a, 'Session replay')
    await seen(a.getByTestId('replay-state'), 'the recorded session opens')
    const clock = () => a.getByTestId('replay-clock').innerText()
    check((await clock()) >= '09:29', 'at a moment with a market, not at midnight')
    const c0 = await clock()
    await a.getByRole('button', { name: /Play/ }).click()
    check(!!(await until(async () => (await clock()) > c0, 5000)), 'play moves the clock on')
    await a.getByRole('button', { name: /Pause/ }).click()
    const c1 = await clock()
    await a.waitForTimeout(300)
    check((await clock()) === c1, 'pause holds it')
    await a.getByRole('button', { name: /Rewind/ }).click()
    check(!!(await until(async () => (await clock()) < c1, 5000)), 'rewind takes it back')
    await a.getByRole('button', { name: 'fill ⏭' }).click()
    await a.getByRole('button', { name: 'fill ⏭' }).click()
    await seen(a.locator('td', { hasText: /(bought|sold) \d+ @/ }), 'the log shows the fill at that moment')
    const range = a.getByLabel('Moment')
    await range.focus()
    await range.press('End')
    await a.waitForTimeout(300)
    const tiles = a.getByTestId('replay-state')
    const recorded = await a.evaluate(async (ts) => {
      const s = (await (await fetch('/api/sessions')).json()).sessions[0]
      return (await (await fetch(`/api/sessions/${s.id}/timeline?symbol=${[...s.symbols].sort()[0]}&from=${ts}&to=${ts + 1}`)).json()).snapshots.pop()
    }, Number(await tiles.getAttribute('data-ts')))
    const text = await tiles.innerText()
    check(!!recorded && text.includes(recorded.bid.toFixed(2)) && text.includes(recorded.ask.toFixed(2)), 'the end of the tape shows the book as recorded')
    await seen(a.getByText('(inferred)'), 'quote decisions are labelled as inferred')
    await shot(a, '11-replay')

    // ---- narrow screen
    const n = await page(browser, 'bob, phone', { viewport: { width: 390, height: 844 } })
    await shot(n, '12-login-narrow')
    await signIn(n, 'bob')
    await n.locator('table.desk tbody tr').first().waitFor()
    for (const [t, name] of [['Desk', 'desk'], ['Backtests', 'backtests'], ['Session replay', 'replay'], ['Report', 'report']]) {
      await tab(n, t)
      if (name === 'backtests') { await n.getByRole('checkbox', { name: /size200/ }).check(); await n.locator('svg[role=img]').nth(1).waitFor() }
      if (name === 'replay') await n.getByTestId('replay-state').waitFor()
      if (name === 'report') await n.getByRole('heading', { name: 'By symbol' }).waitFor()
      const over = await n.evaluate(() => document.documentElement.scrollWidth - document.documentElement.clientWidth)
      check(over <= 0, `${name} fits a phone's width`)
      const kill = await n.getByRole('button', { name: 'KILL' }).boundingBox()
      check(kill && kill.x >= 0 && kill.x + kill.width <= 390, `and KILL is on screen there`)
      await shot(n, `13-${name}-narrow`)
    }

    // ---- sessions end
    await b.getByRole('button', { name: 'Sign out' }).click()
    await seen(b.getByLabel('Password'), 'signing out returns to the form')
    run('java', ['-cp', opt.jar, 'com.quantapp.warm.auth.UserAdmin', 'remove', 'vic', '--users', at('users.json')])
    await seen(v.getByText('You were signed out'), 'a removed account is signed out at once')
    check(problems.length === 0, `no page error, console error, CSP violation or outside request${problems.length ? ':\n        ' + problems.join('\n        ') : ''}`)
  } finally {
    await browser.close()
  }
}

const cleanup = () => { for (const p of procs) p.kill('SIGTERM') }
process.on('SIGINT', () => { cleanup(); process.exit(130) })
main().catch((e) => { failed++; console.log(`  FAIL  ${e.stack || e}`) }).finally(async () => {
  cleanup()
  await sleep(500)
  if (failed === 0) fs.rmSync(tmp, { recursive: true, force: true, maxRetries: 5, retryDelay: 300 })
  else console.log(`logs kept in ${tmp}`)
  console.log(`console_e2e: ${passed} checks passed, ${failed} failed`)
  process.exit(failed ? 1 : 0)
})
