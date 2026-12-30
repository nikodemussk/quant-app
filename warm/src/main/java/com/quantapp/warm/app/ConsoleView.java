package com.quantapp.warm.app;

import com.quantapp.warm.ingest.EventRules;
import com.quantapp.warm.ingest.InfoEvent;
import com.quantapp.warm.ingest.IngestService;
import com.quantapp.warm.ingest.Source;
import com.quantapp.warm.model.Model;
import com.quantapp.warm.model.Model.Heartbeat;
import com.quantapp.warm.model.Model.Snapshot;
import com.quantapp.warm.position.PositionKeeper;
import com.quantapp.warm.session.SessionRecorder;

import java.util.*;

/** How the desk looks to the console: turns state into the maps the state JSON is made of. No state of its own. */
final class ConsoleView {
    private ConsoleView() {}

    static String clock(long exchangeNs) {
        long ms = exchangeNs / 1_000_000L;
        return String.format("%02d:%02d:%02d.%03d", ms / 3_600_000, ms / 60_000 % 60, ms / 1000 % 60, ms % 1000);
    }

    static <T> List<T> newestFirst(Collection<T> oldestFirst, int atMost) {
        List<T> out = new ArrayList<>(oldestFirst);
        Collections.reverse(out);
        return out.size() > atMost ? out.subList(0, atMost) : out;
    }

    static Map<String, Object> engine(boolean connected, Heartbeat beat, boolean killed, long telemetryRecords, long controlDropped) {
        Map<String, Object> m = new LinkedHashMap<>();
        m.put("connected", connected);
        if (beat != null) {
            m.put("clock", clock(beat.ts()));
            m.put("speed", beat.speed());
            m.put("progress", beat.progress());
            m.put("messages", beat.messages());
            m.put("done", beat.done());
            m.put("killId", beat.killId());
        }
        m.put("killed", killed);
        m.put("telemetryRecords", telemetryRecords);
        m.put("controlDropped", controlDropped);
        return m;
    }

    static List<Object> symbols(Map<Integer, SymbolView> symbols, PositionKeeper positions) {
        List<Object> out = new ArrayList<>();
        for (var e : symbols.entrySet()) {
            SymbolView v = e.getValue();
            if (!v.announced()) continue;
            Map<String, Object> m = new LinkedHashMap<>();
            m.put("id", e.getKey());
            m.put("symbol", v.info.symbol());
            m.put("name", v.instrument == null ? v.info.symbol() : v.instrument.name());
            m.put("venue", v.instrument == null ? "" : v.instrument.venue());
            m.put("tick", v.info.tick() / Model.PRICE_SCALE);
            m.put("lot", v.info.lot());
            if (v.snap != null) {
                putStatus(m, v.snap);
                putMarket(m, v.snap);
                putActivity(m, v.snap);
                putReconciliation(m, v.snap, positions.book(e.getKey()));
            }
            if (v.params != null) m.put("params", v.params);
            out.add(m);
        }
        return out;
    }

    private static void putStatus(Map<String, Object> m, Snapshot s) {
        m.put("ts", clock(s.ts()));
        m.put("operatorOn", s.has(Snapshot.OPERATOR_ON));
        m.put("inSession", s.has(Snapshot.IN_SESSION));
        m.put("quoting", s.has(Snapshot.QUOTING));
        m.put("killed", s.has(Snapshot.KILLED));
        m.put("flattening", s.has(Snapshot.FLATTENING));
        m.put("feedOk", s.has(Snapshot.FEED_OK));
        m.put("sessionOver", s.has(Snapshot.SESSION_OVER));
        m.put("overlay", s.has(Snapshot.EVENT_PAUSE) ? 2 : s.has(Snapshot.CAUTION) ? 1 : 0);
    }

    private static void putMarket(Map<String, Object> m, Snapshot s) {
        m.put("working", s.working());
        m.put("bid", s.bidPx() / Model.PRICE_SCALE);
        m.put("bidQty", s.bidQty());
        m.put("ask", s.askPx() / Model.PRICE_SCALE);
        m.put("askQty", s.askQty());
        m.put("ourBid", s.ourBidPx() / Model.PRICE_SCALE);
        m.put("ourBidQty", s.ourBidQty());
        m.put("ourAsk", s.ourAskPx() / Model.PRICE_SCALE);
        m.put("ourAskQty", s.ourAskQty());
    }

    private static void putActivity(Map<String, Object> m, Snapshot s) {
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
    }

    /** Same rule as the reconciler: compare only when both sides have seen the same fills. */
    private static void putReconciliation(Map<String, Object> m, Snapshot s, PositionKeeper.Book b) {
        boolean agree = b.position == s.position() && Math.abs(b.netPnlUsd() - s.netPnlUsd()) <= 0.01 + 1e-6 * Math.abs(s.netPnlUsd());
        m.put("warmPosition", b.position);
        m.put("warmPnl", b.netPnlUsd());
        m.put("reconciled", b.fills != s.fills() ? "pending" : agree ? "agree" : "break");
    }

    static Map<String, Object> session(SessionRecorder recorder, boolean reportReady) {
        Map<String, Object> m = new LinkedHashMap<>();
        m.put("id", recorder == null ? null : recorder.id());
        m.put("recording", recorder != null && recorder.stopped() == null);
        m.put("problem", recorder == null ? null : recorder.stopped());
        m.put("reportReady", reportReady);
        return m;
    }

    static Map<String, Object> news(InfoEvent e, boolean acts) {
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
        return m;
    }

    static Map<String, Object> information(IngestService ingest, EventRules rules, String actMode, Collection<Map<String, Object>> news, long clockMs) {
        Map<String, Object> m = new LinkedHashMap<>();
        m.put("enabled", ingest != null);
        m.put("actMode", actMode);
        m.put("events", new ArrayList<>(news));
        m.put("clockMs", clockMs);
        m.put("windows", new ArrayList<>(rules.open(clockMs)));
        List<Object> sources = new ArrayList<>();
        if (ingest != null)
            for (Source s : ingest.sources()) {
                IngestService.Status x = ingest.status().get(s.name());
                sources.add(Map.of("name", s.name(), "everySeconds", s.intervalSeconds(), "lastOkMs", x.lastOkMs, "polls", x.polls,
                        "events", x.events, "errors", x.errors, "lastError", x.lastError));
            }
        m.put("sources", sources);
        return m;
    }
}
