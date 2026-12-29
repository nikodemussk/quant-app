package com.quantapp.warm.app;

import com.quantapp.warm.alert.Alert;
import com.quantapp.warm.alert.AlertService;
import com.quantapp.warm.control.AuditLog;
import com.quantapp.warm.model.Model;
import com.quantapp.warm.position.PositionKeeper;
import com.quantapp.warm.report.SessionStats;
import com.quantapp.warm.risk.RiskAggregator;

import java.util.*;
import java.util.function.IntFunction;

/** The sections of the daily report as data; DailyReport turns them into text. No state of its own. */
final class SessionReport {
    private static final Set<String> ROUTINE = Set.of("ack", "start", "login", "logout");

    private SessionReport() {}

    static List<Object> symbols(Map<Integer, SymbolView> symbols, PositionKeeper positions, SessionStats stats) {
        List<Object> out = new ArrayList<>();
        for (var en : symbols.entrySet()) {
            SymbolView v = en.getValue();
            if (!v.announced()) continue;
            PositionKeeper.Book b = positions.book(en.getKey());
            SessionStats.PerSymbol p = stats.symbols.getOrDefault(en.getKey(), new SessionStats.PerSymbol());
            Map<String, Object> m = new LinkedHashMap<>();
            m.put("symbol", v.info.symbol());
            m.put("netPnlUsd", b.netPnlUsd());
            m.put("feesUsd", b.feesUsd);
            m.put("fills", b.fills);
            m.put("makerShares", b.makerShares);
            m.put("takerShares", b.takerShares);
            m.put("position", b.position);
            m.put("peakAbsPosition", p.peakAbsPosition);
            m.put("positionLimit", v.params == null ? null : v.params.riskMaxPosition());
            m.put("markoutCentsPerShare", p.markedShares == 0 ? null : 100 * p.markoutUsd / p.markedShares);
            m.put("fillsWithoutMarkout", p.unmarkedFills);
            out.add(m);
        }
        return out;
    }

    static Map<String, Object> total(Map<Integer, SymbolView> symbols, PositionKeeper positions) {
        double net = 0, fees = 0;
        long shares = 0, fills = 0;
        for (var en : symbols.entrySet()) {
            if (!en.getValue().announced()) continue;
            PositionKeeper.Book b = positions.book(en.getKey());
            net += b.netPnlUsd();
            fees += b.feesUsd;
            shares += b.makerShares + b.takerShares;
            fills += b.fills;
        }
        Map<String, Object> m = new LinkedHashMap<>();
        m.put("netPnlUsd", net);
        m.put("feesUsd", fees);
        m.put("fills", fills);
        m.put("shares", shares);
        return m;
    }

    static List<Object> worstFills(SessionStats stats, IntFunction<String> symbol) {
        List<Object> out = new ArrayList<>();
        stats.worst.stream().filter(w -> w.usd() < 0).sorted(Comparator.comparingDouble(SessionStats.Marked::usd)).forEach(w -> {
            Map<String, Object> m = new LinkedHashMap<>();
            m.put("ts", ConsoleView.clock(w.tsNs()));
            m.put("symbol", symbol.apply(w.symId()));
            m.put("side", w.buy() ? "buy" : "sell");
            m.put("liquidity", w.taker() ? "take" : "make");
            m.put("qty", w.qty());
            m.put("price", w.price() / Model.PRICE_SCALE);
            m.put("markoutUsd", w.usd());
            m.put("afterSeconds", w.afterSeconds());
            out.add(m);
        });
        return out;
    }

    static List<Map<String, Object>> peakLimits(RiskAggregator risk, SessionStats stats) {
        return limits("peak", risk.limits(), stats.peakGross, stats.peakNet, stats.peakDrawdown, stats.peakRejects);
    }

    static List<Map<String, Object>> currentLimits(RiskAggregator risk) {
        RiskAggregator.Status s = risk.status();
        return limits("now", risk.limits(), s.grossUsd(), Math.abs(s.netUsd()), s.drawdownUsd(), s.rejectsPerMinute());
    }

    private static List<Map<String, Object>> limits(String when, RiskAggregator.Limits l, double gross, double net, double drawdown, double rejects) {
        return List.of(limit("gross exposure, USD", when, gross, l.maxGrossUsd()), limit("net exposure, USD", when, net, l.maxNetUsd()),
                limit("drawdown, USD", when, drawdown, l.maxDrawdownUsd()), limit("rejects per minute", when, rejects, l.maxRejectsPerMinute()));
    }

    private static Map<String, Object> limit(String name, String when, double value, double max) {
        Map<String, Object> m = new LinkedHashMap<>();
        m.put("limit", name);
        m.put(when, value);
        m.put("max", max);
        m.put("used", max > 0 ? value / max : 0.0);
        return m;
    }

    static Map<String, Object> reconciliation(PositionKeeper positions, AuditLog audit) {
        Map<String, Object> m = new LinkedHashMap<>();
        m.put("checks", positions.reconciliations());
        m.put("breaks", positions.breaks().size());
        try {
            m.put("auditProblem", AuditLog.verify(audit.path()));
        } catch (java.io.IOException | RuntimeException e) {
            m.put("auditProblem", "could not be read");
        }
        return m;
    }

    static List<Object> alerts(AlertService alerts) {
        List<Object> out = new ArrayList<>();
        for (Alert a : alerts.history()) out.add(Map.of("wallMs", a.wallMs(), "severity", a.severity(), "kind", a.kind(), "title", a.title(), "text", a.text()));
        return out;
    }

    /** What people did, without the routine entries. */
    static List<Object> actions(AuditLog audit) {
        List<Object> out = new ArrayList<>();
        for (AuditLog.Entry e : audit.recent())
            if (!ROUTINE.contains(e.action()))
                out.add(Map.of("utc", e.utc(), "operator", e.operator(), "action", e.action(), "detail", e.detail() == null ? "" : e.detail(), "outcome", e.outcome()));
        return out;
    }
}
