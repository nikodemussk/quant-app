package com.quantapp.warm.control;

import com.quantapp.warm.json.Json;

import java.io.BufferedWriter;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.StandardOpenOption;
import java.security.MessageDigest;
import java.time.Instant;
import java.util.*;

/**
 * Compliance and Audit context: every operator action, as one JSON line, append-only. Each line carries the
 * SHA-256 of the previous line, so an edited or deleted line breaks the chain (verify() finds where).
 * Times are UTC from the system clock (RTS 25 wants them traceable to UTC; in colo that clock is PTP-disciplined).
 */
public final class AuditLog implements AutoCloseable {
    public record Entry(long seq, String utc, String operator, String action, String detail, String outcome, String prevHash, String hash) {}

    private final Path path;
    private final BufferedWriter out;
    private final List<Entry> recent = new ArrayList<>();
    private String lastHash;
    private long seq;
    private volatile java.util.function.Consumer<Entry> listener = e -> { };

    public AuditLog(Path path) throws IOException {
        this.path = path;
        Files.createDirectories(path.toAbsolutePath().getParent());
        // Continue an existing chain rather than starting a new one.
        String prev = "0".repeat(64);
        long n = 0;
        if (Files.exists(path)) {
            for (String line : Files.readAllLines(path, StandardCharsets.UTF_8)) {
                if (line.isBlank()) continue;
                Map<String, Object> m = Json.parseObject(line);
                prev = (String) m.get("hash");
                n = ((Number) m.get("seq")).longValue();
            }
        }
        lastHash = prev;
        seq = n;
        out = Files.newBufferedWriter(path, StandardCharsets.UTF_8, StandardOpenOption.CREATE, StandardOpenOption.APPEND);
    }

    public synchronized Entry record(String operator, String action, String detail, String outcome) {
        long s = ++seq;
        String utc = Instant.now().toString();
        String body = Json.object("seq", s, "utc", utc, "operator", operator, "action", action, "detail", detail,
                "outcome", outcome, "prev", lastHash);
        String hash = sha256(body);
        String line = body.substring(0, body.length() - 1) + ",\"hash\":\"" + hash + "\"}";
        try {
            out.write(line);
            out.newLine();
            out.flush();
        } catch (IOException e) {
            throw new IllegalStateException("audit log write failed: refusing to continue without an audit trail", e);
        }
        Entry e = new Entry(s, utc, operator, action, detail, outcome, lastHash, hash);
        lastHash = hash;
        recent.add(e);
        if (recent.size() > 500) recent.remove(0);
        listener.accept(e);
        return e;
    }

    /** Told about every entry, on the thread that wrote it: must be quick and thread-safe. */
    public void onEntry(java.util.function.Consumer<Entry> l) { listener = l; }

    public synchronized List<Entry> recent() { return new ArrayList<>(recent); }

    /** Re-reads the file and checks every link. Returns null if intact, or a description of the first break. */
    public static String verify(Path path) throws IOException {
        String prev = "0".repeat(64);
        int lineNo = 0;
        for (String line : Files.readAllLines(path, StandardCharsets.UTF_8)) {
            lineNo++;
            if (line.isBlank()) continue;
            Map<String, Object> m = Json.parseObject(line);
            String hash = (String) m.get("hash");
            if (!prev.equals(m.get("prev"))) return "line " + lineNo + ": previous-hash link broken";
            String body = line.substring(0, line.lastIndexOf(",\"hash\":")) + "}";
            if (!sha256(body).equals(hash)) return "line " + lineNo + ": contents changed after it was written";
            prev = hash;
        }
        return null;
    }

    static String sha256(String s) {
        try {
            byte[] d = MessageDigest.getInstance("SHA-256").digest(s.getBytes(StandardCharsets.UTF_8));
            return HexFormat.of().formatHex(d);
        } catch (Exception e) {
            throw new IllegalStateException(e);
        }
    }

    public Path path() { return path; }

    @Override
    public void close() throws IOException { out.close(); }
}
