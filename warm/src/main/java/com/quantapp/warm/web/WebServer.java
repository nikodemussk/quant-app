package com.quantapp.warm.web;

import com.quantapp.warm.app.WarmApp;
import com.quantapp.warm.control.AuditLog;
import com.quantapp.warm.control.ControlPlane;
import com.sun.net.httpserver.HttpExchange;
import com.sun.net.httpserver.HttpServer;

import java.io.IOException;
import java.io.OutputStream;
import java.net.InetSocketAddress;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.*;
import java.util.concurrent.Executors;

/**
 * The REST and streaming edge of the control plane (JDK HttpServer, no framework). Binds to localhost only:
 * operator identity is a name the console sends, which is fine on one desk PC and not beyond it. Putting
 * this on a network needs real authentication in front (SSO / mTLS) before anything else.
 *
 *   GET  /api/state                       the whole picture, JSON
 *   GET  /api/stream                      the same, pushed as Server-Sent Events whenever it changes
 *   GET  /api/audit                       recent audit entries and whether the hash chain verifies
 *   POST /api/kill      {operator, reason}
 *   POST /api/rearm     {operator, reason}
 *   POST /api/enable    {operator, symbol|"ALL", on}
 *   POST /api/flatten   {operator, symbol|"ALL"}
 *   POST /api/speed     {operator, speed}
 *   POST /api/overlay   {operator, symbol|"ALL", level 0|1|2, reason}   event overlay set by hand
 *   POST /api/params    {operator, symbol|"ALL", changes:{name:value}, reason}
 *   POST /api/proposals/{id}/approve  {operator}
 *   POST /api/proposals/{id}/decline  {operator, reason}
 */
public final class WebServer {
    private final WarmApp app;
    private final HttpServer server;
    private final Path console;

    public WebServer(WarmApp app, int port, Path console) throws IOException {
        this.app = app;
        this.console = console;
        server = HttpServer.create(new InetSocketAddress("127.0.0.1", port), 64);
        server.setExecutor(Executors.newVirtualThreadPerTaskExecutor());
        server.createContext("/api/state", ex -> send(ex, 200, app.stateJson(), "application/json"));
        server.createContext("/api/stream", this::stream);
        server.createContext("/api/audit", this::audit);
        server.createContext("/api/", this::command);
        server.createContext("/", this::staticFile);
    }

    public void start() { server.start(); }

    public void stop() { server.stop(0); }

    private static void send(HttpExchange ex, int code, String body, String type) throws IOException {
        byte[] b = body.getBytes(StandardCharsets.UTF_8);
        ex.getResponseHeaders().set("Content-Type", type + "; charset=utf-8");
        ex.getResponseHeaders().set("Cache-Control", "no-store");
        ex.sendResponseHeaders(code, b.length);
        try (OutputStream o = ex.getResponseBody()) { o.write(b); }
    }

    private void stream(HttpExchange ex) throws IOException {
        ex.getResponseHeaders().set("Content-Type", "text/event-stream");
        ex.getResponseHeaders().set("Cache-Control", "no-store");
        ex.sendResponseHeaders(200, 0);
        long seen = -1;
        try (OutputStream o = ex.getResponseBody()) {
            long lastBeat = System.currentTimeMillis();
            while (true) {
                long v = app.stateVersion();
                if (v != seen) {
                    seen = v;
                    o.write(("data: " + app.stateJson() + "\n\n").getBytes(StandardCharsets.UTF_8));
                    o.flush();
                } else if (System.currentTimeMillis() - lastBeat > 10_000) {
                    o.write(": keep-alive\n\n".getBytes(StandardCharsets.UTF_8));
                    o.flush();
                    lastBeat = System.currentTimeMillis();
                }
                Thread.sleep(150);
            }
        } catch (IOException | InterruptedException e) {
            // client went away
        }
    }

    private void audit(HttpExchange ex) throws IOException {
        AuditLog a = app.audit();
        String verdict = AuditLog.verify(a.path());
        List<AuditLog.Entry> r = a.recent();
        Collections.reverse(r);
        send(ex, 200, Json.object("intact", verdict == null, "problem", verdict, "file", a.path().toAbsolutePath().toString(),
                "entries", r), "application/json");
    }

    private void command(HttpExchange ex) throws IOException {
        if (!"POST".equals(ex.getRequestMethod())) { send(ex, 405, Json.object("ok", false, "error", "use POST"), "application/json"); return; }
        String path = ex.getRequestURI().getPath();
        Map<String, Object> body;
        try {
            body = Json.parseObject(new String(ex.getRequestBody().readAllBytes(), StandardCharsets.UTF_8));
        } catch (IllegalArgumentException e) {
            send(ex, 400, Json.object("ok", false, "error", e.getMessage()), "application/json");
            return;
        }
        String op = (String) body.get("operator");
        try {
            Object result = app.onLoop(() -> dispatch(path, body, op));
            send(ex, 200, Json.object("ok", true, "result", result), "application/json");
        } catch (IllegalArgumentException e) {
            send(ex, 400, Json.object("ok", false, "error", e.getMessage()), "application/json");
        } catch (Exception e) {
            send(ex, 500, Json.object("ok", false, "error", String.valueOf(e)), "application/json");
        }
    }

    private Object dispatch(String path, Map<String, Object> b, String op) {
        ControlPlane cp = app.control();
        String reason = (String) b.get("reason");
        switch (path) {
            case "/api/kill": return cp.kill(op, reason);
            case "/api/rearm": return cp.rearm(op, reason);
            case "/api/speed": return cp.speed(op, num(b, "speed"));
            case "/api/overlay": {
                int level = (int) num(b, "level");
                List<Object> out = new ArrayList<>();
                for (int id : app.resolve(str(b, "symbol"))) out.add(cp.overlay(op, id, app.view(id).info.symbol(), level, 0, reason));
                return out;
            }
            case "/api/enable": {
                boolean on = Boolean.TRUE.equals(b.get("on"));
                List<Object> out = new ArrayList<>();
                String s = str(b, "symbol");
                if ("ALL".equalsIgnoreCase(s)) out.add(cp.enable(op, 0xFFFF, "ALL", on));
                else for (int id : app.resolve(s)) out.add(cp.enable(op, id, app.view(id).info.symbol(), on));
                return out;
            }
            case "/api/flatten": {
                List<Object> out = new ArrayList<>();
                for (int id : app.resolve(str(b, "symbol"))) out.add(cp.flatten(op, id, app.view(id).info.symbol()));
                return out;
            }
            case "/api/params": {
                Object ch = b.get("changes");
                if (!(ch instanceof Map<?, ?> m)) throw new IllegalArgumentException("changes must be an object of name: number");
                Map<String, Double> changes = new LinkedHashMap<>();
                for (var e : m.entrySet()) {
                    if (!(e.getValue() instanceof Number n)) throw new IllegalArgumentException(e.getKey() + " must be a number");
                    changes.put(String.valueOf(e.getKey()), n.doubleValue());
                }
                List<Object> out = new ArrayList<>();
                for (int id : app.resolve(str(b, "symbol"))) {
                    WarmApp.SymbolView v = app.view(id);
                    if (v.params == null) throw new IllegalArgumentException(v.info.symbol() + ": engine has not reported its parameters yet");
                    out.add(cp.changeParams(op, id, v.info.symbol(), v.params, changes, reason));
                }
                return out;
            }
            default: {
                String[] p = path.split("/");  // /api/proposals/{id}/{verb}
                if (p.length == 5 && "proposals".equals(p[2])) {
                    long id = Long.parseLong(p[3]);
                    if ("approve".equals(p[4])) return cp.approve(id, op);
                    if ("decline".equals(p[4])) return cp.decline(id, op, reason);
                }
                throw new IllegalArgumentException("unknown endpoint " + path);
            }
        }
    }

    private static String str(Map<String, Object> b, String k) {
        Object v = b.get(k);
        if (!(v instanceof String s) || s.isBlank()) throw new IllegalArgumentException(k + " is required");
        return s;
    }

    private static double num(Map<String, Object> b, String k) {
        if (!(b.get(k) instanceof Number n)) throw new IllegalArgumentException(k + " must be a number");
        return n.doubleValue();
    }

    private static final Map<String, String> TYPES = Map.of("html", "text/html", "js", "text/javascript", "css", "text/css",
            "svg", "image/svg+xml", "json", "application/json", "ico", "image/x-icon", "png", "image/png");

    private void staticFile(HttpExchange ex) throws IOException {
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
