package com.quantapp.warm;

import com.quantapp.warm.alert.*;
import com.quantapp.warm.app.WarmApp;
import com.quantapp.warm.auth.*;
import com.quantapp.warm.backtest.BacktestStore;
import com.quantapp.warm.control.AuditLog;
import com.quantapp.warm.ipc.MappedRing;
import com.quantapp.warm.ipc.Wire;
import com.quantapp.warm.model.Model.JournalKind;
import com.quantapp.warm.position.PositionKeeper;
import com.quantapp.warm.refdata.ReferenceData;
import com.quantapp.warm.risk.RiskAggregator;
import com.quantapp.warm.session.*;
import com.quantapp.warm.tickstore.TickStore;
import com.quantapp.warm.json.Json;
import com.quantapp.warm.web.WebServer;
import com.sun.net.httpserver.HttpServer;

import java.io.*;
import java.net.*;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.charset.StandardCharsets;
import java.nio.file.*;
import java.time.LocalDate;
import java.util.*;
import java.util.concurrent.*;
import java.util.concurrent.atomic.*;
import java.util.function.BiConsumer;

/**
 * Attacks a live warm path over real sockets, with this test playing the engine: spoofed operators, approving
 * one's own proposal, expired and forged sessions, cross-site and rebinding requests, path traversal, password
 * guessing. Each must be refused, and the legitimate version of the same request must work. Also covers alerts
 * (against a local server only), session recording and the report.
 */
final class HttpSecurityTest {
    private final BiConsumer<Boolean, String> check;
    private final AtomicLong clock = new AtomicLong(1_800_000_000_000L);
    private int port;
    private String cookieName;

    HttpSecurityTest(BiConsumer<Boolean, String> check) { this.check = check; }

    private void ok(boolean c, String what) { check.accept(c, what); }

    record Reply(int code, Map<String, String> headers, String body) {
        Map<String, Object> json() { return Json.parseObject(body); }
    }

    /** Raw HTTP, so the test controls Host, Origin and the exact path. */
    private Reply raw(String method, String path, String cookie, String body, String... headers) throws IOException {
        try (Socket s = new Socket("127.0.0.1", port)) {
            s.setSoTimeout(10_000);
            Map<String, String> h = new LinkedHashMap<>();
            h.put("Host", "localhost:" + port);
            if (body != null) h.put("Content-Type", "application/json");
            for (int i = 0; i < headers.length; i += 2) h.put(headers[i], headers[i + 1]);
            if (cookie != null) h.put("Cookie", cookieName + "=" + cookie);
            byte[] b = body == null ? new byte[0] : body.getBytes(StandardCharsets.UTF_8);
            StringBuilder q = new StringBuilder(method + " " + path + " HTTP/1.1\r\n");
            h.forEach((k, v) -> { if (v != null) q.append(k).append(": ").append(v).append("\r\n"); });
            if (method.equals("POST")) q.append("Content-Length: ").append(b.length).append("\r\n");
            q.append("Connection: close\r\n\r\n");
            OutputStream o = s.getOutputStream();
            o.write(q.toString().getBytes(StandardCharsets.ISO_8859_1));
            o.write(b);
            o.flush();
            String all = new String(s.getInputStream().readAllBytes(), StandardCharsets.UTF_8);
            int cut = all.indexOf("\r\n\r\n");
            if (cut < 0) return new Reply(0, Map.of(), all);
            String[] head = all.substring(0, cut).split("\r\n");
            Map<String, String> rh = new TreeMap<>(String.CASE_INSENSITIVE_ORDER);
            for (int i = 1; i < head.length; i++) rh.put(head[i].substring(0, head[i].indexOf(':')), head[i].substring(head[i].indexOf(':') + 1).trim());
            return new Reply(Integer.parseInt(head[0].split(" ")[1]), rh, all.substring(cut + 4));
        }
    }

    private Reply login(String user, String pw) throws IOException {
        return raw("POST", "/api/login", null, Json.object("user", user, "password", pw));
    }

    private String cookie(Reply r) {
        String c = r.headers().getOrDefault("Set-Cookie", "=;");
        return c.substring(c.indexOf('=') + 1, c.indexOf(';'));
    }

    private Reply post(String cookie, String path, Object... kv) throws IOException { return raw("POST", path, cookie, Json.object(kv)); }

    // ---- the engine's part ------------------------------------------------------------------------
    private static ByteBuffer buf(int n) { return ByteBuffer.allocate(n).order(ByteOrder.LITTLE_ENDIAN); }

    private static void symbol(MappedRing r, int id, String name) {
        ByteBuffer b = buf(40);
        b.putShort(8, (short) id).put(10, String.format("%-8s", name).getBytes(StandardCharsets.US_ASCII)).putLong(24, 100).putLong(32, 100);
        r.write(Wire.SYMBOL_INFO, b);
        ByteBuffer p = buf(24 + Wire.PARAMS_BLOCK_SIZE);
        p.putShort(16, (short) id);
        p.put(24, Wire.setParams(0, id, WarmSelfTest.sample()).array(), 16, Wire.PARAMS_BLOCK_SIZE);
        r.write(Wire.PARAMS, p);
    }

    private static void snapshot(MappedRing r, long tsMs, int id, int flags, long bid, long ask, long ourBid, long ourAsk, long pos, double pnl, double fees, long fills) {
        ByteBuffer b = buf(176);
        b.putLong(0, tsMs * 1_000_000).putLong(8, System.currentTimeMillis() * 1_000_000).putShort(16, (short) id).putInt(20, flags);
        b.putLong(24, bid).putLong(32, 500).putLong(40, ask).putLong(48, 500).putLong(56, ourBid).putLong(64, ourBid > 0 ? 200 : 0)
                .putLong(72, ourAsk).putLong(80, ourAsk > 0 ? 200 : 0).putLong(88, pos).putDouble(96, pnl).putDouble(104, fees)
                .putDouble(112, (bid + ask) / 2.0).putLong(152, fills);
        r.write(Wire.SNAPSHOT, b);
    }

    private static void fill(MappedRing r, long tsMs, int id, boolean buy, long px, long qty, long pos) {
        ByteBuffer b = buf(48);
        b.putLong(0, tsMs * 1_000_000).putShort(8, (short) id).put(10, (byte) (buy ? 0 : 1)).putLong(24, px).putLong(32, qty).putLong(40, pos);
        r.write(Wire.FILL, b);
    }

    private static void beat(MappedRing r, long tsMs, boolean done) {
        r.write(Wire.HEARTBEAT, buf(56).putLong(0, tsMs * 1_000_000).putDouble(16, 60).putInt(44, done ? 1 : 0));
    }

    private static boolean until(Callable<Boolean> c) throws Exception {
        for (long end = System.currentTimeMillis() + 6000; System.currentTimeMillis() < end; Thread.sleep(50)) if (c.call()) return true;
        return false;
    }

    void run(Path tmp) throws Exception {
        store(tmp);
        alerts();
        live(tmp);
    }

    private void refuses(Callable<?> c, String part, String what) {
        try {
            c.call();
            ok(false, what + " (accepted)");
        } catch (Exception e) {
            ok(String.valueOf(e.getMessage()).contains(part), what + " (" + e.getMessage() + ")");
        }
    }

    private void store(Path tmp) throws Exception {
        Path f = tmp.resolve("auth/users.json");
        PrintStream out = new PrintStream(OutputStream.nullOutputStream());
        InputStream pw = new ByteArrayInputStream("correct horse battery\n".getBytes(StandardCharsets.UTF_8));
        ok(UserAdmin.run(new String[]{"add", "carol", "--role", "trader", "--users", f.toString(), "--password-stdin"}, pw, out) == 0, "UserAdmin adds a user with the password from stdin");
        String text = Files.readString(f);
        ok(!text.contains("correct horse"), "the password itself is not stored");
        UserStore s = new UserStore(f);
        ok(s.get("carol").iterations() >= 600_000, "PBKDF2 uses at least 600,000 iterations");
        ok(s.verify("carol", "correct horse battery".toCharArray()) != null && s.verify("carol", "Correct horse battery".toCharArray()) == null, "only the right password verifies");
        s.put("dave", Role.TRADER, "correct horse battery".toCharArray(), false);
        ok(!s.get("dave").hash().equals(s.get("carol").hash()), "the same password hashes differently for two users (salt)");
        if (Files.getFileStore(f).supportsFileAttributeView("posix"))
            ok(java.nio.file.attribute.PosixFilePermissions.toString(Files.getPosixFilePermissions(f)).equals("rw-------"), "only the owner can read the user file");
        for (String bad : List.of("risk", "events", "system", "Risk", "Carol", "a b", "../x", ""))
            refuses(() -> { s.put(bad, Role.TRADER, "correct horse battery".toCharArray(), false); return null; }, bad.matches("[a-z]+") ? "reserved" : "user names", "account name '" + bad + "' is refused");
        refuses(() -> { s.put("erin", Role.TRADER, "short".toCharArray(), false); return null; }, "characters", "a short password is refused");
        refuses(() -> UserAdmin.run(new String[]{"add", "erin", "--role", "trader", "--password=x"}, pw, out), "unknown option", "a password on the command line is refused");
        Files.writeString(f, "{broken");
        PrintStream err = System.err;
        System.setErr(out);
        try { ok(new UserStore(f).list().isEmpty(), "a damaged user file lets nobody in"); } finally { System.setErr(err); }
    }

    private void alerts() throws Exception {
        List<String[]> got = new CopyOnWriteArrayList<>();
        AtomicInteger failures = new AtomicInteger(1);
        HttpServer h = HttpServer.create(new InetSocketAddress("127.0.0.1", 0), 0);
        h.createContext("/", ex -> {
            String b = new String(ex.getRequestBody().readAllBytes(), StandardCharsets.UTF_8);
            int code = failures.getAndDecrement() > 0 ? 500 : 200;
            if (code == 200) got.add(new String[]{ex.getRequestURI().getPath(), b, String.valueOf(ex.getRequestHeaders().getFirst("Authorization")), String.valueOf(ex.getRequestHeaders().getFirst("Priority"))});
            ex.sendResponseHeaders(code, -1);
            ex.close();
        });
        h.start();
        String base = "http://127.0.0.1:" + h.getAddress().getPort();
        try {
            ok(HttpSinks.fromConfig(new Properties(), Map.of()).isEmpty(), "alerts are off without configuration");
            refuses(() -> HttpSinks.webhook("http://example.com/x", null), "https", "a plain-http alert URL to another machine is refused");
            AtomicLong now = new AtomicLong(1_000_000);
            Properties p = new Properties();
            p.setProperty("ntfy.url", base + "/topic-secret");
            p.setProperty("ntfy.token", "tok");
            try (AlertService a = new AlertService(HttpSinks.fromConfig(p, Map.of("QA_ALERT_WEBHOOK_URL", base + "/hook-secret")), 300_000, 3, 10, now::get)) {
                a.raise(Alert.CRITICAL, "kill_switch", "kill", "Kill", "one");
                for (int i = 0; i < 50; i++) a.raise(Alert.CRITICAL, "kill_switch", "kill", "Kill", "again");
                ok(until(() -> got.size() == 2), "both sinks get the alert, after one retry on HTTP 500");
                ok(got.stream().anyMatch(x -> x[0].equals("/hook-secret") && Json.parseObject(x[1]).get("kind").equals("kill_switch")), "webhook body is the JSON alert");
                ok(got.stream().anyMatch(x -> x[0].equals("/topic-secret") && x[1].equals("one") && x[2].equals("Bearer tok") && x[3].equals("urgent")), "ntfy gets text, token and priority");
                ok(a.status().get("suppressed").equals(50L), "50 repeats inside the window are held back");
                ok(!Json.write(a.status()).contains("secret") && !Json.write(a.status()).contains("tok\""), "the status shows no secret URL or token");
                now.addAndGet(300_001);
                a.raise(Alert.CRITICAL, "kill_switch", "kill", "Kill", "later");
                ok(a.history().get(0).text().contains("50 similar"), "after the window it is sent again, with the count held back");
                a.clear("kill");
                a.raise(Alert.CRITICAL, "kill_switch", "kill", "Kill", "new trip");
                ok(a.history().get(0).text().equals("new trip"), "a cleared condition is news at once");
                for (int i = 0; i < 10; i++) a.raise(Alert.WARNING, "feed_gap", "feed:" + i, "Gap", "x");
                ok(a.history().stream().filter(x -> x.kind().equals("feed_gap")).count() == 3, "at most 3 warnings a minute as configured");
                a.raise(Alert.CRITICAL, "limit_breach", "breach", "Breach", "x");
                ok(a.history().get(0).kind().equals("limit_breach"), "a flood of warnings does not use up the critical allowance");
            }
        } finally {
            h.stop(0);
        }
        AlertSink stuck = new AlertSink() {
            @Override public String describe() { return "stuck"; }
            @Override public void send(Alert a) throws InterruptedException { Thread.sleep(60_000); }
        };
        try (AlertService a = new AlertService(List.of(stuck), 0, 1_000_000, 10, System::currentTimeMillis)) {
            long t0 = System.nanoTime();
            for (int i = 0; i < 10_000; i++) a.raise(Alert.CRITICAL, "x", "k" + i % 50, "t", "x");
            double ms = (System.nanoTime() - t0) / 1e6;
            ok(ms < 1000 && (Long) a.status().get("dropped") > 9000, String.format("a stuck sink never blocks the caller (10,000 alerts in %.0f ms, the overflow dropped)", ms));
        }
    }

    private void live(Path tmp) throws Exception {
        Path results = tmp.resolve("results"), sessions = tmp.resolve("sessions"), page = tmp.resolve("console");
        Files.createDirectories(results.resolve("sweep/a"));
        Files.createDirectories(page);
        Files.writeString(page.resolve("index.html"), "<div id=\"root\"></div>");
        Files.writeString(tmp.resolve("secret_summary.json"), "{\"secret\":1}");
        Files.writeString(tmp.resolve("secret_fills.csv"), "secret\n1\n");
        Path run = results.resolve("sweep/a");
        Files.writeString(run.resolve("INTC_lat50us_summary.json"), "{\"symbol\": \"INTC_lat50us\", \"net_pnl_usd\": 12.5}");
        Files.writeString(run.resolve("BAD_summary.json"), "{\"x\": nan}");
        Files.writeString(run.resolve("INTC_lat50us_fills.csv"), "time_s,side,price_usd,qty\n34270.5,S,49.92,200\n34271.5,B,49.91,100\n");
        StringBuilder pnl = new StringBuilder("time_s,net_pnl_usd,position,mid_usd\n");
        for (int i = 0; i < 20_000; i++) pnl.append(34200 + i).append(".0,").append(i == 7777 ? "-99.00" : i == 12_345 ? "77.00" : "1.00").append(",0,50.0\n");
        Files.writeString(run.resolve("INTC_lat50us_pnl.csv"), pnl);
        boolean links = true;
        try { Files.createSymbolicLink(results.resolve("escape"), tmp); } catch (IOException | UnsupportedOperationException e) { links = false; }

        UserStore users = new UserStore(tmp.resolve("live-users.json"), 1000);
        AuditLog audit = new AuditLog(tmp.resolve("live-audit.log"));
        Auth auth = new Auth(users, audit, 4 * 3_600_000L, 12 * 3_600_000L, clock::get);
        MappedRing tel = MappedRing.create(tmp.resolve("t.ring"), 1 << 20), ctl = MappedRing.create(tmp.resolve("c.ring"), 1 << 16);
        LocalDate date = LocalDate.of(2019, 1, 30);
        Files.writeString(tmp.resolve("instr.csv"), "symbol,name,venue,currency,tick,lot,max_gross_usd\n");
        WarmApp app = new WarmApp(tel, ctl, audit, ReferenceData.load(tmp.resolve("instr.csv")), new PositionKeeper(-0.0020, 0.0030),
                new RiskAggregator(new RiskAggregator.Limits(100_000, 3e6, 7500, 600)), new TickStore.FileStore(tmp.resolve("ticks")), date);
        AlertService alerts = AlertService.off();
        app.attachAlerts(alerts);
        SessionRecorder rec = new SessionRecorder(sessions, date, 64 << 20);
        app.attachRecorder(rec);
        WebServer web = new WebServer(app, new WebServer.Config(0, page, auth, new BacktestStore(results), new SessionStore(sessions), Set.of("http://localhost:5173"), false));
        port = web.port();
        cookieName = web.cookieName();
        web.start();
        Thread loop = new Thread(app::run, "test-loop");
        loop.start();
        String pwA = "alice-long-password", pwB = "bob-long-password!", pwV = "vic-long-password!";
        try {
            ok(Boolean.TRUE.equals(raw("GET", "/api/session", null, null).json().get("setupRequired")), "without users the console is told to set up, and nobody is let in");
            users.put("alice", Role.TRADER, ("x" + pwA).toCharArray(), false);
            users.put("bob", Role.APPROVER, ("x" + pwB).toCharArray(), false);
            users.put("vic", Role.VIEWER, ("x" + pwV).toCharArray(), false);
            final int full = 1 | 2 | 4 | 16;
            symbol(tel, 0, "INTC");
            snapshot(tel, 34_300_000, 0, full, 499_900, 500_000, 499_900, 500_000, 0, 0, 0, 0);
            beat(tel, 34_300_000, false);

            // no session
            for (String g : List.of("/api/state", "/api/stream", "/api/audit", "/api/report", "/api/backtests", "/api/sessions", "/api/sessions/x"))
                ok(raw("GET", g, null, null).code() == 401, "GET " + g + " without a session is refused");
            ok(post(null, "/api/kill", "operator", "alice").code() == 401, "POST without a session is refused, whatever operator it names");
            ok(raw("GET", "/", null, null).code() == 200, "the sign-in page itself is public");

            // signing in
            Reply la = login("alice", "x" + pwA);
            String alice = cookie(la), sc = la.headers().get("Set-Cookie");
            ok(la.code() == 200 && sc.contains("HttpOnly") && sc.contains("SameSite=Strict") && alice.length() >= 43, "sign-in sets an HttpOnly, SameSite=Strict cookie with a 256-bit token");
            ok(!la.body().contains(alice), "the token is not in the response body, where scripts could read it");
            String bob = cookie(login("bob", "x" + pwB)), vic = cookie(login("vic", "x" + pwV));
            ok(raw("GET", "/api/state", alice, null).code() == 200, "with a session the state is served");
            ok(raw("GET", "/api/state", "A".repeat(43), null).code() == 401, "a forged token is refused");
            ok(until(() -> raw("GET", "/api/state", alice, null).body().contains("\"maxPosition\":1000")), "the engine's parameters arrived");

            // attack: operator in the body
            Reply r = post(alice, "/api/params", "operator", "mallory", "symbol", "INTC", "changes", Map.of("maxPosition", 3000), "reason", "spoof");
            Map<?, ?> prop = (Map<?, ?>) ((List<?>) r.json().get("result")).get(0);
            ok("alice".equals(prop.get("proposer")), "ATTACK operator in the body: the proposal is alice's, not mallory's");
            String approve = "/api/proposals/" + prop.get("id") + "/approve";
            // attack: approving one's own proposal
            r = post(alice, approve, "operator", "bob");
            ok(r.code() == 403, "ATTACK alice approves her own proposal naming bob in the body: " + r.code());
            Reply own = post(bob, "/api/params", "symbol", "INTC", "changes", Map.of("quoteQty", 200), "reason", "bob's own");
            Object ownId = ((Map<?, ?>) ((List<?>) own.json().get("result")).get(0)).get("id");
            r = post(bob, "/api/proposals/" + ownId + "/approve", "operator", "alice");
            ok(r.code() == 400 && r.body().contains("four eyes"), "ATTACK an approver approves their own proposal: four eyes refuses");
            // a limit lowered after the proposal must survive its approval
            ByteBuffer pb = buf(24 + Wire.PARAMS_BLOCK_SIZE);
            pb.put(24, Wire.setParams(0, 0, WarmSelfTest.sample().with(Map.of("riskMaxPosition", 500.0))).array(), 16, Wire.PARAMS_BLOCK_SIZE);
            tel.write(Wire.PARAMS, pb);
            until(() -> raw("GET", "/api/state", bob, null).body().contains("\"riskMaxPosition\":500"));
            r = post(bob, approve);
            ok(r.code() == 200 && "bob".equals(((Map<?, ?>) r.json().get("result")).get("operator")), "bob approves alice's proposal");
            AtomicLong sentRisk = new AtomicLong(), sentMax = new AtomicLong();
            ctl.read((type, b) -> { if (type == Wire.CMD_SET_PARAMS) { sentMax.set(b.getLong(16 + 56)); sentRisk.set(b.getLong(16 + 104)); } }, 100);
            ok(sentMax.get() == 3000 && sentRisk.get() == 500, "approval applies only the proposed change: the limit lowered meanwhile stays lowered");

            // roles
            ok(post(vic, "/api/flatten", "symbol", "ALL").code() == 403 && post(vic, "/api/rearm", "reason", "x", "killId", 1).code() == 403, "a viewer cannot trade or re-arm");
            r = post(vic, "/api/kill", "operator", "risk", "reason", "looks wrong");
            ok(r.code() == 200 && "vic".equals(((Map<?, ?>) r.json().get("result")).get("operator")), "a viewer can kill, recorded under their own name even when claiming to be 'risk'");

            // attacks: cross-site, rebinding, wrong type
            String kill = "{\"reason\":\"csrf\"}";
            for (String[] h : new String[][]{{"Origin", "http://evil.example"}, {"Origin", "null"}, {"Origin", "http://localhost:3000"}, {"Origin", "http://localhost:" + port + ".evil.example"}, {"Sec-Fetch-Site", "cross-site"}, {"Sec-Fetch-Site", "same-site"}})
                ok(raw("POST", "/api/kill", alice, kill, h).code() == 403, "ATTACK POST with " + h[0] + " " + h[1] + " is refused");
            ok(raw("POST", "/api/login", null, "{}", "Origin", "http://evil.example").code() == 403, "ATTACK cross-site sign-in is refused");
            ok(raw("POST", "/api/kill", alice, kill, "Content-Type", "text/plain").code() == 415, "ATTACK a form-style POST (text/plain) is refused");
            ok(raw("GET", "/api/state", alice, null, "Host", "evil.example:" + port).code() == 403 && raw("GET", "/", null, null, "Host", "evil.example").code() == 403, "ATTACK DNS rebinding (foreign Host) is refused");
            ok(raw("POST", "/api/enable", alice, "{\"symbol\":\"ALL\",\"on\":true}", "Origin", "http://localhost:" + port, "Sec-Fetch-Site", "same-origin").code() == 200, "the console's own origin works");
            ok(raw("POST", "/api/enable", alice, "{\"symbol\":\"ALL\",\"on\":true}", "Origin", "http://localhost:5173").code() == 200, "an origin allowed by configuration works");
            ok(raw("POST", "/api/login", null, "[".repeat(60_000)).code() == 400, "ATTACK a deeply nested body is refused");
            ok(raw("POST", "/api/login", null, "\"" + "a".repeat(70_000) + "\"").code() == 413, "ATTACK an oversized body is refused");

            // backtests, and traversal
            r = raw("GET", "/api/backtests", alice, null);
            ok(((Map<?, ?>) ((List<?>) r.json().get("runs")).get(0)).get("run").equals("sweep/a"), "the run list finds nested runs");
            r = raw("GET", "/api/backtests/summary?run=sweep/a", alice, null);
            ok(r.body().contains("\"net_pnl_usd\":12.5") && r.body().contains("unreadable summary"), "summaries are served; a broken one is marked");
            r = raw("GET", "/api/backtests/fills?run=sweep%2Fa&name=INTC_lat50us&offset=1&limit=1", alice, null);
            ok(((List<?>) r.json().get("rows")).size() == 1 && r.json().get("total").equals(2L), "fills are paged");
            r = raw("GET", "/api/backtests/pnl?run=sweep/a&name=INTC_lat50us&points=100", alice, null);
            ok(((List<?>) r.json().get("rows")).size() <= 102 && r.body().contains("-99.0") && r.body().contains("77.0"), "20,000 PnL rows become about 100 that keep the low and the high");
            for (String q : List.of("summary?run=..", "summary?run=../", "summary?run=%2e%2e", "summary?run=sweep/../..", "summary?run=/etc", "summary?run=sweep//a", "summary?run=..%5C..", "summary?run=%00",
                    "fills?run=sweep/a&name=../../../secret", "fills?run=sweep/a&name=..%2F..%2F..%2Fsecret", "pnl?run=sweep/a&name=/etc/passwd")) {
                Reply t = raw("GET", "/api/backtests/" + q, alice, null);
                ok(t.code() == 400 && !t.body().contains("\"secret\""), "ATTACK traversal " + q + ": " + t.code());
            }
            if (links) ok(raw("GET", "/api/backtests/summary?run=escape", alice, null).code() == 400 && !raw("GET", "/api/backtests", alice, null).body().contains("escape"), "ATTACK a symbolic link out of the results folder is refused");
            for (String q : List.of("..", "../sessions", "%2e%2e%2f%2e%2e", rec.id() + "%2f.."))
                ok(raw("GET", "/api/sessions/" + q + "/timeline?symbol=INTC", alice, null).code() >= 400, "ATTACK traversal in a session id " + q);
            ok(raw("GET", "/api/sessions/" + rec.id() + "/timeline?symbol=../../live-users", alice, null).code() == 400, "ATTACK traversal in the symbol");
            ok(!raw("GET", "/../live-users.json", null, null).body().contains("hash") && !raw("GET", "/%2e%2e/live-users.json", null, null).body().contains("hash"), "ATTACK traversal in static files");

            // recording: a fill, a move, a kill
            fill(tel, 34_301_000, 0, true, 499_900, 200, 200);
            snapshot(tel, 34_301_000, 0, full, 499_800, 499_900, 499_800, 499_900, 200, -0.60, -0.40, 1);
            snapshot(tel, 34_312_000, 0, full, 499_500, 499_600, 499_500, 499_600, 200, -6.60, -0.40, 1);
            snapshot(tel, 34_313_000, 0, full | 8, 499_500, 499_600, 0, 0, 200, -6.60, -0.40, 1);
            beat(tel, 34_313_000, false);
            String tl = "/api/sessions/" + rec.id() + "/timeline?symbol=INTC&from=34301000&to=34400000";
            ok(until(() -> raw("GET", tl, alice, null).body().contains("kill switch")), "the recorded session can be queried while it runs");
            Map<String, Object> t = raw("GET", tl, alice, null).json();
            ok(((Map<?, ?>) t.get("before")).get("bid").equals(49.99) && ((List<?>) t.get("snapshots")).size() == 3, "the timeline gives the state before the window and the snapshots in it");
            List<?> dec = (List<?>) t.get("decisions");
            ok(((Map<?, ?>) dec.get(0)).get("reason").equals("our order was filled") && ((Map<?, ?>) dec.get(dec.size() - 1)).get("action").equals("pulled"), "decisions name the fill and the kill as reasons");
            Map<String, Object> cut = raw("GET", tl + "&limit=1", alice, null).json();
            int pages = 1, seen = ((List<?>) cut.get("snapshots")).size();
            while (cut.get("nextFromMs") != null && pages++ < 20) {
                cut = raw("GET", "/api/sessions/" + rec.id() + "/timeline?symbol=INTC&to=34400000&limit=1&from=" + cut.get("nextFromMs"), alice, null).json();
                seen += ((List<?>) cut.get("snapshots")).size();
            }
            ok(seen == 3 && pages < 20, "paging with limit=1 visits every snapshot once");
            Map<String, Object> rep = raw("GET", "/api/report", alice, null).json();
            Map<?, ?> wf = (Map<?, ?>) ((List<?>) rep.get("worstFills")).get(0);
            ok(Math.abs(((Number) wf.get("markoutUsd")).doubleValue() + 7.0) < 1e-9, "the report prices the fill 11 s later: 200 shares x 3.5 cents = -$7.00");
            ok(Math.abs(((Number) ((Map<?, ?>) rep.get("total")).get("netPnlUsd")).doubleValue() + 6.60) < 1e-6 && ((Map<?, ?>) rep.get("reconciliation")).get("breaks").equals(0L), "report PnL is -$6.60 and reconciles");
            ok(raw("GET", "/api/report?format=md", alice, null).body().contains("# Daily report, 2019-01-30"), "the report is also served as Markdown");
            ok(((List<?>) rep.get("alerts")).toString().contains("Kill switch"), "the kill raised an alert, in the report even with no sink");

            // every alert trigger, from the telemetry that causes it
            tel.write(Wire.EVENT, buf(40).putLong(0, 34_314_000_000_000L).put(10, (byte) JournalKind.FEED_GAP.ordinal()));
            snapshot(tel, 34_315_000, 0, full, 499_500, 499_600, 0, 0, 900, -6.60, -0.40, 1);    // 900 shares never explained by a fill
            snapshot(tel, 34_316_000, 0, full, 499_500, 499_600, 0, 0, 3000, -6.60, -0.40, 1);   // $150k gross against a $100k limit
            for (String kind : List.of("feed_gap", "reconciliation", "limit_breach", "engine_disconnect"))
                ok(until(() -> alerts.history().stream().anyMatch(x -> x.kind().equals(kind))), "telemetry raises the " + kind + " alert");
            snapshot(tel, 34_317_000, 0, full, 499_500, 499_600, 0, 0, 200, -6.60, -0.40, 1);

            // attack: password guessing
            int blocked = 0;
            for (int i = 0; i < 12; i++) if (login("bob", "wrong password " + i).code() == 429) blocked++;
            ok(blocked == 7, "ATTACK password guessing: locked after 5 tries, " + blocked + " of 12 refused unread");
            r = login("bob", "x" + pwB);
            ok(r.code() == 429 && Integer.parseInt(r.headers().get("Retry-After")) <= 30, "even the right password waits while locked, and is told how long");
            ok(raw("GET", "/api/state", bob, null).code() == 200, "bob's open session is not affected by the lock");
            clock.addAndGet(31_000);
            ok(login("bob", "x" + pwB).code() == 200, "after the wait the right password works");
            clock.addAndGet(61_000);
            ExecutorService pool = Executors.newFixedThreadPool(8);
            List<Future<Integer>> fs = new ArrayList<>();
            for (int i = 0; i < 40; i++) { final int n = i; fs.add(pool.submit(() -> login("vic", "parallel guess " + n).code())); }
            int tried = 0;
            for (var x : fs) if (x.get() == 401) tried++;
            pool.shutdown();
            ok(tried == 5, "ATTACK 40 parallel guesses: only " + tried + " were checked");
            clock.addAndGet(61_000);
            int spray = 0;
            for (int i = 0; i < 80; i++) if (login("user" + i, "spray password").code() == 401) spray++;
            ok(spray == 60, "ATTACK one password against 80 names: only " + spray + " a minute are checked");
            ok(login("nobody-" + UUID.randomUUID().toString().substring(0, 8), "x").body().equals(login("alice", "x").body()), "unknown and known names get the same answer");

            // attack: ended sessions
            clock.addAndGet(61_000);
            String bob2 = cookie(login("bob", "x" + pwB));
            raw("POST", "/api/logout", bob2, "{}");
            ok(raw("GET", "/api/state", bob2, null).code() == 401, "ATTACK a signed-out token is replayed: refused");
            users.put("bob", Role.APPROVER, "another-long-secret".toCharArray(), true);
            ok(raw("GET", "/api/state", bob, null).code() == 401, "changing a password ends that user's sessions");
            CompletableFuture<Reply> stream = CompletableFuture.supplyAsync(() -> {
                try { return raw("GET", "/api/stream", alice, null); } catch (IOException e) { return new Reply(0, Map.of(), e.toString()); }
            });
            Thread.sleep(300);
            ok(!stream.isDone(), "the live stream stays open while signed in");
            clock.addAndGet(4 * 3_600_000L);
            ok(raw("GET", "/api/state", alice, null).code() == 401 && post(alice, "/api/kill").code() == 401, "ATTACK an idle, expired session is refused");
            ok(stream.get(5, TimeUnit.SECONDS).body().contains("event: signedout"), "the open stream is closed when the session ends");
            String again = cookie(login("alice", "x" + pwA));
            for (int i = 0; i < 4; i++) { clock.addAndGet(3 * 3_600_000L); if (i < 3) raw("GET", "/api/state", again, null); }
            ok(raw("GET", "/api/state", again, null).code() == 401, "a session in constant use still ends after 12 hours");

            // end of day
            beat(tel, 57_600_000, true);
            ok(until(() -> Files.exists(rec.dir().resolve("report.md"))), "the daily report is written when the day ends");
            ok(Files.readString(rec.dir().resolve("report.json")).contains("\"final\":true"), "and is marked final");
            String log = Files.readString(audit.path());
            ok(!log.contains("mallory") && log.contains("\"operator\":\"alice\",\"action\":\"propose\"") && log.contains("login-failed") && !log.contains("password"), "the audit log has the real names, the failed sign-ins and no passwords");
            ok(AuditLog.verify(audit.path()) == null, "the audit chain is intact after all of this");
        } finally {
            web.stop();
            app.stop();
            loop.join();
            app.close();
        }
        ok(new SessionStore(sessions).get(rec.id()).get("endedUtc") != null, "closing marks the session ended");
    }
}
