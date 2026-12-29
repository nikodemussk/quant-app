package com.quantapp.warm.ingest;

import com.quantapp.warm.json.Json;

import java.io.BufferedWriter;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.StandardOpenOption;
import java.time.LocalDate;
import java.time.ZoneOffset;
import java.util.*;
import java.util.concurrent.ConcurrentHashMap;
import java.util.concurrent.ConcurrentLinkedQueue;

/**
 * Runs the sources and keeps what they find. Each source polls on its own virtual thread and hands its events to
 * a queue; the warm path's event loop drains the queue (drain), which drops duplicates, appends every new event
 * to data/events/YYYY-MM-DD.jsonl, and keeps the recent ones for the console. A failing source is reported and
 * retried with a growing delay; it never stops the others or the desk.
 */
public final class IngestService implements AutoCloseable {
    public static final class Status {
        public volatile long lastOkMs, lastTryMs, polls, events, errors;
        public volatile String lastError = "";
    }

    private final List<Source> sources;
    private final Path dir;
    private final ConcurrentLinkedQueue<InfoEvent> queue = new ConcurrentLinkedQueue<>();
    private final Map<String, Status> status = new ConcurrentHashMap<>();
    private final LinkedHashSet<String> seen = new LinkedHashSet<>();
    private final ArrayDeque<InfoEvent> recent = new ArrayDeque<>();
    private final List<Thread> threads = new ArrayList<>();
    private volatile boolean running;
    private BufferedWriter out;
    private LocalDate outDay;

    public IngestService(List<Source> sources, Path dir) {
        this.sources = sources;
        this.dir = dir;
        for (Source s : sources) status.put(s.name(), new Status());
    }

    public void start() {
        running = true;
        for (Source s : sources) {
            Thread t = Thread.ofVirtual().name("ingest-" + s.name()).start(() -> {
                int backoff = 1;
                while (running) {
                    boolean ok = pollOnce(s, System.currentTimeMillis());
                    backoff = ok ? 1 : Math.min(backoff * 2, 64);
                    try {
                        Thread.sleep(1000L * s.intervalSeconds() * backoff);
                    } catch (InterruptedException e) {
                        return;
                    }
                }
            });
            threads.add(t);
        }
    }

    /** One poll of one source; errors are recorded, not thrown. */
    public boolean pollOnce(Source s, long nowMs) {
        Status st = status.get(s.name());
        st.lastTryMs = nowMs;
        st.polls++;
        try {
            List<InfoEvent> ev = s.poll(nowMs);
            queue.addAll(ev);
            st.lastOkMs = nowMs;
            st.lastError = "";
            return true;
        } catch (Exception e) {
            st.errors++;
            st.lastError = e.getClass().getSimpleName() + ": " + e.getMessage();
            return false;
        }
    }

    /** New events since the last call, oldest first. Called by the event loop only. */
    public List<InfoEvent> drain() {
        List<InfoEvent> fresh = new ArrayList<>();
        for (InfoEvent e; (e = queue.poll()) != null; ) {
            if (!seen.add(e.id())) continue;
            if (seen.size() > 50_000) seen.remove(seen.iterator().next());
            fresh.add(e);
            status.get(e.source()).events++;
            recent.addFirst(e);
            while (recent.size() > 200) recent.pollLast();
            persist(e);
        }
        return fresh;
    }

    private void persist(InfoEvent e) {
        if (dir == null) return;
        try {
            LocalDate d = LocalDate.now(ZoneOffset.UTC);
            if (out == null || !d.equals(outDay)) {
                if (out != null) out.close();
                Files.createDirectories(dir);
                out = Files.newBufferedWriter(dir.resolve(d + ".jsonl"), StandardCharsets.UTF_8, StandardOpenOption.CREATE, StandardOpenOption.APPEND);
                outDay = d;
            }
            out.write(Json.write(e.archivable()));
            out.newLine();
            out.flush();
        } catch (IOException ex) {
            // the event still reaches the desk; only the archive missed it
        }
    }

    public Collection<InfoEvent> recent() { return recent; }
    public Map<String, Status> status() { return status; }
    public List<Source> sources() { return sources; }

    @Override
    public void close() throws IOException {
        running = false;
        for (Thread t : threads) t.interrupt();
        if (out != null) out.close();
    }
}
