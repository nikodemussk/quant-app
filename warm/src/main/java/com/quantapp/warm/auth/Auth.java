package com.quantapp.warm.auth;

import com.quantapp.warm.control.AuditLog;

import java.nio.charset.StandardCharsets;
import java.security.MessageDigest;
import java.util.*;
import java.util.concurrent.Semaphore;
import java.util.function.LongSupplier;

/**
 * Sign-in and sessions. A session is a random 256-bit token held by the browser in an HttpOnly cookie; the server
 * keeps only its SHA-256, in memory, so a restart signs everyone out. A session ends when it is idle too long, when
 * it reaches its maximum age, on logout, or when the account's password, role or existence changes.
 */
public final class Auth {
    public record Session(String user, Role role, long createdMs, long expiresMs) {}

    public static final class Refused extends Exception {
        private static final long serialVersionUID = 1L;
        public final long retryAfterMs;
        Refused(String m, long retryAfterMs) { super(m); this.retryAfterMs = retryAfterMs; }
    }

    private static final class Live {
        String user, credential;
        Role role;
        long created, lastUsed;
    }

    private static final int MAX_SESSIONS = 1000;

    private final UserStore users;
    private final AuditLog audit;
    private final LongSupplier clock;
    private final long idleMs, maxMs;
    private final LoginLimiter limiter;
    private final Semaphore hashing = new Semaphore(2);  // password hashing is slow on purpose; never let it take the box
    private final Map<String, Live> sessions = new LinkedHashMap<>();

    public Auth(UserStore users, AuditLog audit, long idleMs, long maxMs, LongSupplier clockMs) {
        this.users = users;
        this.audit = audit;
        this.idleMs = idleMs;
        this.maxMs = maxMs;
        this.clock = clockMs;
        this.limiter = new LoginLimiter(clockMs);
    }

    public boolean noUsers() { return users.list().isEmpty(); }
    public UserStore users() { return users; }
    public long maxMs() { return maxMs; }

    /** Returns the new session's token. */
    public String login(String name, char[] password) throws Refused, InterruptedException {
        boolean plausible = name != null && name.matches("[A-Za-z0-9._-]{1,32}") && password.length <= UserStore.MAX_PASSWORD;
        String who = plausible ? name : "-";
        long wait = limiter.begin(who);
        if (wait > 0) throw new Refused("too many failed sign-ins, try again later", wait);
        UserStore.User u;
        hashing.acquire();
        try {
            u = plausible ? users.verify(name, password) : null;
        } finally {
            hashing.release();
        }
        if (u == null) {
            boolean locked = limiter.locked(who);
            audit.record("system", "login-failed", "as '" + who + "'", locked ? "REFUSED: locked for a while" : "REFUSED");
            throw new Refused("wrong user name or password", 0);
        }
        limiter.success(who);
        String token = Base64.getUrlEncoder().withoutPadding().encodeToString(UserStore.random(32));
        Live s = new Live();
        s.user = u.name();
        s.role = u.role();
        s.credential = u.hash();
        s.created = s.lastUsed = clock.getAsLong();
        synchronized (sessions) {
            sessions.values().removeIf(x -> expired(x, s.created));
            if (sessions.size() >= MAX_SESSIONS) sessions.remove(sessions.keySet().iterator().next());
            sessions.put(digest(token), s);
        }
        audit.record(s.user, "login", "role " + s.role.name().toLowerCase(Locale.ROOT), "ok");
        return token;
    }

    private boolean expired(Live s, long now) { return now - s.lastUsed >= idleMs || now - s.created >= maxMs; }

    /** The live session for a token, or null. {@code touch} says whether this use keeps an idle session alive. */
    public Session check(String token, boolean touch) {
        if (token == null || token.length() > 128) return null;
        String key = digest(token);
        long now = clock.getAsLong();
        synchronized (sessions) {
            Live s = sessions.get(key);
            if (s == null) return null;
            UserStore.User u = users.get(s.user);
            if (expired(s, now) || u == null || !u.hash().equals(s.credential) || u.role() != s.role) {
                sessions.remove(key);
                return null;
            }
            if (touch) s.lastUsed = now;
            return new Session(s.user, s.role, s.created, Math.min(s.created + maxMs, s.lastUsed + idleMs));
        }
    }

    public void logout(String token) {
        if (token == null) return;
        Live s;
        synchronized (sessions) { s = sessions.remove(digest(token)); }
        if (s != null) audit.record(s.user, "logout", "", "ok");
    }

    private static String digest(String token) {
        try {
            return HexFormat.of().formatHex(MessageDigest.getInstance("SHA-256").digest(token.getBytes(StandardCharsets.UTF_8)));
        } catch (java.security.NoSuchAlgorithmException e) {
            throw new IllegalStateException(e);
        }
    }
}
