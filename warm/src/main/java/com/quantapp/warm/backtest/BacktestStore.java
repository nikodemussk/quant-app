package com.quantapp.warm.backtest;

import com.quantapp.warm.session.SafePath;
import com.quantapp.warm.json.Json;

import java.io.BufferedReader;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.*;
import java.util.*;
import java.util.stream.Stream;

/**
 * Reads what apps/backtest writes: NAME_summary.json, NAME_fills.csv and NAME_pnl.csv, where NAME is a symbol,
 * with _lat50us after it for latency sweeps. A run is a directory below the results root holding such files.
 */
public final class BacktestStore {
    public static final int MAX_RUNS = 500, MAX_NAMES = 1000, MAX_ROWS = 5000, MAX_POINTS = 5000;
    private static final int MAX_DEPTH = 5, MAX_VISITED = 50_000;
    private static final long MAX_SUMMARY = 256 << 10, MAX_CSV = 512L << 20;
    private static final String SUMMARY = "_summary.json";

    private final Path root;

    public BacktestStore(Path root) { this.root = root; }

    public Map<String, Object> runs() throws IOException {
        Map<Path, long[]> found = new HashMap<>();  // directory -> {files, newest change}
        boolean more = false;
        if (Files.isDirectory(root)) {
            int visited = 0;
            try (Stream<Path> s = Files.walk(root, MAX_DEPTH)) {
                for (Iterator<Path> it = s.iterator(); it.hasNext(); ) {
                    Path p = it.next();
                    if (++visited > MAX_VISITED) { more = true; break; }
                    if (!p.getFileName().toString().endsWith(SUMMARY) || !Files.isRegularFile(p, LinkOption.NOFOLLOW_LINKS)) continue;
                    long[] v = found.computeIfAbsent(p.getParent(), k -> new long[2]);
                    v[0]++;
                    v[1] = Math.max(v[1], Files.getLastModifiedTime(p).toMillis());
                }
            } catch (java.io.UncheckedIOException e) {
                throw e.getCause();
            }
        }
        List<Map<String, Object>> out = new ArrayList<>();
        for (var e : found.entrySet()) {
            String rel = root.relativize(e.getKey()).toString().replace('\\', '/');
            if (!rel.isEmpty() && !Arrays.stream(rel.split("/")).allMatch(SafePath::segment)) continue;
            Map<String, Object> m = new LinkedHashMap<>();
            m.put("run", rel.isEmpty() ? "_root" : rel);
            m.put("results", e.getValue()[0]);
            m.put("modifiedMs", e.getValue()[1]);
            out.add(m);
        }
        out.sort(Comparator.comparingLong((Map<String, Object> m) -> (Long) m.get("modifiedMs")).reversed());
        if (out.size() > MAX_RUNS) { out = out.subList(0, MAX_RUNS); more = true; }
        Map<String, Object> r = new LinkedHashMap<>();
        r.put("runs", out);
        r.put("truncated", more);
        return r;
    }

    private Path dir(String run) throws IOException {
        if ("_root".equals(run)) {
            if (!Files.isDirectory(root)) throw new SafePath.NotFound("not found: " + run);
            return root;
        }
        return SafePath.resolve(root, run, false);
    }

    private Path csv(String run, String name, String kind) throws IOException {
        if (!SafePath.segment(name)) throw new IllegalArgumentException("bad name");
        Path d = dir(run);
        SafePath.resolve(root, d.equals(root) ? name + kind : run + "/" + name + kind, true);
        Path f = SafePath.resolve(d, name + kind, true);
        if (Files.size(f) > MAX_CSV) throw new IllegalArgumentException("file too large");
        return f;
    }

    /** Every summary of a run, as the backtester wrote it, plus "name" to ask for its fills and PnL with. */
    public Map<String, Object> summaries(String run) throws IOException {
        Path d = dir(run);
        List<Object> out = new ArrayList<>();
        List<String> files;
        try (Stream<Path> s = Files.list(d)) {
            files = s.map(p -> p.getFileName().toString()).filter(n -> n.endsWith(SUMMARY) && SafePath.segment(n)).sorted().toList();
        }
        for (String n : files.subList(0, Math.min(MAX_NAMES, files.size()))) {
            Map<String, Object> m = new LinkedHashMap<>();
            m.put("name", n.substring(0, n.length() - SUMMARY.length()));
            try {
                Path f = SafePath.resolve(d, n, true);
                if (Files.size(f) > MAX_SUMMARY) throw new IllegalArgumentException("file too large");
                m.putAll(Json.parseObject(Files.readString(f, StandardCharsets.UTF_8)));
            } catch (IOException | IllegalArgumentException e) {
                m.put("error", "unreadable summary");
            }
            out.add(m);
        }
        Map<String, Object> r = new LinkedHashMap<>();
        r.put("run", run);
        r.put("results", out);
        r.put("truncated", files.size() > MAX_NAMES);
        return r;
    }

    private static Object cell(String s) {
        try {
            return s.contains(".") ? (Object) Double.parseDouble(s) : (Object) Long.parseLong(s);
        } catch (NumberFormatException e) {
            return s;
        }
    }

    private static List<Object> row(String line) {
        List<Object> l = new ArrayList<>();
        for (String c : line.split(",", -1)) l.add(cell(c));
        return l;
    }

    /** Rows offset..offset+limit of the fills, columns named by the file's own header. */
    public Map<String, Object> fills(String run, String name, long offset, int limit) throws IOException {
        if (offset < 0) throw new IllegalArgumentException("offset must be >= 0");
        limit = Math.max(1, Math.min(MAX_ROWS, limit));
        List<Object> rows = new ArrayList<>();
        long n = 0;
        String head;
        try (BufferedReader r = Files.newBufferedReader(csv(run, name, "_fills.csv"), StandardCharsets.UTF_8)) {
            head = Objects.requireNonNullElse(r.readLine(), "");
            for (String line; (line = r.readLine()) != null; n++)
                if (n >= offset && rows.size() < limit) rows.add(row(line));
        }
        Map<String, Object> m = new LinkedHashMap<>();
        m.put("run", run);
        m.put("name", name);
        m.put("columns", List.of(head.split(",")));
        m.put("total", n);
        m.put("offset", offset);
        m.put("rows", rows);
        return m;
    }

    /** The PnL path, thinned to about {@code points} rows that keep each stretch's lowest and highest PnL. */
    public Map<String, Object> pnl(String run, String name, int points) throws IOException {
        points = Math.max(10, Math.min(MAX_POINTS, points));
        Path f = csv(run, name, "_pnl.csv");
        long n;
        try (Stream<String> s = Files.lines(f, StandardCharsets.UTF_8)) { n = Math.max(0, s.count() - 1); }
        List<Object> rows = new ArrayList<>();
        String head;
        try (BufferedReader r = Files.newBufferedReader(f, StandardCharsets.UTF_8)) {
            head = Objects.requireNonNullElse(r.readLine(), "");
            int col = Math.max(1, List.of(head.split(",")).indexOf("net_pnl_usd"));
            long bucket = n <= points ? 1 : (2 * n + points - 1) / points;
            List<Object> lo = null, hi = null, last = null;
            double loV = 0, hiV = 0;
            long loI = 0, hiI = 0, i = 0;
            for (String line; (line = r.readLine()) != null; i++) {
                List<Object> x = row(line);
                if (x.size() <= col || !(x.get(col) instanceof Number v)) continue;
                if (lo == null || v.doubleValue() < loV) { lo = x; loV = v.doubleValue(); loI = i; }
                if (hi == null || v.doubleValue() > hiV) { hi = x; hiV = v.doubleValue(); hiI = i; }
                last = x;
                if ((i + 1) % bucket == 0) {
                    rows.add(loI <= hiI ? lo : hi);
                    if (loI != hiI) rows.add(loI <= hiI ? hi : lo);
                    lo = hi = null;
                }
            }
            if (last != null && (rows.isEmpty() || rows.get(rows.size() - 1) != last)) rows.add(last);
        }
        Map<String, Object> m = new LinkedHashMap<>();
        m.put("run", run);
        m.put("name", name);
        m.put("columns", List.of(head.split(",")));
        m.put("total", n);
        m.put("rows", rows);
        return m;
    }
}
