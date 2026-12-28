package com.quantapp.warm.app;

import com.quantapp.warm.control.AuditLog;
import com.quantapp.warm.control.ControlPlane;
import com.quantapp.warm.ingest.*;
import com.quantapp.warm.ipc.MappedRing;
import com.quantapp.warm.ipc.Wire;
import com.quantapp.warm.model.Model;
import com.quantapp.warm.model.Model.*;
import com.quantapp.warm.position.PositionKeeper;
import com.quantapp.warm.refdata.ReferenceData;
import com.quantapp.warm.risk.RiskAggregator;
import com.quantapp.warm.tickstore.TickStore;
import com.quantapp.warm.web.Json;
import com.quantapp.warm.web.WebServer;

import java.nio.file.Path;
import java.time.*;
import java.util.*;
import java.util.concurrent.*;
import java.util.concurrent.locks.LockSupport;
import java.util.function.Supplier;

/**
 * The warm path: one event-loop thread owns all state (single-writer, no locks). It drains the engine's
 * telemetry ring, feeds the bounded contexts (reference data, positions, aggregate risk, tick store), runs
 * commands that the web threads hand it through a queue, and publishes an immutable JSON view of the world
 * ten times a second for the console.
 */
public final class WarmApp implements AutoCloseable {
    public static final class SymbolView {
        public SymbolInfo info;
        public ReferenceData.Instrument instrument;
        public Snapshot snap;
        public Params params;
        public long lastStoredSecond = -1;
    }

    private final MappedRing telemetry;
    private final MappedRing control;
    private final ControlPlane controlPlane;
    private final AuditLog audit;
    private final ReferenceData refData;
    private final PositionKeeper positions;
    private final RiskAggregator risk;
    private final TickStore tickStore;
    private final ZonedDateTime sessionMidnight;

    private final Map<Integer, SymbolView> symbols = new TreeMap<>();
    private final ArrayDeque<Map<String, Object>> events = new ArrayDeque<>();
    private final ArrayDeque<Map<String, Object>> fills = new ArrayDeque<>();
    private Heartbeat heartbeat;
    private boolean riskKillSent;
    private boolean engineKilled;
    private final ConcurrentLinkedQueue<FutureTask<?>> inbox = new ConcurrentLinkedQueue<>();
    private volatile String stateJson = "{}";
    private volatile long stateVersion;
    private volatile boolean running = true;
    private long telemetryRecords;
    // Information layer (optional). actMode: "replay" = only the replay calendar acts, on the replayed clock;
    // "live" = every source acts, on the wall clock; "off" = events are shown but nothing acts.
    private IngestService ingest;
    private EventRules rules = new EventRules(0);
    private String actMode = "off";
    private volatile long replayNowMs;
    private final ArrayDeque<Map<String, Object>> info = new ArrayDeque<>();
    public static final String REPLAY_SOURCE = "replay-calendar";

    public void attachIngest(IngestService ingest, EventRules rules, String actMode) {
        this.ingest = ingest;
        this.rules = rules;
        this.actMode = actMode;
    }

    /** The replayed day's clock as epoch ms (0 until the engine reports). Read by the replay calendar. */
    public long replayNowMs() { return replayNowMs; }

    private void ingestTick() {
        if (heartbeat != null) replayNowMs = epochNs(heartbeat.ts()) / 1_000_000L;
        if (ingest == null) return;
        boolean replay = "replay".equals(actMode), live = "live".equals(actMode);
        long now = replay ? replayNowMs : System.currentTimeMillis();
        for (InfoEvent e : ingest.drain()) {
            boolean acts = now > 0 && (live || (replay && REPLAY_SOURCE.equals(e.source())));
            if (acts) rules.onEvent(e, now);
            Map<String, Object> m = new LinkedHashMap<>();
            m.put("publishedMs", e.publishedMs());
            m.put("seenMs", e.seenMs());
            m.put("source", e.source());
            m.put("kind", e.kind().name());
            m.put("symbol", e.marketWide() ? "ALL" : e.symbol());
            m.put("headline", e.headline());
            m.put("url", e.url());
            m.put("sentiment", e.sentiment());
            m.put("material", e.material());
            m.put("acts", acts);
            push(info, 150, m);
            tickStore.event(e.marketWide() ? "ALL" : e.symbol(), (e.publishedMs() > 0 ? e.publishedMs() : e.seenMs()) * 1_000_000L,
                    "info_" + e.kind().name().toLowerCase(), e.source() + ": " + e.headline());
        }
        if (now <= 0 || "off".equals(actMode)) return;
        List<String> names = new ArrayList<>();
        Map<String, Integer> ids = new HashMap<>();
        for (var en : symbols.entrySet()) if (en.getValue().info != null) { names.add(en.getValue().info.symbol()); ids.put(en.getValue().info.symbol(), en.getKey()); }
        for (EventRules.Change c : rules.changes(names, now)) {
            controlPlane.overlay(ControlPlane.EVENTS, ids.get(c.symbol()), c.symbol(), c.level(), c.bias(), c.reason());
            addEvent(heartbeat == null ? 0 : heartbeat.ts(), c.symbol(), "overlay",
                    (c.level() == 2 ? "paused: " : c.level() == 1 ? "caution: " : "back to normal: ") + c.reason());
        }
    }

    public WarmApp(MappedRing telemetry, MappedRing control, AuditLog audit, ReferenceData refData, PositionKeeper positions,
                   RiskAggregator risk, TickStore tickStore, LocalDate sessionDate) {
        this.telemetry = telemetry;
        this.control = control;
        this.audit = audit;
        this.controlPlane = new ControlPlane(control, audit);
        this.refData = refData;
        this.positions = positions;
        this.risk = risk;
        this.tickStore = tickStore;
        this.sessionMidnight = sessionDate.atStartOfDay(ZoneId.of("America/New_York"));
    }

    // ---- event loop ---------------------------------------------------------------------------------
    public void run() {
        long lastPublish = 0, lastFlush = 0, engineGeneration = -1;
        telemetry.skipBacklog();  // meant for a previous warm path; the engine resends its state after CMD_HELLO
        while (running) {
            control.beat();  // the engine's watchdog: this loop is alive
            long g = control.generation();
            if (g != engineGeneration && control.write(Wire.CMD_HELLO, Wire.simple(0))) engineGeneration = g;
            int n = telemetry.read(this::onRecord, 4096);
            telemetryRecords += n;
            FutureTask<?> t;
            int cmds = 0;
            while ((t = inbox.poll()) != null) { t.run(); cmds++; }
            long now = System.nanoTime();
            if (now - lastPublish > 100_000_000L) { ingestTick(); publishState(); lastPublish = now; }
            if (now - lastFlush > 1_000_000_000L) {
                try {
                    if (tickStore instanceof TickStore.FileStore f) f.flush();
                    else if (tickStore instanceof TickStore.QuestDbStore q) q.flush();
                } catch (Exception e) { /* reported through describe() */ }
                lastFlush = now;
            }
            if (n == 0 && cmds == 0) LockSupport.parkNanos(200_000);
        }
    }

    /** Runs f on the event loop and waits for its result (web threads call this). */
    public <T> T onLoop(Supplier<T> f) throws Exception {
        FutureTask<T> task = new FutureTask<>(f::get);
        inbox.add(task);
        try {
            return task.get(5, TimeUnit.SECONDS);
        } catch (ExecutionException e) {
            if (e.getCause() instanceof Exception x) throw x;
            throw e;
        }
    }

    private long epochNs(long exchangeNs) {
        return sessionMidnight.toInstant().toEpochMilli() * 1_000_000L + exchangeNs;
    }

    private String sym(int id) {
        SymbolView v = symbols.get(id);
        return v == null || v.info == null ? "#" + id : v.info.symbol();
    }

    private void onRecord(int type, java.nio.ByteBuffer b) {
        switch (type) {
            case Wire.SYMBOL_INFO -> {
                SymbolInfo si = Wire.symbolInfo(b);
                SymbolView v = symbols.computeIfAbsent(si.symId(), k -> new SymbolView());
                v.info = si;
                v.instrument = refData.onSymbol(si);
            }
            case Wire.PARAMS -> {
                ParamsEcho p = Wire.params(b);
                symbols.computeIfAbsent(p.symId(), k -> new SymbolView()).params = p.params();
            }
            case Wire.SNAPSHOT -> onSnapshot(Wire.snapshot(b));
            case Wire.FILL -> {
                Fill f = Wire.fill(b);
                positions.onFill(f);
                if (!Wire.resent(b)) tickStore.fill(sym(f.symId()), epochNs(f.ts()), f.buy(), f.taker(), f.price() / Model.PRICE_SCALE, f.qty(), f.positionAfter());
                push(fills, 200, Map.of("ts", clock(f.ts()), "symbol", sym(f.symId()), "side", f.buy() ? "buy" : "sell",
                        "liquidity", f.taker() ? "take" : "make", "price", f.price() / Model.PRICE_SCALE, "qty", f.qty(),
                        "position", f.positionAfter()));
            }
            case Wire.EVENT -> {
                EngineEvent e = Wire.event(b);
                addEvent(e.ts(), sym(e.symId()), e.kind() == null ? "event" : e.kind().name().toLowerCase(), e.describe());
                tickStore.event(sym(e.symId()), epochNs(e.ts()), e.kind() == null ? "event" : e.kind().name().toLowerCase(), e.describe());
            }
            case Wire.RESYNC -> { positions.reset(); fills.clear(); }
            case Wire.HEARTBEAT -> heartbeat = Wire.heartbeat(b);
            case Wire.COMMAND_ACK -> {
                CommandAck a = Wire.ack(b);
                controlPlane.onAck(a);
                if (!a.ok()) addEvent(a.ts(), "-", "rejected", "engine rejected command " + a.cmdSeq() + ": " + a.reason());
            }
            default -> { }
        }
    }

    private void onSnapshot(Snapshot s) {
        SymbolView v = symbols.computeIfAbsent(s.symId(), k -> new SymbolView());
        v.snap = s;
        positions.reconcile(s).ifPresent(br -> addEvent(s.ts(), sym(s.symId()), "break",
                String.format("reconciliation break on %s: warm %.2f vs engine %.2f", br.what(), br.warm(), br.engine())));
        boolean anyKilled = symbols.values().stream().anyMatch(x -> x.snap != null && x.snap.has(Snapshot.KILLED));
        if (engineKilled && !anyKilled) { riskKillSent = false; risk.resetPeak(); }
        engineKilled = anyKilled;
        String breach = risk.onSnapshot(s);
        if (breach != null && !riskKillSent && !anyKilled) {
            riskKillSent = true;
            controlPlane.kill(ControlPlane.SYSTEM, "aggregate risk: " + breach);
            addEvent(s.ts(), "FIRM", "risk", "aggregate risk limit breached, kill switch requested: " + breach);
        }
        long second = s.ts() / 1_000_000_000L;
        if (second != v.lastStoredSecond && s.bidPx() > 0) {
            v.lastStoredSecond = second;
            tickStore.quote(sym(s.symId()), epochNs(s.ts()), s.bidPx() / Model.PRICE_SCALE, s.bidQty(), s.askPx() / Model.PRICE_SCALE,
                    s.askQty(), s.ourBidPx() / Model.PRICE_SCALE, s.ourAskPx() / Model.PRICE_SCALE, s.position(), s.netPnlUsd());
        }
    }

    private void addEvent(long ts, String symbol, String kind, String text) {
        push(events, 300, Map.of("wallMs", System.currentTimeMillis(), "ts", clock(ts), "symbol", symbol, "kind", kind, "text", text));
    }

    private static void push(ArrayDeque<Map<String, Object>> q, int max, Map<String, Object> m) {
        q.addFirst(m);
        while (q.size() > max) q.pollLast();
    }

    static String clock(long exchangeNs) {
        long ms = exchangeNs / 1_000_000L;
        return String.format("%02d:%02d:%02d.%03d", ms / 3_600_000, ms / 60_000 % 60, ms / 1000 % 60, ms % 1000);
    }

    // ---- state for the console --------------------------------------------------------------------
    private void publishState() {
        long beat = telemetry.producerHeartbeatNs();
        boolean connected = beat > 0 && System.currentTimeMillis() * 1_000_000L - beat < 3_000_000_000L;
        List<Object> syms = new ArrayList<>();
        for (var e : symbols.entrySet()) {
            SymbolView v = e.getValue();
            if (v.info == null) continue;
            Snapshot s = v.snap;
            Map<String, Object> m = new LinkedHashMap<>();
            m.put("id", e.getKey());
            m.put("symbol", v.info.symbol());
            m.put("name", v.instrument == null ? v.info.symbol() : v.instrument.name());
            m.put("venue", v.instrument == null ? "" : v.instrument.venue());
            m.put("tick", v.info.tick() / Model.PRICE_SCALE);
            m.put("lot", v.info.lot());
            if (s != null) {
                m.put("ts", clock(s.ts()));
                m.put("operatorOn", s.has(Snapshot.OPERATOR_ON));
                m.put("inSession", s.has(Snapshot.IN_SESSION));
                m.put("quoting", s.has(Snapshot.QUOTING));
                m.put("killed", s.has(Snapshot.KILLED));
                m.put("feedOk", s.has(Snapshot.FEED_OK));
                m.put("sessionOver", s.has(Snapshot.SESSION_OVER));
                m.put("overlay", s.has(Snapshot.EVENT_PAUSE) ? 2 : s.has(Snapshot.CAUTION) ? 1 : 0);
                m.put("working", s.working());
                m.put("bid", s.bidPx() / Model.PRICE_SCALE);
                m.put("bidQty", s.bidQty());
                m.put("ask", s.askPx() / Model.PRICE_SCALE);
                m.put("askQty", s.askQty());
                m.put("ourBid", s.ourBidPx() / Model.PRICE_SCALE);
                m.put("ourBidQty", s.ourBidQty());
                m.put("ourAsk", s.ourAskPx() / Model.PRICE_SCALE);
                m.put("ourAskQty", s.ourAskQty());
                m.put("position", s.position());
                m.put("pnl", s.netPnlUsd());
                m.put("fees", s.feesUsd());
                m.put("fair", s.fairPx() / Model.PRICE_SCALE);
                m.put("ordersSent", s.ordersSent());
                m.put("cancels", s.cancelsSent());
                m.put("replaces", s.replacesSent());
                m.put("riskRejects", s.riskRejects());
                m.put("fills", s.fills());
                m.put("makerShares", s.makerShares());
                m.put("takerShares", s.takerShares());
                PositionKeeper.Book b = positions.book(e.getKey());
                m.put("warmPosition", b.position);
                m.put("warmPnl", b.netPnlUsd());
                // Same rule as the reconciler: compare only when both sides have seen the same fills.
                m.put("reconciled", b.fills != s.fills() ? "pending"
                        : b.position == s.position() && Math.abs(b.netPnlUsd() - s.netPnlUsd()) <= 0.01 + 1e-6 * Math.abs(s.netPnlUsd()) ? "agree" : "break");
            }
            if (v.params != null) m.put("params", v.params);
            syms.add(m);
        }
        Map<String, Object> eng = new LinkedHashMap<>();
        eng.put("connected", connected);
        if (heartbeat != null) {
            eng.put("clock", clock(heartbeat.ts()));
            eng.put("speed", heartbeat.speed());
            eng.put("progress", heartbeat.progress());
            eng.put("messages", heartbeat.messages());
            eng.put("done", heartbeat.done());
        }
        eng.put("killed", engineKilled);
        eng.put("telemetryRecords", telemetryRecords);
        eng.put("controlDropped", control.dropped());
        List<Object> props = new ArrayList<>(controlPlane.proposals());
        Collections.reverse(props);
        List<Object> cmds = new ArrayList<>(controlPlane.commands());
        Collections.reverse(cmds);
        if (cmds.size() > 50) cmds = cmds.subList(0, 50);
        Map<String, Object> st = new LinkedHashMap<>();
        st.put("version", ++stateVersion);
        st.put("engine", eng);
        st.put("symbols", syms);
        st.put("risk", Map.of("status", risk.status(), "limits", risk.limits()));
        st.put("reconciliation", Map.of("checks", positions.reconciliations(), "breaks", positions.breaks().size()));
        st.put("proposals", props);
        st.put("commands", cmds);
        st.put("events", new ArrayList<>(events));
        st.put("fills", new ArrayList<>(fills));
        st.put("tickStore", tickStore.describe());
        Map<String, Object> inf = new LinkedHashMap<>();
        inf.put("enabled", ingest != null);
        inf.put("actMode", actMode);
        inf.put("events", new ArrayList<>(info));
        long clk = "replay".equals(actMode) ? replayNowMs : System.currentTimeMillis();
        inf.put("clockMs", clk);
        inf.put("windows", new ArrayList<>(rules.open(clk)));
        List<Object> src = new ArrayList<>();
        if (ingest != null)
            for (Source so : ingest.sources()) {
                IngestService.Status x = ingest.status().get(so.name());
                src.add(Map.of("name", so.name(), "everySeconds", so.intervalSeconds(), "lastOkMs", x.lastOkMs, "polls", x.polls,
                        "events", x.events, "errors", x.errors, "lastError", x.lastError));
            }
        inf.put("sources", src);
        st.put("info", inf);
        st.put("refDataWarnings", refData.warnings());
        stateJson = Json.write(st);
    }

    public String stateJson() { return stateJson; }
    public long stateVersion() { return stateVersion; }
    public ControlPlane control() { return controlPlane; }
    public AuditLog audit() { return audit; }

    /** Resolves "ALL" or a symbol name to engine ids (on the loop thread). */
    public List<Integer> resolve(String symbol) {
        List<Integer> ids = new ArrayList<>();
        for (var e : symbols.entrySet())
            if (e.getValue().info != null && ("ALL".equalsIgnoreCase(symbol) || e.getValue().info.symbol().equalsIgnoreCase(symbol))) ids.add(e.getKey());
        if (ids.isEmpty()) throw new IllegalArgumentException("unknown symbol " + symbol);
        return ids;
    }

    public SymbolView view(int id) { return symbols.get(id); }

    public void stop() { running = false; }

    @Override
    public void close() throws java.io.IOException {
        running = false;
        if (ingest != null) ingest.close();
        tickStore.close();
        audit.close();
        telemetry.close();
        control.close();
    }

    // ---- main ---------------------------------------------------------------------------------------
    public static void main(String[] args) throws Exception {
        Map<String, String> a = new HashMap<>();
        for (int i = 0; i + 1 < args.length; i += 2) a.put(args[i], args[i + 1]);
        Path run = Path.of(a.getOrDefault("--run-dir", "run"));
        int port = Integer.parseInt(a.getOrDefault("--port", "8080"));
        Path console = Path.of(a.getOrDefault("--console", "warm/console-dist"));
        LocalDate date = LocalDate.parse(a.getOrDefault("--session-date", "2019-01-30"));
        RiskAggregator.Limits limits = new RiskAggregator.Limits(
                Double.parseDouble(a.getOrDefault("--max-gross-usd", "8000000")),
                Double.parseDouble(a.getOrDefault("--max-net-usd", "3000000")),
                Double.parseDouble(a.getOrDefault("--max-drawdown-usd", "7500")),
                Double.parseDouble(a.getOrDefault("--max-rejects-per-min", "600")));

        System.out.println("warm path: waiting for the engine's rings in " + run.toAbsolutePath());
        MappedRing tel = MappedRing.open(run.resolve("telemetry.ring"), 60_000);
        MappedRing ctl = MappedRing.open(run.resolve("control.ring"), 10_000);
        AuditLog audit = new AuditLog(Path.of(a.getOrDefault("--audit", run.resolve("audit.log").toString())));
        ReferenceData ref = ReferenceData.load(Path.of(a.getOrDefault("--instruments", "warm/config/instruments.csv")));
        PositionKeeper pos = new PositionKeeper(Double.parseDouble(a.getOrDefault("--maker-fee", "-0.0020")),
                Double.parseDouble(a.getOrDefault("--taker-fee", "0.0030")), Double.parseDouble(a.getOrDefault("--sec-fee-per-million", "20.60")),
                Double.parseDouble(a.getOrDefault("--taf-per-share", "0.000195")));
        TickStore.FileStore files = new TickStore.FileStore(Path.of(a.getOrDefault("--tickstore-dir", "data/tickstore")));
        TickStore store = "questdb".equals(a.getOrDefault("--tickstore", "file"))
                ? new TickStore.QuestDbStore(a.getOrDefault("--questdb-host", "localhost"), Integer.parseInt(a.getOrDefault("--questdb-port", "9009")), files)
                : files;
        WarmApp app = new WarmApp(tel, ctl, audit, ref, pos, new RiskAggregator(limits), store, date);
        String ingestMode = a.getOrDefault("--ingest", "on"), act = a.getOrDefault("--ingest-act", "replay");
        if (!"off".equals(ingestMode)) {
            IngestService svc = new IngestService(IngestSetup.sources(a, app::replayNowMs, !"replay-only".equals(ingestMode)),
                    Path.of(a.getOrDefault("--events-dir", "data/events")));
            app.attachIngest(svc, new EventRules(Double.parseDouble(a.getOrDefault("--news-bias-ticks", "0"))), act);
            svc.start();
            System.out.println("warm path: information layer on, " + svc.sources().size() + " sources, acting mode: " + act);
        }
        audit.record("system", "start", "warm path on port " + port + ", tick store: " + store.describe(), "ok");
        WebServer web = new WebServer(app, port, console);
        web.start();
        System.out.println("warm path: console at http://localhost:" + port + "  (tick store: " + store.describe() + ")");
        Runtime.getRuntime().addShutdownHook(new Thread(() -> {
            app.stop();
            web.stop();
        }));
        Thread loop = new Thread(app::run, "warm-loop");
        loop.start();
        loop.join();
        app.close();
    }
}
