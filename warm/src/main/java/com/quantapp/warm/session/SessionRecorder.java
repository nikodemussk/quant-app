package com.quantapp.warm.session;

import com.quantapp.warm.model.Model.Params;
import com.quantapp.warm.model.Model.Snapshot;
import com.quantapp.warm.json.Json;

import java.io.*;
import java.nio.charset.StandardCharsets;
import java.nio.file.*;
import java.time.*;
import java.time.format.DateTimeFormatter;
import java.util.*;

/**
 * Records a session so it can be stepped through later. One directory per run of the warm path:
 *   meta.json            session date, start and end, symbols
 *   snap/SYMBOL.csv      the market, our quotes, position and flags: a row whenever our side changes, else every 5 s
 *   log.jsonl            fills, engine events, alerts and audited commands, in arrival order
 * Used by the event loop only. A write error or the size cap stops the recording, never the session.
 */
public final class SessionRecorder implements Closeable {
    public static final String HEADER = "ts_ms,wall_ms,bid,bid_qty,ask,ask_qty,our_bid,our_bid_qty,our_ask,our_ask_qty,fair,position,pnl,flags,fills,risk_rejects,max_position";
    private static final long QUIET_NS = 5_000_000_000L;

    private final Path dir;
    private final String id;
    private final long maxBytes;
    private final Map<String, Object> meta = new LinkedHashMap<>();
    private final Map<Integer, BufferedWriter> snaps = new HashMap<>();
    private final Map<Integer, Snapshot> last = new HashMap<>();
    private final Set<String> names = new TreeSet<>();
    private final BufferedWriter log;
    private long bytes;
    private String stopped;

    public SessionRecorder(Path root, LocalDate sessionDate, long maxBytes) throws IOException {
        this.maxBytes = maxBytes;
        String base = sessionDate + "_" + DateTimeFormatter.ofPattern("yyyyMMdd-HHmmss").withZone(ZoneOffset.UTC).format(Instant.now());
        Files.createDirectories(root);
        String name = base;
        for (int i = 2; ; i++) {  // two starts in one second must not share a directory
            try { Files.createDirectory(root.resolve(name)); break; } catch (FileAlreadyExistsException e) { name = base + "-" + i; }
        }
        id = name;
        dir = root.resolve(id);
        Files.createDirectories(dir.resolve("snap"));
        log = Files.newBufferedWriter(dir.resolve("log.jsonl"), StandardCharsets.UTF_8);
        meta.put("id", id);
        meta.put("sessionDate", sessionDate.toString());
        meta.put("startedUtc", Instant.now().toString());
        meta.put("endedUtc", null);
        writeMeta();
    }

    public String id() { return id; }
    public Path dir() { return dir; }
    public String stopped() { return stopped; }

    private void writeMeta() throws IOException {
        meta.put("symbols", new ArrayList<>(names));
        meta.put("stopped", stopped);
        Path tmp = dir.resolve("meta.json.tmp");
        Files.writeString(tmp, Json.write(meta), StandardCharsets.UTF_8);
        Files.move(tmp, dir.resolve("meta.json"), StandardCopyOption.REPLACE_EXISTING);
    }

    private void fail(Exception e) { stopped = "write error: " + e.getMessage(); }

    private void put(BufferedWriter w, String line) throws IOException {
        w.write(line);
        w.write('\n');
        bytes += line.length() + 1;
        if (bytes > maxBytes) stopped = "size cap reached (" + maxBytes / (1 << 20) + " MB)";
    }

    private static boolean same(Snapshot a, Snapshot b) {
        return a.flags() == b.flags() && a.ourBidPx() == b.ourBidPx() && a.ourBidQty() == b.ourBidQty() && a.ourAskPx() == b.ourAskPx()
                && a.ourAskQty() == b.ourAskQty() && a.position() == b.position() && a.riskRejects() == b.riskRejects();
    }

    private static String px(double units) { return String.format(Locale.ROOT, "%.4f", units / 10_000.0); }

    public void snapshot(String symbol, Snapshot s, Params p) {
        if (stopped != null) return;
        Snapshot prev = last.get(s.symId());
        if (prev != null && same(prev, s) && s.ts() - prev.ts() < QUIET_NS) return;
        last.put(s.symId(), s);
        try {
            BufferedWriter w = snaps.get(s.symId());
            if (w == null) {
                String name = SafePath.segment(symbol) ? symbol : "sym" + s.symId();
                w = Files.newBufferedWriter(dir.resolve("snap").resolve(name + ".csv"), StandardCharsets.UTF_8);
                snaps.put(s.symId(), w);
                put(w, HEADER);
                names.add(name);
                writeMeta();
            }
            put(w, s.ts() / 1_000_000 + "," + s.wallNs() / 1_000_000 + "," + px(s.bidPx()) + "," + s.bidQty() + "," + px(s.askPx()) + "," + s.askQty()
                    + "," + px(s.ourBidPx()) + "," + s.ourBidQty() + "," + px(s.ourAskPx()) + "," + s.ourAskQty() + "," + px(s.fairPx()) + ","
                    + s.position() + "," + String.format(Locale.ROOT, "%.2f", s.netPnlUsd()) + "," + s.flags() + "," + s.fills() + ","
                    + s.riskRejects() + "," + (p == null ? 0 : p.maxPosition()));
        } catch (IOException e) {
            fail(e);
        }
    }

    /** type is fill, event, audit or alert; symbol "*" concerns every symbol. */
    public void log(long tsNs, String type, String symbol, Map<String, ?> fields) {
        if (stopped != null) return;
        Map<String, Object> m = new LinkedHashMap<>();
        m.put("tsMs", tsNs / 1_000_000);
        m.put("wallMs", System.currentTimeMillis());
        m.put("type", type);
        m.put("symbol", symbol);
        m.putAll(fields);
        try {
            put(log, Json.write(m));
        } catch (IOException e) {
            fail(e);
        }
    }

    public void flush() {
        try {
            log.flush();
            for (BufferedWriter w : snaps.values()) w.flush();
        } catch (IOException e) {
            fail(e);
        }
    }

    public void report(String json, String markdown) throws IOException {
        Files.writeString(dir.resolve("report.json"), json, StandardCharsets.UTF_8);
        Files.writeString(dir.resolve("report.md"), markdown, StandardCharsets.UTF_8);
    }

    @Override
    public void close() throws IOException {
        flush();
        log.close();
        for (BufferedWriter w : snaps.values()) w.close();
        meta.put("endedUtc", Instant.now().toString());
        writeMeta();
    }
}
