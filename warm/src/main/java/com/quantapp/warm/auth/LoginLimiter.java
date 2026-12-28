package com.quantapp.warm.auth;

import java.util.*;
import java.util.function.LongSupplier;

/**
 * Slows password guessing. After 5 failures a name is locked for 30 s, doubling with each further failure up to
 * 15 minutes; independently, at most 60 failures a minute are accepted across all names (password spraying).
 * An attempt is counted before the password is checked, so parallel guesses cannot slip past the count.
 * Sessions that already exist are untouched: a lock never takes the kill switch from someone signed in.
 */
public final class LoginLimiter {
    static final int FREE = 5, GLOBAL_PER_MINUTE = 60;
    static final long BASE_MS = 30_000, MAX_MS = 900_000;

    private static final class Entry { int failures; long lockedUntil; }

    private final LongSupplier clock;
    private final Map<String, Entry> byName = new LinkedHashMap<>(64, 0.75f, true) {
        private static final long serialVersionUID = 1L;
        @Override protected boolean removeEldestEntry(Map.Entry<String, Entry> e) { return size() > 10_000; }
    };
    private final ArrayDeque<Long> recent = new ArrayDeque<>();

    public LoginLimiter(LongSupplier clockMs) { this.clock = clockMs; }

    /** 0 if the attempt may go ahead (it is counted as a failure until success() is called), else ms to wait. */
    public synchronized long begin(String name) {
        long now = clock.getAsLong();
        while (!recent.isEmpty() && recent.peekFirst() <= now - 60_000) recent.pollFirst();
        Entry e = byName.computeIfAbsent(name, k -> new Entry());
        if (e.lockedUntil > now) return e.lockedUntil - now;
        if (recent.size() >= GLOBAL_PER_MINUTE) return recent.peekFirst() + 60_000 - now;
        recent.addLast(now);
        e.failures++;
        if (e.failures >= FREE) e.lockedUntil = now + Math.min(MAX_MS, BASE_MS << Math.min(10, e.failures - FREE));
        return 0;
    }

    public synchronized void success(String name) {
        byName.remove(name);
        recent.pollLast();
    }

    public synchronized boolean locked(String name) {
        Entry e = byName.get(name);
        return e != null && e.lockedUntil > clock.getAsLong();
    }
}
