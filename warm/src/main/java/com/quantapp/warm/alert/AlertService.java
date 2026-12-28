package com.quantapp.warm.alert;

import java.util.*;
import java.util.concurrent.*;
import java.util.function.LongSupplier;

/**
 * Takes alerts from the event loop and delivers them on its own thread. raise() never blocks and never throws:
 * a full queue drops the alert and counts it. A condition that keeps firing is sent once per dedupe window, with
 * the number held back; at most {@code perMinute} alerts go out a minute, with critical ones on their own allowance.
 */
public final class AlertService implements AutoCloseable {
    private static final int QUEUE = 100, HISTORY = 200, ATTEMPTS = 3;

    private static final class Seen { long lastSent; int held; }

    private final List<AlertSink> sinks;
    private final long dedupeMs, retryMs;
    private final int perMinute;
    private final LongSupplier clock;
    private final BlockingQueue<Alert> queue = new ArrayBlockingQueue<>(QUEUE);
    private final Map<String, Seen> seen = new HashMap<>();
    private final Map<String, ArrayDeque<Long>> sentAt = new HashMap<>();
    private final ArrayDeque<Alert> history = new ArrayDeque<>();
    private long raised, suppressed, dropped;
    private volatile long delivered, failed;
    private volatile String lastError = "";
    private final Thread worker;
    private volatile boolean closing;

    public AlertService(List<AlertSink> sinks, long dedupeMs, int perMinute, long retryMs, LongSupplier clockMs) {
        this.sinks = List.copyOf(sinks);
        this.dedupeMs = dedupeMs;
        this.perMinute = perMinute;
        this.retryMs = retryMs;
        this.clock = clockMs;
        worker = Thread.ofPlatform().daemon().name("alerts").unstarted(this::deliver);
        if (!this.sinks.isEmpty()) worker.start();
    }

    public static AlertService off() { return new AlertService(List.of(), 300_000, 10, 0, System::currentTimeMillis); }

    public boolean enabled() { return !sinks.isEmpty(); }

    /** Records the alert and queues it for delivery unless it repeats one or exceeds the rate. */
    public synchronized void raise(String severity, String kind, String key, String title, String text) {
        long now = clock.getAsLong();
        Seen s = seen.computeIfAbsent(key, k -> new Seen());
        if (s.lastSent != 0 && now - s.lastSent < dedupeMs) { s.held++; suppressed++; return; }
        ArrayDeque<Long> window = sentAt.computeIfAbsent(severity, k -> new ArrayDeque<>());
        while (!window.isEmpty() && window.peekFirst() <= now - 60_000) window.pollFirst();
        if (window.size() >= perMinute) { s.held++; suppressed++; return; }
        window.addLast(now);
        Alert a = new Alert(now, severity, kind, key, title, s.held == 0 ? text : text + " (" + s.held + " similar held back)");
        s.lastSent = now;
        s.held = 0;
        raised++;
        history.addFirst(a);
        while (history.size() > HISTORY) history.pollLast();
        if (!sinks.isEmpty() && !queue.offer(a)) dropped++;
    }

    /** The condition is over: the next time it happens is news again. */
    public synchronized void clear(String key) { seen.remove(key); }

    private void deliver() {
        while (true) {
            try {
                Alert a = closing ? queue.poll() : queue.poll(200, TimeUnit.MILLISECONDS);
                if (a == null) { if (closing) return; continue; }
                for (AlertSink s : sinks) deliver(s, a);
            } catch (InterruptedException e) {
                return;
            }
        }
    }

    private void deliver(AlertSink s, Alert a) throws InterruptedException {
        for (int i = 1; ; i++) {
            try {
                s.send(a);
                delivered++;
                return;
            } catch (java.io.IOException | RuntimeException e) {
                // The message of a connect error can carry the URL, so only the type is kept.
                lastError = s.describe() + ": " + (String.valueOf(e.getMessage()).startsWith("HTTP ") ? e.getMessage() : e.getClass().getSimpleName());
                if (i >= ATTEMPTS || closing) { failed++; return; }
                Thread.sleep(retryMs * i);
            }
        }
    }

    public synchronized List<Alert> history() { return new ArrayList<>(history); }

    public synchronized Map<String, Object> status() {
        Map<String, Object> m = new LinkedHashMap<>();
        m.put("enabled", enabled());
        m.put("sinks", sinks.stream().map(AlertSink::describe).toList());
        m.put("raised", raised);
        m.put("suppressed", suppressed);
        m.put("delivered", delivered);
        m.put("failed", failed);
        m.put("dropped", dropped);
        m.put("lastError", lastError);
        m.put("recent", new ArrayList<>(history).subList(0, Math.min(20, history.size())));
        return m;
    }

    /** Gives queued alerts a few seconds to leave, then stops. */
    @Override
    public void close() {
        closing = true;
        try {
            worker.join(3000);
        } catch (InterruptedException e) {
            Thread.currentThread().interrupt();
        }
        worker.interrupt();
    }
}
