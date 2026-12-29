package com.quantapp.warm.session;

import com.quantapp.warm.model.Model.Snapshot;
import com.quantapp.warm.json.Json;

import java.io.BufferedReader;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.*;
import java.util.*;
import java.util.stream.Stream;

/** Reads recorded sessions for the replay view. Read-only; every reply is bounded. */
public final class SessionStore {
    public static final int MAX_ROWS = 5000, MAX_SESSIONS = 200;
    private static final long MAX_SMALL_FILE = 4 << 20;
    private static final int COLS = SessionRecorder.HEADER.split(",").length;

    private final Path root;

    public SessionStore(Path root) { this.root = root; }

    static Object smallJson(Path f) throws IOException {
        if (Files.size(f) > MAX_SMALL_FILE) throw new IllegalArgumentException("file too large");
        return Json.parseObject(Files.readString(f, StandardCharsets.UTF_8));
    }

    public Map<String, Object> list() throws IOException {
        List<Object> out = new ArrayList<>();
        boolean more = false;
        if (Files.isDirectory(root)) {
            List<String> ids;
            try (Stream<Path> s = Files.list(root)) {
                ids = s.map(p -> p.getFileName().toString()).filter(SafePath::segment).sorted(Comparator.reverseOrder()).toList();
            }
            for (String id : ids) {
                if (out.size() >= MAX_SESSIONS) { more = true; break; }
                try { out.add(get(id)); } catch (IOException | IllegalArgumentException e) { /* not a session, or half written */ }
            }
        }
        Map<String, Object> m = new LinkedHashMap<>();
        m.put("sessions", out);
        m.put("truncated", more);
        return m;
    }

    @SuppressWarnings("unchecked")
    public Map<String, Object> get(String id) throws IOException {
        Path d = SafePath.resolve(root, id, false);
        Map<String, Object> m = (Map<String, Object>) smallJson(SafePath.resolve(root, id + "/meta.json", true));
        m.put("id", id);
        m.put("hasReport", Files.isRegularFile(d.resolve("report.json")));
        return m;
    }

    public String report(String id, boolean markdown) throws IOException {
        Path f = SafePath.resolve(root, id + (markdown ? "/report.md" : "/report.json"), true);
        if (Files.size(f) > MAX_SMALL_FILE) throw new IllegalArgumentException("file too large");
        return Files.readString(f, StandardCharsets.UTF_8);
    }

    private record Row(long tsMs, String[] c) {
        double d(int i) { return Double.parseDouble(c[i]); }
        long l(int i) { return Long.parseLong(c[i]); }
        boolean has(int flag) { return (l(13) & flag) != 0; }
        Map<String, Object> json() {
            Map<String, Object> m = new LinkedHashMap<>();
            m.put("tsMs", tsMs); m.put("wallMs", l(1));
            m.put("bid", d(2)); m.put("bidQty", l(3)); m.put("ask", d(4)); m.put("askQty", l(5));
            m.put("ourBid", d(6)); m.put("ourBidQty", l(7)); m.put("ourAsk", d(8)); m.put("ourAskQty", l(9));
            m.put("fair", d(10)); m.put("position", l(11)); m.put("pnl", d(12)); m.put("fills", l(14)); m.put("riskRejects", l(15));
            m.put("quoting", has(Snapshot.QUOTING)); m.put("killed", has(Snapshot.KILLED)); m.put("feedOk", has(Snapshot.FEED_OK));
            m.put("overlay", has(Snapshot.EVENT_PAUSE) ? 2 : has(Snapshot.CAUTION) ? 1 : 0);
            m.put("operatorOn", has(Snapshot.OPERATOR_ON)); m.put("inSession", has(Snapshot.IN_SESSION));
            return m;
        }
    }

    private static Row parse(String line) {
        String[] c = line.split(",", -1);
        if (c.length != COLS || c[0].isEmpty() || !Character.isDigit(c[0].charAt(0))) return null;  // header or a half-written last line
        try { Row r = new Row(Long.parseLong(c[0]), c); r.json(); return r; } catch (NumberFormatException e) { return null; }
    }

    /**
     * What happened to one symbol in [from, to) (milliseconds after midnight, exchange time): the state just before
     * the window, then snapshots, quote decisions and log entries. When more than {@code limit} of either exist, the
     * window is cut and nextFrom says where to continue.
     */
    public Map<String, Object> timeline(String id, String symbol, long from, long to, int limit) throws IOException {
        if (!SafePath.segment(symbol)) throw new IllegalArgumentException("bad name");
        if (from < 0 || to <= from) throw new IllegalArgumentException("need 0 <= from < to");
        limit = Math.max(1, Math.min(MAX_ROWS, limit));
        Path snap = SafePath.resolve(root, id + "/snap/" + symbol + ".csv", true), log = SafePath.resolve(root, id + "/log.jsonl", true);
        Row before = null;
        List<Row> rows = new ArrayList<>();
        List<Map<String, Object>> entries = new ArrayList<>();
        long cut = to;
        try (BufferedReader r = Files.newBufferedReader(snap, StandardCharsets.UTF_8)) {
            for (String line; (line = r.readLine()) != null; ) {
                Row x = parse(line);
                if (x == null) continue;
                if (x.tsMs() < from) { before = x; continue; }
                if (x.tsMs() >= to) break;
                if (rows.size() == limit) { cut = Math.max(from + 1, x.tsMs()); break; }
                rows.add(x);
            }
        }
        try (BufferedReader r = Files.newBufferedReader(log, StandardCharsets.UTF_8)) {
            for (String line; (line = r.readLine()) != null; ) {
                Map<String, Object> m;
                try { m = Json.parseObject(line); } catch (IllegalArgumentException e) { continue; }
                long ts = m.get("tsMs") instanceof Number n ? n.longValue() : -1;
                if (ts < from || ts >= cut || !(symbol.equals(m.get("symbol")) || "*".equals(m.get("symbol")))) continue;
                if (entries.size() == limit) { cut = Math.max(from + 1, ts); break; }
                entries.add(m);
            }
        }
        final long end = cut;
        rows.removeIf(x -> x.tsMs() >= end);
        entries.removeIf(m -> ((Number) m.get("tsMs")).longValue() >= end);
        List<Object> decisions = new ArrayList<>();
        Row prev = before;
        for (Row x : rows) {
            decide(decisions, prev, x, true);
            decide(decisions, prev, x, false);
            prev = x;
        }
        Map<String, Object> out = new LinkedHashMap<>();
        out.put("id", id);
        out.put("symbol", symbol);
        out.put("fromMs", from);
        out.put("toMs", end);
        out.put("nextFromMs", end < to ? end : null);
        out.put("before", before == null ? null : before.json());
        out.put("snapshots", rows.stream().map(Row::json).toList());
        out.put("decisions", decisions);
        out.put("log", entries);
        return out;
    }

    /**
     * Names what changed on one side between two snapshots and why. The engine does not report its reasons, so this
     * is inferred from its flags and counters, and says so when nothing recorded explains the change.
     */
    private static void decide(List<Object> out, Row a, Row b, boolean buy) {
        int px = buy ? 6 : 8, q = px + 1;
        double p0 = a == null ? 0 : a.d(px), p1 = b.d(px);
        long q0 = a == null ? 0 : a.l(q), q1 = b.l(q);
        if (p0 == p1 && q0 == q1) return;
        boolean filled = a != null && b.l(14) > a.l(14) && (buy ? b.l(11) > a.l(11) : b.l(11) < a.l(11));
        String action, reason;
        if (q0 == 0) action = "placed";
        else if (q1 == 0) action = "pulled";
        else action = p0 != p1 ? "moved" : "resized";
        if (b.has(Snapshot.KILLED)) reason = "kill switch";
        else if (!b.has(Snapshot.FEED_OK)) reason = "feed gap";
        else if (b.has(Snapshot.SESSION_OVER)) reason = "session over";
        else if (!b.has(Snapshot.OPERATOR_ON)) reason = "switched off by an operator";
        else if (!b.has(Snapshot.IN_SESSION)) reason = "outside quoting hours";
        else if (b.has(Snapshot.EVENT_PAUSE)) reason = "event pause";
        else if (a == null) reason = "first recorded state";
        else if (filled) reason = "our order was filled";
        else if (q1 == 0 && b.l(16) > 0 && (buy ? b.l(11) >= b.l(16) : -b.l(11) >= b.l(16))) reason = "position limit";
        else if (a != null && b.l(15) > a.l(15) && q1 == 0) reason = "blocked by pre-trade risk";
        else if (b.has(Snapshot.CAUTION) && (a == null || !a.has(Snapshot.CAUTION))) reason = "event caution";
        else if (a != null && (a.d(2) != b.d(2) || a.d(4) != b.d(4))) reason = "the market moved";
        else if (a != null && a.l(11) != b.l(11)) reason = "inventory changed";
        else reason = "not explained by the recorded state";
        Map<String, Object> m = new LinkedHashMap<>();
        m.put("tsMs", b.tsMs());
        m.put("side", buy ? "buy" : "sell");
        m.put("action", action);
        m.put("fromPrice", q0 == 0 ? null : p0);
        m.put("fromQty", q0);
        m.put("toPrice", q1 == 0 ? null : p1);
        m.put("toQty", q1);
        m.put("reason", reason);
        m.put("inferred", true);
        out.add(m);
    }
}
