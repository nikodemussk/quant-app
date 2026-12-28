import { FormEvent, useEffect, useState } from 'react'
import { ApiError, Session, User, post } from './api'

export function Login({ setupRequired, notice, onSignedIn }: { setupRequired: boolean; notice: string; onSignedIn: (s: User) => void }) {
  const [user, setUser] = useState('')
  const [password, setPassword] = useState('')
  const [error, setError] = useState('')
  const [wait, setWait] = useState(0)
  const [busy, setBusy] = useState(false)
  useEffect(() => {
    if (wait <= 0) return
    const t = window.setTimeout(() => setWait(wait - 1), 1000)
    return () => window.clearTimeout(t)
  }, [wait])

  const submit = async (ev: FormEvent) => {
    ev.preventDefault()
    setBusy(true)
    setError('')
    try {
      const s = await post<Session>('/api/login', { user: user.trim(), password })
      setPassword('')
      if (s.authenticated) onSignedIn(s)
    } catch (e) {
      setPassword('')
      setError((e as Error).message)
      if (e instanceof ApiError && e.retryAfterS > 0) setWait(e.retryAfterS)
    } finally {
      setBusy(false)
    }
  }

  return (
    <div className="login">
      <form onSubmit={submit}>
        <h1>Quant App</h1>
        <p className="muted">Market maker console</p>
        {setupRequired ? (
          <div className="setup">
            <p><strong>No accounts exist yet.</strong> Create them on the machine that runs the desk, from the app's folder:</p>
            <pre>java -cp warm/out/quant-warm.jar com.quantapp.warm.auth.UserAdmin add alice --role trader</pre>
            <pre>java -cp warm/out/quant-warm.jar com.quantapp.warm.auth.UserAdmin add bob --role approver</pre>
            <p className="muted small">Each command asks for a password. Create two people: raising a limit needs a second one. If the desk was
              started with <code>--users FILE</code>, add the same option. With the prebuilt package the jar is <code>bin/warm/quant-warm.jar</code>.
              This page notices new accounts by itself.</p>
          </div>
        ) : (
          <>
            {notice && <p className="warn">{notice}</p>}
            <label>User name<input name="user" autoComplete="username" autoCapitalize="none" spellCheck={false} autoFocus required maxLength={32}
              value={user} onChange={(e) => setUser(e.target.value)} /></label>
            <label>Password<input name="password" type="password" autoComplete="current-password" required maxLength={256}
              value={password} onChange={(e) => setPassword(e.target.value)} /></label>
            {error && <p role="alert" className="bad">{error}{wait > 0 ? ` (${wait} s)` : ''}</p>}
            <button className="primary" disabled={busy || wait > 0}>{busy ? 'Signing in…' : 'Sign in'}</button>
          </>
        )}
      </form>
    </div>
  )
}
