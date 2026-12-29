package com.quantapp.warm.app;

import com.quantapp.warm.alert.*;
import com.quantapp.warm.auth.Auth;
import com.quantapp.warm.auth.UserAdmin;
import com.quantapp.warm.auth.UserStore;
import com.quantapp.warm.backtest.BacktestStore;
import com.quantapp.warm.control.AuditLog;
import com.quantapp.warm.control.ControlPlane;
import com.quantapp.warm.ingest.*;
import com.quantapp.warm.ipc.MappedRing;
import com.quantapp.warm.ipc.Wire;
import com.quantapp.warm.model.Model;
import com.quantapp.warm.model.Model.*;
import com.quantapp.warm.position.PositionKeeper;
import com.quantapp.warm.refdata.ReferenceData;
import com.quantapp.warm.report.DailyReport;
import com.quantapp.warm.report.SessionStats;
import com.quantapp.warm.risk.RiskAggregator;
import com.quantapp.warm.session.SessionRecorder;
import com.quantapp.warm.session.SessionStore;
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
        boolean replay = "replay".equals(actMode), live = "live".equals(actMode);
        long now = replay ? replayNowMs : System.currentTimeMillis();
        for (InfoEvent e : ingest.drain()) {
            boolean acts = now > 0 && (live || (replay && REPLAY_SOURCE.equals(e.source())));
            if (acts) rules.onEvent(e, now);
            tickStore.event(e.marketWide() ? "ALL" : e.symbol(), (e.publishedMs() > 0 ? e.publishedMs() : e.seenMs()) * 1_000_000L,
                    "info_" + e.kind().name().toLowerCase(), e.source() + ": " + e.archivable().headline());
            if (e.kind() == InfoEvent.Kind.SOCIAL) continue;  // too many for the list of recent news; a burst shows as an overlay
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
                if (!Wire.resent(b)) {  // a resync resends the day's fills to rebuild positions; everything below counts each fill once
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
            case Wire.EVENT -> {
                EngineEvent e = Wire.event(b);
                if (e.kind() == JournalKind.FEED_GAP)
                    alerts.raise(Alert.WARNING, "feed_gap", "feed:" + e.symId(), "Feed gap on " + sym(e.symId()), "Quotes pulled until the book is recovered.");
                if (e.kind() == JournalKind.FEED_RECOVERED) alerts.clear("feed:" + e.symId());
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
        String breach = risk.onSnapshot(s);
        stats.onSnapshot(s, risk.status());
        if (recorder != null) recorder.snapshot(sym(s.symId()), s, v.params);
        if (breach != null) alerts.raise(Alert.CRITICAL, "limit_breach", "breach", "Firm risk limit breached", breach);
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
        stats.onEvent(kind);
        if (recorder != null) recorder.log(ts, "event", "FIRM".equals(symbol) || "-".equals(symbol) ? "*" : symbol, Map.of("kind", kind, "text", text));
        push(events, 300, Map.of("wallMs", System.currentTimeMillis(), "ts", clock(ts), "symbol", symbol, "kind", kind, "text", text));
    }

    /** Once a second: connection, limits close to full, new audit entries, flushing, and the report when the day ends. */
    private void watch() {
        long beat = telemetry.producerHeartbeatNs();
        boolean connected = beat > 0 && System.currentTimeMillis() * 1_000_000L - beat < 3_000_000_000L;
        boolean over = heartbeat != null && heartbeat.done();
        if (wasConnected && !connected && !over) {
            addEvent(heartbeat == null ? 0 : heartbeat.ts(), "FIRM", "disconnect", "the engine stopped reporting");
            alerts.raise(Alert.CRITICAL, "engine_disconnect", "engine", "Engine not responding", "No telemetry for 3 seconds; its orders may still be live.");
        }
        if (connected && !wasConnected) alerts.clear("engine");
        wasConnected = connected;
        for (Map<String, Object> u : limitUsage(false)) {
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

    /** Peak (or current) use of each firm-wide limit. */
    private List<Map<String, Object>> limitUsage(boolean peak) {
        RiskAggregator.Limits l = risk.limits();
        RiskAggregator.Status s = risk.status();
        String[] names = {"gross exposure, USD", "net exposure, USD", "drawdown, USD", "rejects per minute"};
        double[] max = {l.maxGrossUsd(), l.maxNetUsd(), l.maxDrawdownUsd(), l.maxRejectsPerMinute()};
        double[] v = peak ? new double[]{stats.peakGross, stats.peakNet, stats.peakDrawdown, stats.peakRejects}
                : new double[]{s.grossUsd(), Math.abs(s.netUsd()), s.drawdownUsd(), s.rejectsPerMinute()};
        List<Map<String, Object>> out = new ArrayList<>();
        for (int i = 0; i < names.length; i++) {
            Map<String, Object> m = new LinkedHashMap<>();
            m.put("limit", names[i]);
            m.put(peak ? "peak" : "now", v[i]);
            m.put("max", max[i]);
            m.put("used", max[i] > 0 ? v[i] / max[i] : 0.0);
            out.add(m);
        }
        return out;
    }

    /** The daily report as data (on the loop thread). */
    public Map<String, Object> report(boolean isFinal) {
        Map<String, Object> r = new LinkedHashMap<>();
        r.put("sessionDate", sessionDate.toString());
        r.put("sessionId", recorder == null ? null : recorder.id());
        r.put("generatedUtc", Instant.now().toString());
        r.put("clock", heartbeat == null ? "–" : clock(heartbeat.ts()));
        r.put("final", isFinal);
        List<Object> syms = new ArrayList<>();
        double net = 0, fees = 0;
        long shares = 0, nFills = 0;
        for (var en : symbols.entrySet()) {
            if (en.getValue().info == null) continue;
            PositionKeeper.Book b = positions.book(en.getKey());
            SessionStats.PerSymbol p = stats.symbols.getOrDefault(en.getKey(), new SessionStats.PerSymbol());
            Map<String, Object> m = new LinkedHashMap<>();
            m.put("symbol", sym(en.getKey()));
            m.put("netPnlUsd", b.netPnlUsd());
            m.put("feesUsd", b.feesUsd);
            m.put("fills", b.fills);
            m.put("makerShares", b.makerShares);
            m.put("takerShares", b.takerShares);
            m.put("position", b.position);
            m.put("peakAbsPosition", p.peakAbsPosition);
            m.put("positionLimit", en.getValue().params == null ? null : en.getValue().params.riskMaxPosition());
            m.put("markoutCentsPerShare", p.markedShares == 0 ? null : 100 * p.markoutUsd / p.markedShares);
            m.put("fillsWithoutMarkout", p.unmarkedFills);
            syms.add(m);
            net += b.netPnlUsd();
            fees += b.feesUsd;
            shares += b.makerShares + b.takerShares;
            nFills += b.fills;
        }
        Map<String, Object> total = new LinkedHashMap<>();
        total.put("netPnlUsd", net);
        total.put("feesUsd", fees);
        total.put("fills", nFills);
        total.put("shares", shares);
        r.put("total", total);
        r.put("symbols", syms);
        List<SessionStats.Marked> worst = new ArrayList<>(stats.worst);
        worst.removeIf(w -> w.usd() >= 0);
        worst.sort(Comparator.comparingDouble(SessionStats.Marked::usd));
        List<Object> wf = new ArrayList<>();
        for (SessionStats.Marked w : worst) {
            Map<String, Object> m = new LinkedHashMap<>();
            m.put("ts", clock(w.tsNs()));
            m.put("symbol", sym(w.symId()));
            m.put("side", w.buy() ? "buy" : "sell");
            m.put("liquidity", w.taker() ? "take" : "make");
            m.put("qty", w.qty());
            m.put("price", w.price() / Model.PRICE_SCALE);
            m.put("markoutUsd", w.usd());
            m.put("afterSeconds", w.afterSeconds());
            wf.add(m);
        }
        r.put("worstFills", wf);
        r.put("limits", limitUsage(true));
        Map<String, Object> rec = new LinkedHashMap<>();
        rec.put("checks", positions.reconciliations());
        rec.put("breaks", positions.breaks().size());
        try {
            rec.put("auditProblem", AuditLog.verify(audit.path()));
        } catch (java.io.IOException | RuntimeException e) {
            rec.put("auditProblem", "could not be read");
        }
        r.put("reconciliation", rec);
        List<Object> al = new ArrayList<>();
        for (Alert a : alerts.history()) al.add(Map.of("wallMs", a.wallMs(), "severity", a.severity(), "kind", a.kind(), "title", a.title(), "text", a.text()));
        r.put("alerts", al);
        List<Object> acts = new ArrayList<>();
        for (AuditLog.Entry e : audit.recent())
            if (!Set.of("ack", "start", "login", "logout").contains(e.action()))
                acts.add(Map.of("utc", e.utc(), "operator", e.operator(), "action", e.action(), "detail", e.detail() == null ? "" : e.detail(), "outcome", e.outcome()));
        r.put("actions", acts);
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
        st.put("alerts", alerts.status());
        Map<String, Object> rec = new LinkedHashMap<>();
        rec.put("id", recorder == null ? null : recorder.id());
        rec.put("recording", recorder != null && recorder.stopped() == null);
        rec.put("problem", recorder == null ? null : recorder.stopped());
        rec.put("reportReady", finalReportWritten);
        st.put("session", rec);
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
        if (!finalReportWritten) writeReport(false);
        if (recorder != null) recorder.close();
        alerts.close();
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
        Path results = Path.of(a.getOrDefault("--results-dir", "results")), sessionsDir = Path.of(a.getOrDefault("--sessions-dir", "data/sessions"));
        if (!"off".equals(a.getOrDefault("--record", "on")))
            app.attachRecorder(new SessionRecorder(sessionsDir, date, Long.parseLong(a.getOrDefault("--session-max-mb", "1024")) << 20));
        Properties ap = new Properties();
        if (a.containsKey("--alerts")) try (var in = java.nio.file.Files.newBufferedReader(Path.of(a.get("--alerts")))) { ap.load(in); }
        AlertService alertService = new AlertService(HttpSinks.fromConfig(ap, System.getenv()),
                Long.parseLong(ap.getProperty("dedupe.seconds", "300").trim()) * 1000, Integer.parseInt(ap.getProperty("max.per.minute", "10").trim()),
                2000, System::currentTimeMillis);
        app.attachAlerts(alertService);
        System.out.println("warm path: alerts " + (alertService.enabled() ? "go to " + alertService.status().get("sinks") : "off (no sink configured)"));
        UserStore users = new UserStore(Path.of(a.getOrDefault("--users", UserAdmin.DEFAULT_FILE)));
        Auth auth = new Auth(users, audit, (long) (Double.parseDouble(a.getOrDefault("--session-idle-min", "240")) * 60_000),
                (long) (Double.parseDouble(a.getOrDefault("--session-max-hours", "12")) * 3_600_000), System::currentTimeMillis);
        if (auth.noUsers())
        {
            String add = "  java -cp \"" + System.getProperty("java.class.path") + "\" com.quantapp.warm.auth.UserAdmin add ", in = " --users \"" + users.file() + "\"";
            System.out.println("warm path: NO USERS in " + users.file() + ", so nobody can sign in. Create at least two (a limit increase needs a second person):\n"
                    + add + "NAME --role trader" + in + "\n" + add + "OTHER --role approver" + in);
        }
        WebServer web = new WebServer(app, new WebServer.Config(port, console, auth, new BacktestStore(results), new SessionStore(sessionsDir),
                a.containsKey("--allow-origin") ? Set.of(a.get("--allow-origin").split(",")) : Set.of(), "1".equals(a.get("--secure-cookie"))));
        web.start();
        System.out.println("warm path: console at http://localhost:" + port + "  (tick store: " + store.describe() + ")");
        CountDownLatch closed = new CountDownLatch(1);
        Runtime.getRuntime().addShutdownHook(new Thread(() -> {
            web.stop();
            app.stop();
            try {
                closed.await(8, TimeUnit.SECONDS);  // let the loop write its files, the report and the last alerts
            } catch (InterruptedException e) {
                Thread.currentThread().interrupt();
            }
        }));
        Thread loop = new Thread(app::run, "warm-loop");
        loop.start();
        loop.join();
        try { app.close(); } finally { closed.countDown(); }
    }
}
