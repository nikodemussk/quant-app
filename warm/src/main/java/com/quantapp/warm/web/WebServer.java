package com.quantapp.warm.web;

import com.quantapp.warm.auth.Auth;
import com.quantapp.warm.auth.Role;
import com.quantapp.warm.backtest.BacktestStore;
import com.quantapp.warm.control.AuditLog;
import com.quantapp.warm.control.ControlPlane;
import com.quantapp.warm.control.EngineCommands;
import com.quantapp.warm.json.Json;
import com.quantapp.warm.report.DailyReport;
import com.quantapp.warm.session.SafePath;
import com.quantapp.warm.session.SessionStore;
import com.sun.net.httpserver.HttpExchange;
import com.sun.net.httpserver.HttpHandler;
import com.sun.net.httpserver.HttpServer;

import java.io.IOException;
import java.io.OutputStream;
import java.net.InetSocketAddress;
import java.net.URLDecoder;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.*;
import java.util.concurrent.Executors;
import java.util.concurrent.Semaphore;

/**
 * The REST and streaming edge of the control plane (JDK HttpServer, no framework); docs/API.md is the contract.
 * Binds to localhost only. Every request must name this server in its Host header (no DNS rebinding), every POST
 * must come from this console's own origin (no cross-site requests) and carry JSON, and everything but the static
 * page and signing in needs a session. The operator of a command is always the session's user; an "operator"
 * in a request body is ignored.
 */
public final class WebServer {
    public record Config(int port, Path console, Auth auth, BacktestStore backtests, SessionStore sessions, Set<String> extraOrigins,
                         boolean secureCookie) {}

    private static final int MAX_BODY = 64 << 10;

    private static final class Http extends RuntimeException {
        private static final long serialVersionUID = 1L;
        final int code;
        Http(int code, String m) { super(m); this.code = code; }
    }

    private final Desk desk;
    private final Config cfg;
    private final Auth auth;
    private final HttpServer server;
    private final Path console;
    private final int port;
    private final String cookie;
    private final Set<String> hosts;
    private final Semaphore streams = new Semaphore(64);
    private volatile boolean stopping;

    public WebServer(Desk desk, Config cfg) throws IOException {
        this.desk = desk;
        this.cfg = cfg;
        this.auth = cfg.auth();
        this.console = cfg.console();
        server = HttpServer.create(new InetSocketAddress("127.0.0.1", cfg.port()), 64);
        port = server.getAddress().getPort();
        cookie = "qa_session_" + port;  // browsers share cookies between ports of a host, so two desks need two names
        hosts = Set.of("localhost:" + port, "127.0.0.1:" + port);
        server.setExecutor(Executors.newVirtualThreadPerTaskExecutor());
        server.createContext("/api/session", guard(this::session));
        server.createContext("/api/login", guard(this::login));
        server.createContext("/api/logout", guard(this::logout));
        server.createContext("/api/stream", guard(this::stream));
        server.createContext("/api/", guard(this::api));
        server.createContext("/", guard(this::staticFile));
    }

    public int port() { return port; }
    public String cookieName() { return cookie; }

    public void start() { server.start(); }

    public void stop() { stopping = true; server.stop(0); }

    // ---- what every request goes through ------------------------------------------------------------
    private HttpHandler guard(HttpHandler h) {
        return ex -> {
            try {
                var out = ex.getResponseHeaders();
                out.set("X-Content-Type-Options", "nosniff");
                out.set("X-Frame-Options", "DENY");
                out.set("Referrer-Policy", "no-referrer");
                out.set("Content-Security-Policy", "default-src 'self'; style-src 'self' 'unsafe-inline'; img-src 'self' data:; frame-ancestors 'none'; base-uri 'none'; form-action 'self'");
                boolean read = "GET".equals(ex.getRequestMethod());
                if (!read && !"POST".equals(ex.getRequestMethod())) throw new Http(405, "use GET or POST");
                List<String> host = ex.getRequestHeaders().getOrDefault("Host", List.of());
                if (host.size() != 1 || !hosts.contains(host.get(0).toLowerCase(Locale.ROOT))) throw new Http(403, "unknown host");
                if (!read) sameOrigin(ex);
                h.handle(ex);
            } catch (Http e) {
                fail(ex, e.code, e.getMessage());
            } catch (SafePath.NotFound e) {
                fail(ex, 404, e.getMessage());
            } catch (IllegalArgumentException | ClassCastException e) {
                fail(ex, 400, e instanceof ClassCastException ? "a field has the wrong type" : e.getMessage());
            } catch (IOException e) {
                ex.close();  // the client went away, or a file could not be read
            } catch (Exception e) {
                System.err.println("web: " + ex.getRequestURI().getPath() + ": " + e);
                fail(ex, 500, "internal error");
            }
        };
    }

    /** Browsers always send Origin with a POST; scripts that send none also carry no cookie they did not sign in for. */
    private void sameOrigin(HttpExchange ex) {
        List<String> origin = ex.getRequestHeaders().getOrDefault("Origin", List.of());
        String site = ex.getRequestHeaders().getFirst("Sec-Fetch-Site");
        boolean extra = origin.size() == 1 && cfg.extraOrigins().contains(origin.get(0));
        if (!origin.isEmpty() && !extra) {
            String o = origin.get(0).toLowerCase(Locale.ROOT);
            if (origin.size() != 1 || !(o.startsWith("http://") || o.startsWith("https://")) || !hosts.contains(o.substring(o.indexOf("//") + 2)))
                throw new Http(403, "cross-origin request refused");
        }
        if (site != null && !extra && !"same-origin".equals(site)) throw new Http(403, "cross-origin request refused");
        String type = ex.getRequestHeaders().getFirst("Content-Type");
        if (type == null || !type.toLowerCase(Locale.ROOT).split(";")[0].trim().equals("application/json"))
            throw new Http(415, "send application/json");
    }

    private static void fail(HttpExchange ex, int code, String msg) {
        try {
            if (ex.getResponseCode() != -1) { ex.close(); return; }
            send(ex, code, Json.object("ok", false, "error", String.valueOf(msg)), "application/json");
        } catch (IOException e) {
            ex.close();
        }
    }

    private static void send(HttpExchange ex, int code, String body, String type) throws IOException {
        byte[] b = body.getBytes(StandardCharsets.UTF_8);
        ex.getResponseHeaders().set("Content-Type", type + "; charset=utf-8");
        ex.getResponseHeaders().set("Cache-Control", "no-store");
        ex.sendResponseHeaders(code, b.length);
        try (OutputStream o = ex.getResponseBody()) { o.write(b); }
    }

    private static void sendJson(HttpExchange ex, String json) throws IOException { send(ex, 200, json, "application/json"); }

    private static Map<String, Object> body(HttpExchange ex) throws IOException {
        byte[] b = ex.getRequestBody().readNBytes(MAX_BODY + 1);
        if (b.length > MAX_BODY) throw new Http(413, "request too large");
        return b.length == 0 ? Map.of() : Json.parseObject(new String(b, StandardCharsets.UTF_8));
    }

    // ---- sessions -----------------------------------------------------------------------------------
    private String token(HttpExchange ex) {
        for (String h : ex.getRequestHeaders().getOrDefault("Cookie", List.of()))
            for (String c : h.split(";")) {
                String t = c.trim();
                if (t.startsWith(cookie + "=")) return t.substring(cookie.length() + 1);
            }
        return null;
    }

    private Auth.Session need(HttpExchange ex, boolean touch) {
        Auth.Session s = auth.check(token(ex), touch);
        if (s == null) throw new Http(401, "sign in first");
        return s;
    }

    private void setCookie(HttpExchange ex, String value, long maxAgeS) {
        ex.getResponseHeaders().add("Set-Cookie", cookie + "=" + value + "; Path=/; HttpOnly; SameSite=Strict; Max-Age=" + maxAgeS
                + (cfg.secureCookie() ? "; Secure" : ""));
    }

    private String describe(Auth.Session s) {
        if (s == null) return Json.object("authenticated", false, "setupRequired", auth.noUsers());
        return Json.object("authenticated", true, "user", s.user(), "role", s.role().name().toLowerCase(Locale.ROOT),
                "canTrade", s.role().canTrade(), "canApprove", s.role().canApprove(), "expiresMs", s.expiresMs());
    }

    private void session(HttpExchange ex) throws IOException {
        if (!ex.getRequestURI().getPath().equals("/api/session")) { api(ex); return; }  // /api/sessions shares the prefix
        sendJson(ex, describe(auth.check(token(ex), false)));
    }

    private void login(HttpExchange ex) throws IOException {
        if (!"POST".equals(ex.getRequestMethod())) throw new Http(405, "use POST");
        Map<String, Object> b = body(ex);
        try {
            String t = auth.login(str(b, "user"), str(b, "password").toCharArray());
            auth.logout(token(ex));  // signing in again replaces the old session
            setCookie(ex, t, auth.maxMs() / 1000);
            sendJson(ex, Json.object("ok", true, "result", new Json.Raw(describe(auth.check(t, true)))));
        } catch (Auth.Refused e) {
            if (e.retryAfterMs > 0) {
                ex.getResponseHeaders().set("Retry-After", String.valueOf((e.retryAfterMs + 999) / 1000));
                throw new Http(429, e.getMessage());
            }
            throw new Http(401, e.getMessage());
        } catch (InterruptedException e) {
            Thread.currentThread().interrupt();
            throw new Http(503, "shutting down");
        }
    }

    private void logout(HttpExchange ex) throws IOException {
        if (!"POST".equals(ex.getRequestMethod())) throw new Http(405, "use POST");
        auth.logout(token(ex));
        setCookie(ex, "", 0);
        sendJson(ex, Json.object("ok", true));
    }

    private void stream(HttpExchange ex) throws IOException {
        String token = token(ex);
        need(ex, true);
        if (!streams.tryAcquire()) throw new Http(503, "too many open streams");
        ex.getResponseHeaders().set("Content-Type", "text/event-stream");
        ex.getResponseHeaders().set("Cache-Control", "no-store");
        long seen = -1;
        try {
            ex.sendResponseHeaders(200, 0);
            try (OutputStream o = ex.getResponseBody()) {
                long lastBeat = System.currentTimeMillis(), lastCheck = lastBeat;
                while (!stopping) {
                    long now = System.currentTimeMillis();
                    if (now - lastCheck > 1000) {
                        lastCheck = now;
                        if (auth.check(token, false) == null) {
                            o.write("event: signedout\ndata: {}\n\n".getBytes(StandardCharsets.UTF_8));
                            return;
                        }
                    }
                    long v = desk.stateVersion();
                    if (v != seen) {
                        seen = v;
                        o.write(("data: " + desk.stateJson() + "\n\n").getBytes(StandardCharsets.UTF_8));
                        o.flush();
                    } else if (now - lastBeat > 10_000) {
                        o.write(": keep-alive\n\n".getBytes(StandardCharsets.UTF_8));
                        o.flush();
                        lastBeat = now;
                    }
                    Thread.sleep(150);
                }
            }
        } catch (IOException | InterruptedException e) {
            // client went away
        } finally {
            streams.release();
        }
    }

    // ---- everything else under /api -----------------------------------------------------------------
    private void api(HttpExchange ex) throws IOException {
        Auth.Session s = need(ex, true);
        if ("GET".equals(ex.getRequestMethod())) { read(ex); return; }
        String path = ex.getRequestURI().getPath();
        Map<String, Object> b = body(ex);
        Object result;
        try {
            result = desk.onLoop(() -> dispatch(path, b, s.user(), s.role()));
        } catch (RuntimeException e) {
            throw e;
        } catch (Exception e) {
            throw new Http(504, "the warm path did not answer in time: check the state before trying again");
        }
        sendJson(ex, Json.object("ok", true, "result", result));
    }

    private static Map<String, String> query(HttpExchange ex) {
        Map<String, String> q = new HashMap<>();
        String raw = ex.getRequestURI().getRawQuery();
        if (raw != null)
            for (String kv : raw.split("&")) {
                int i = kv.indexOf('=');
                if (i > 0) q.put(URLDecoder.decode(kv.substring(0, i), StandardCharsets.UTF_8), URLDecoder.decode(kv.substring(i + 1), StandardCharsets.UTF_8));
            }
        return q;
    }

    private static long whole(Map<String, String> q, String k, long def) {
        String v = q.get(k);
        if (v == null) return def;
        try { return Long.parseLong(v); } catch (NumberFormatException e) { throw new IllegalArgumentException(k + " must be a whole number"); }
    }

    private static int count(Map<String, String> q, String k, int def) {
        return (int) Math.max(0, Math.min(Integer.MAX_VALUE, whole(q, k, def)));
    }

    private static String must(Map<String, String> q, String k) {
        String v = q.get(k);
        if (v == null || v.isEmpty()) throw new IllegalArgumentException(k + " is required");
        return v;
    }

    private void read(HttpExchange ex) throws IOException {
        String path = ex.getRequestURI().getPath();
        Map<String, String> q = query(ex);
        String[] p = path.split("/", -1);  // "", "api", ...
        switch (path) {
            case "/api/state" -> sendJson(ex, desk.stateJson());
            case "/api/audit" -> audit(ex);
            case "/api/report" -> {
                Map<String, Object> r;
                try {
                    r = desk.onLoop(() -> desk.report(false));
                } catch (Exception e) {
                    throw new Http(504, "the warm path did not answer in time");
                }
                report(ex, q, Json.write(r), () -> DailyReport.markdown(r));
            }
            case "/api/backtests" -> sendJson(ex, Json.write(cfg.backtests().runs()));
            case "/api/backtests/summary" -> sendJson(ex, Json.write(cfg.backtests().summaries(must(q, "run"))));
            case "/api/backtests/fills" -> sendJson(ex, Json.write(cfg.backtests().fills(must(q, "run"), must(q, "name"),
                    whole(q, "offset", 0), count(q, "limit", 1000))));
            case "/api/backtests/pnl" -> sendJson(ex, Json.write(cfg.backtests().pnl(must(q, "run"), must(q, "name"), count(q, "points", 1500))));
            case "/api/sessions" -> sendJson(ex, Json.write(cfg.sessions().list()));
            default -> {
                boolean sess = p.length >= 4 && "sessions".equals(p[2]);
                if (sess && p.length == 4) sendJson(ex, Json.write(cfg.sessions().get(p[3])));
                else if (sess && p.length == 5 && "timeline".equals(p[4]))
                    sendJson(ex, Json.write(cfg.sessions().timeline(p[3], must(q, "symbol"), whole(q, "from", 0), whole(q, "to", 86_400_000L), count(q, "limit", 1000))));
                else if (sess && p.length == 5 && "report".equals(p[4])) {
                    boolean md = "md".equals(q.get("format"));
                    send(ex, 200, cfg.sessions().report(p[3], md), md ? "text/markdown" : "application/json");
                } else throw new Http(404, "unknown endpoint");
            }
        }
    }

    private static void report(HttpExchange ex, Map<String, String> q, String json, java.util.function.Supplier<String> md) throws IOException {
        if ("md".equals(q.get("format"))) send(ex, 200, md.get(), "text/markdown");
        else sendJson(ex, json);
    }

    private void audit(HttpExchange ex) throws IOException {
        AuditLog a = desk.audit();
        String verdict = AuditLog.verify(a.path());
        List<AuditLog.Entry> r = a.recent();
        Collections.reverse(r);
        sendJson(ex, Json.object("intact", verdict == null, "problem", verdict, "file", a.path().toAbsolutePath().toString(), "entries", r));
    }

    private static final Set<String> TRADING = Set.of("/api/rearm", "/api/speed", "/api/overlay", "/api/enable", "/api/flatten", "/api/params");

    private Object dispatch(String path, Map<String, Object> b, String op, Role role) {
        ControlPlane cp = desk.control();
        String reason = b.get("reason") instanceof String r ? r : null;
        if (TRADING.contains(path) && !role.canTrade()) {
            desk.audit().record(op, path.substring(5), "", "REFUSED: a viewer may only trip the kill switch");
            throw new Http(403, "your role may not do this");
        }
        return switch (path) {
            case "/api/kill" -> cp.kill(op, reason);
            case "/api/rearm" -> cp.rearm(op, reason, whole(b, "killId"));
            case "/api/speed" -> cp.speed(op, num(b, "speed"));
            case "/api/overlay" -> overlay(b, op, (int) whole(b, "level"), reason);
            case "/api/enable" -> enable(b, op, Boolean.TRUE.equals(b.get("on")));
            case "/api/flatten" -> desk.resolve(str(b, "symbol")).stream().map(i -> cp.flatten(op, i.id(), i.symbol())).toList();
            case "/api/params" -> changeParams(b, op, reason);
            default -> proposal(path, op, role, reason);
        };
    }

    private Object overlay(Map<String, Object> b, String op, int level, String reason) {
        return desk.resolve(str(b, "symbol")).stream().map(i -> desk.control().overlay(op, i.id(), i.symbol(), level, 0, reason)).toList();
    }

    private Object enable(Map<String, Object> b, String op, boolean on) {
        String symbol = str(b, "symbol");
        ControlPlane cp = desk.control();
        if ("ALL".equalsIgnoreCase(symbol)) return List.of(cp.enable(op, EngineCommands.ALL, "ALL", on));
        return desk.resolve(symbol).stream().map(i -> cp.enable(op, i.id(), i.symbol(), on)).toList();
    }

    private Object changeParams(Map<String, Object> b, String op, String reason) {
        if (!(b.get("changes") instanceof Map<?, ?> asked)) throw new IllegalArgumentException("changes must be an object of name: number");
        Map<String, Double> changes = new LinkedHashMap<>();
        for (var e : asked.entrySet()) {
            if (!(e.getValue() instanceof Number n)) throw new IllegalArgumentException(e.getKey() + " must be a number");
            changes.put(String.valueOf(e.getKey()), n.doubleValue());
        }
        List<Object> out = new ArrayList<>();
        for (Desk.Instrument i : desk.resolve(str(b, "symbol"))) {
            if (i.params() == null) throw new IllegalArgumentException(i.symbol() + ": engine has not reported its parameters yet");
            out.add(desk.control().changeParams(op, i.id(), i.symbol(), i.params(), changes, reason));
        }
        return out;
    }

    /** /api/proposals/{id}/approve or /decline */
    private Object proposal(String path, String op, Role role, String reason) {
        String[] p = path.split("/");
        if (p.length != 5 || !"proposals".equals(p[2]) || !p[3].matches("[0-9]{1,15}")) throw new Http(404, "unknown endpoint");
        long id = Long.parseLong(p[3]);
        return switch (p[4]) {
            case "approve" -> approve(id, op, role);
            case "decline" -> decline(id, op, role, reason);
            default -> throw new Http(404, "unknown endpoint");
        };
    }

    private Object approve(long id, String op, Role role) {
        if (!role.canApprove()) {
            desk.audit().record(op, "approve", "proposal " + id, "REFUSED: needs the approver role");
            throw new Http(403, "approving needs the approver role");
        }
        ControlPlane cp = desk.control();
        Desk.Instrument i = desk.instrument(cp.proposalSymbol(id));
        return cp.approve(id, op, i == null ? null : i.params());
    }

    private Object decline(long id, String op, Role role, String reason) {
        ControlPlane cp = desk.control();
        boolean own = cp.proposals().stream().anyMatch(x -> x.id() == id && x.proposer().equals(op));
        if (!role.canApprove() && !(own && role.canTrade())) throw new Http(403, "only an approver or the proposer may decline");
        return cp.decline(id, op, reason);
    }

    private static String str(Map<String, Object> b, String k) {
        Object v = b.get(k);
        if (!(v instanceof String s) || s.isBlank()) throw new IllegalArgumentException(k + " is required");
        return s;
    }

    private static long whole(Map<String, Object> b, String k) {
        double v = num(b, k);
        if (v != Math.rint(v) || Math.abs(v) > 1L << 53) throw new IllegalArgumentException(k + " must be a whole number");
        return (long) v;
    }

    private static double num(Map<String, Object> b, String k) {
        if (!(b.get(k) instanceof Number n)) throw new IllegalArgumentException(k + " must be a number");
        return n.doubleValue();
    }

    private static final Map<String, String> TYPES = Map.of("html", "text/html", "js", "text/javascript", "css", "text/css",
            "svg", "image/svg+xml", "json", "application/json", "ico", "image/x-icon", "png", "image/png");

    private void staticFile(HttpExchange ex) throws IOException {
        if (!"GET".equals(ex.getRequestMethod())) throw new Http(405, "use GET");
        String p = ex.getRequestURI().getPath();
        if (p.equals("/") || p.isEmpty()) p = "/index.html";
        Path f = console.resolve(p.substring(1)).normalize();
        if (!f.startsWith(console.normalize()) || !Files.isRegularFile(f)) {
            if (!Files.isRegularFile(console.resolve("index.html"))) {
                send(ex, 404, "console not built: run npm run build in warm/console", "text/plain");
                return;
            }
            f = console.resolve("index.html");  // single-page app
        }
        String name = f.getFileName().toString();
        String ext = name.substring(name.lastIndexOf('.') + 1);
        byte[] b = Files.readAllBytes(f);
        ex.getResponseHeaders().set("Content-Type", TYPES.getOrDefault(ext, "application/octet-stream"));
        ex.sendResponseHeaders(200, b.length);
        try (OutputStream o = ex.getResponseBody()) { o.write(b); }
    }
}
