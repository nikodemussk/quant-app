package com.quantapp.warm.app;

import com.quantapp.warm.alert.*;
import com.quantapp.warm.control.AuditLog;
import com.quantapp.warm.control.ControlPlane;
import com.quantapp.warm.ingest.*;
import com.quantapp.warm.ipc.MappedRing;
import com.quantapp.warm.ipc.RingCommands;
import com.quantapp.warm.ipc.Wire;
import com.quantapp.warm.model.Model;
import com.quantapp.warm.model.Model.*;
import com.quantapp.warm.position.PositionKeeper;
import com.quantapp.warm.refdata.ReferenceData;
import com.quantapp.warm.report.DailyReport;
import com.quantapp.warm.report.SessionStats;
import com.quantapp.warm.risk.RiskAggregator;
import com.quantapp.warm.session.SessionRecorder;
import com.quantapp.warm.tickstore.TickStore;
import com.quantapp.warm.json.Json;
import com.quantapp.warm.web.Desk;

import java.time.*;
import java.util.*;
import java.util.concurrent.*;
import java.util.concurrent.locks.LockSupport;
import java.util.function.Supplier;

import static com.quantapp.warm.app.ConsoleView.clock;

/**
 * The warm path: one event-loop thread owns all state (single-writer, no locks). It drains the engine's
 * telemetry ring, feeds the bounded contexts (reference data, positions, aggregate risk, tick store), runs
 * commands that the web threads hand it through a queue, and publishes an immutable JSON view of the world
 * ten times a second for the console.
 */
public final class WarmApp implements Desk, AutoCloseable {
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

    // Alerts, recording and the daily report. All optional: the defaults do nothing.
    private AlertService alerts = AlertService.off();
    private SessionRecorder recorder;
    private final SessionStats stats = new SessionStats();
    private final ConcurrentLinkedQueue<AuditLog.Entry> audited = new ConcurrentLinkedQueue<>();
    private final LocalDate sessionDate;
    private boolean wasConnected, finalReportWritten;

    public void attachAlerts(AlertService a) { alerts = a; }

    public void attachRecorder(SessionRecorder r) { recorder = r; }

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
        long now = "replay".equals(actMode) ? replayNowMs : System.currentTimeMillis();
        for (InfoEvent e : ingest.drain()) {
            boolean acts = now > 0 && acts(e);
            if (acts) rules.onEvent(e, now);
            tickStore.event(e.marketWide() ? "ALL" : e.symbol(), (e.publishedMs() > 0 ? e.publishedMs() : e.seenMs()) * 1_000_000L,
                    "info_" + e.kind().name().toLowerCase(), e.source() + ": " + e.archivable().headline());
            // Social posts are too many for the list of recent news; a burst of them shows as an overlay.
            if (e.kind() != InfoEvent.Kind.SOCIAL) push(info, 150, ConsoleView.news(e, acts));
        }
        if (now > 0 && !"off".equals(actMode)) applyOverlays(now);
    }

    private boolean acts(InfoEvent e) {
        return "live".equals(actMode) || ("replay".equals(actMode) && REPLAY_SOURCE.equals(e.source()));
    }

    private void applyOverlays(long nowMs) {
        Map<String, Integer> ids = new LinkedHashMap<>();
        for (var en : symbols.entrySet()) if (en.getValue().announced()) ids.put(en.getValue().info.symbol(), en.getKey());
        for (EventRules.Change c : rules.changes(ids.keySet(), nowMs)) {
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
        this.controlPlane = new ControlPlane(new RingCommands(control), audit);
        this.refData = refData;
        this.positions = positions;
        this.risk = risk;
        this.tickStore = tickStore;
        this.sessionDate = sessionDate;
        audit.onEntry(audited::add);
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
                watch();
                lastFlush = now;
            }
            if (n == 0 && cmds == 0) LockSupport.parkNanos(200_000);
        }
    }

    /** Runs f on the event loop and waits for its result (web threads call this). */
    @Override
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
            case Wire.FILL -> onFill(Wire.fill(b), Wire.resent(b));
            case Wire.EVENT -> onEngineEvent(Wire.event(b));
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

    private void onFill(Fill f, boolean resent) {
        positions.onFill(f);
        if (!resent) {  // a resync resends the day's fills to rebuild positions; everything below counts each fill once
            stats.onFill(f);
            if (recorder != null)
                recorder.log(f.ts(), "fill", sym(f.symId()), Map.of("side", f.buy() ? "buy" : "sell", "liquidity", f.taker() ? "take" : "make",
                        "price", f.price() / Model.PRICE_SCALE, "qty", f.qty(), "position", f.positionAfter()));
            tickStore.fill(sym(f.symId()), epochNs(f.ts()), f.buy(), f.taker(), f.price() / Model.PRICE_SCALE, f.qty(), f.positionAfter());
        }
        push(fills, 200, Map.of("ts", clock(f.ts()), "symbol", sym(f.symId()), "side", f.buy() ? "buy" : "sell",
                "liquidity", f.taker() ? "take" : "make", "price", f.price() / Model.PRICE_SCALE, "qty", f.qty(),
                "position", f.positionAfter()));
    }

    private void onEngineEvent(EngineEvent e) {
        String kind = e.kind() == null ? "event" : e.kind().name().toLowerCase();
        if (e.kind() == JournalKind.FEED_GAP)
            alerts.raise(Alert.WARNING, "feed_gap", "feed:" + e.symId(), "Feed gap on " + sym(e.symId()), "Quotes pulled until the book is recovered.");
        if (e.kind() == JournalKind.FEED_RECOVERED) alerts.clear("feed:" + e.symId());
        addEvent(e.ts(), sym(e.symId()), kind, e.describe());
        tickStore.event(sym(e.symId()), epochNs(e.ts()), kind, e.describe());
    }

    private void onSnapshot(Snapshot s) {
        SymbolView v = symbols.computeIfAbsent(s.symId(), k -> new SymbolView());
        v.snap = s;
        positions.reconcile(s).ifPresent(br -> {
            String text = String.format("reconciliation break on %s: warm %.2f vs engine %.2f", br.what(), br.warm(), br.engine());
            addEvent(s.ts(), sym(s.symId()), "break", text);
            alerts.raise(Alert.CRITICAL, "reconciliation", "break:" + s.symId(), "Reconciliation break on " + sym(s.symId()), text);
        });
        boolean anyKilled = symbols.values().stream().anyMatch(x -> x.snap != null && x.snap.has(Snapshot.KILLED));
        if (engineKilled && !anyKilled) { riskKillSent = false; risk.resetPeak(); }
        if (anyKilled && !engineKilled)
            alerts.raise(Alert.CRITICAL, "kill_switch", "kill", "Kill switch tripped", "Every quote is pulled. A person must re-arm it.");
        if (!anyKilled && engineKilled) alerts.clear("kill");
        engineKilled = anyKilled;
        watchFlatten(v, s);
        String breach = risk.onSnapshot(s);
        stats.onSnapshot(s, risk.status());
        if (recorder != null) recorder.snapshot(sym(s.symId()), s, v.params);
        if (breach != null) alerts.raise(Alert.CRITICAL, "limit_breach", "breach", "Firm risk limit breached", breach);
        if (breach != null && !riskKillSent && !anyKilled) {
            riskKillSent = controlPlane.kill(ControlPlane.SYSTEM, "aggregate risk: " + breach).status() != ControlPlane.Status.FAILED;
            addEvent(s.ts(), "FIRM", "risk", "aggregate risk limit breached, kill switch requested: " + breach);
        }
        long second = s.ts() / 1_000_000_000L;
        if (second != v.lastStoredSecond && s.bidPx() > 0) {
            v.lastStoredSecond = second;
            tickStore.quote(sym(s.symId()), epochNs(s.ts()), s.bidPx() / Model.PRICE_SCALE, s.bidQty(), s.askPx() / Model.PRICE_SCALE,
                    s.askQty(), s.ourBidPx() / Model.PRICE_SCALE, s.ourAskPx() / Model.PRICE_SCALE, s.position(), s.netPnlUsd());
        }
    }

    /** A flatten waits for the exchange to confirm that our quotes are gone; if that does not come, a person must know. */
    private void watchFlatten(SymbolView v, Snapshot s) {
        String key = "flatten:" + s.symId();
        long now = System.nanoTime();
        if (s.has(Snapshot.FLATTENING)) {
            if (v.flattenSince == 0) v.flattenSince = now;
            if (now - v.flattenSince > 5_000_000_000L)
                alerts.raise(Alert.CRITICAL, "flatten", key, "Flatten of " + sym(s.symId()) + " is not done", s.position()
                        + " left after 5 seconds: no cancel confirmation from the exchange, or nobody to trade with.");
        } else if (v.flattenSince != 0) {
            v.flattenSince = 0;
            if (s.position() == 0) alerts.clear(key);
            else alerts.raise(Alert.CRITICAL, "flatten", key, "Flatten of " + sym(s.symId()) + " ended early", s.position() + " left.");
        }
    }

    private void addEvent(long ts, String symbol, String kind, String text) {
        stats.onEvent(kind);
        if (recorder != null) recorder.log(ts, "event", "FIRM".equals(symbol) || "-".equals(symbol) ? "*" : symbol, Map.of("kind", kind, "text", text));
        push(events, 300, Map.of("wallMs", System.currentTimeMillis(), "ts", clock(ts), "symbol", symbol, "kind", kind, "text", text));
    }

    /** Once a second: connection, limits close to full, new audit entries, flushing, and the report when the day ends. */
    private void watch() {
        boolean connected = connected();
        boolean over = heartbeat != null && heartbeat.done();
        if (wasConnected && !connected && !over) {
            addEvent(heartbeat == null ? 0 : heartbeat.ts(), "FIRM", "disconnect", "the engine stopped reporting");
            alerts.raise(Alert.CRITICAL, "engine_disconnect", "engine", "Engine not responding", "No telemetry for 3 seconds; its orders may still be live.");
        }
        if (connected && !wasConnected) alerts.clear("engine");
        wasConnected = connected;
        for (Map<String, Object> u : SessionReport.currentLimits(risk)) {
            double used = (Double) u.get("used");
            if (used >= 0.8 && used <= 1)
                alerts.raise(Alert.WARNING, "limit_warning", "near:" + u.get("limit"), "Close to a firm limit",
                        String.format("%s is at %.0f%% of its limit.", u.get("limit"), 100 * used));
        }
        AuditLog.Entry e;
        while ((e = audited.poll()) != null)
            if (recorder != null)
                recorder.log(heartbeat == null ? 0 : heartbeat.ts(), "audit", "*", Map.of("operator", e.operator(), "action", e.action(),
                        "detail", e.detail() == null ? "" : e.detail(), "outcome", e.outcome()));
        if (over && !finalReportWritten) { finalReportWritten = true; writeReport(true); }
        if (recorder != null) recorder.flush();
    }

    /** The daily report as data (on the loop thread). */
    @Override
    public Map<String, Object> report(boolean isFinal) {
        Map<String, Object> r = new LinkedHashMap<>();
        r.put("sessionDate", sessionDate.toString());
        r.put("sessionId", recorder == null ? null : recorder.id());
        r.put("generatedUtc", Instant.now().toString());
        r.put("clock", heartbeat == null ? "–" : clock(heartbeat.ts()));
        r.put("final", isFinal);
        r.put("total", SessionReport.total(symbols, positions));
        r.put("symbols", SessionReport.symbols(symbols, positions, stats));
        r.put("worstFills", SessionReport.worstFills(stats, this::sym));
        r.put("limits", SessionReport.peakLimits(risk, stats));
        r.put("reconciliation", SessionReport.reconciliation(positions, audit));
        r.put("alerts", SessionReport.alerts(alerts));
        r.put("actions", SessionReport.actions(audit));
        r.put("eventCounts", new TreeMap<>(stats.eventCounts));
        return r;
    }

    private void writeReport(boolean isFinal) {
        if (recorder == null) return;
        try {
            Map<String, Object> r = report(isFinal);
            recorder.report(Json.write(r), DailyReport.markdown(r));
            System.out.println("warm path: daily report written to " + recorder.dir().resolve("report.md"));
        } catch (java.io.IOException | RuntimeException e) {
            System.err.println("warm path: daily report failed: " + e);
        }
    }

    private static void push(ArrayDeque<Map<String, Object>> q, int max, Map<String, Object> m) {
        q.addFirst(m);
        while (q.size() > max) q.pollLast();
    }

    // ---- state for the console --------------------------------------------------------------------
    private void publishState() {
        long clockMs = "replay".equals(actMode) ? replayNowMs : System.currentTimeMillis();
        Map<String, Object> st = new LinkedHashMap<>();
        st.put("version", ++stateVersion);
        st.put("engine", ConsoleView.engine(connected(), heartbeat, engineKilled, telemetryRecords, control.dropped()));
        st.put("symbols", ConsoleView.symbols(symbols, positions));
        st.put("risk", Map.of("status", risk.status(), "limits", risk.limits()));
        st.put("reconciliation", Map.of("checks", positions.reconciliations(), "breaks", positions.breaks().size()));
        st.put("proposals", ConsoleView.newestFirst(controlPlane.proposals(), Integer.MAX_VALUE));
        st.put("commands", ConsoleView.newestFirst(controlPlane.commands(), 50));
        st.put("events", new ArrayList<>(events));
        st.put("fills", new ArrayList<>(fills));
        st.put("tickStore", tickStore.describe());
        st.put("alerts", alerts.status());
        st.put("session", ConsoleView.session(recorder, finalReportWritten));
        st.put("info", ConsoleView.information(ingest, rules, actMode, info, clockMs));
        st.put("refDataWarnings", refData.warnings());
        stateJson = Json.write(st);
    }

    /** The engine has reported within the last three seconds. */
    private boolean connected() {
        long beat = telemetry.producerHeartbeatNs();
        return beat > 0 && System.currentTimeMillis() * 1_000_000L - beat < 3_000_000_000L;
    }

    @Override public String stateJson() { return stateJson; }
    @Override public long stateVersion() { return stateVersion; }
    @Override public ControlPlane control() { return controlPlane; }
    @Override public AuditLog audit() { return audit; }

    @Override
    public List<Instrument> resolve(String symbol) {
        List<Instrument> found = symbols.keySet().stream().map(this::instrument).filter(Objects::nonNull)
                .filter(i -> "ALL".equalsIgnoreCase(symbol) || i.symbol().equalsIgnoreCase(symbol)).toList();
        if (found.isEmpty()) throw new IllegalArgumentException("unknown symbol " + symbol);
        return found;
    }

    @Override
    public Instrument instrument(int id) {
        SymbolView v = symbols.get(id);
        return v == null || !v.announced() ? null : new Instrument(id, v.info.symbol(), v.params);
    }

    public void stop() { running = false; }

    @Override
    public void close() throws java.io.IOException {
        running = false;
        if (ingest != null) ingest.close();
        if (!finalReportWritten) writeReport(false);
        if (recorder != null) recorder.close();
        alerts.close();
        tickStore.close();
        audit.close();
        telemetry.close();
        control.close();
    }
}
