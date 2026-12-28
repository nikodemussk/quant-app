package com.quantapp.warm.report;

import com.quantapp.warm.model.Model;
import com.quantapp.warm.model.Model.*;
import com.quantapp.warm.risk.RiskAggregator;

import java.util.*;

/**
 * What the daily report needs beyond the current state: the day's peaks, event counts and what each fill was
 * worth ten seconds later. Fed by the event loop.
 */
public final class SessionStats {
    /** Markout horizon, and the latest a snapshot may come and still be used (fast replays report seldom). */
    static final long HORIZON_NS = 10_000_000_000L, LATEST_NS = 30_000_000_000L;
    static final int WORST = 20;

    public record Marked(long tsNs, int symId, boolean buy, boolean taker, long price, long qty, double afterSeconds, double usd) {}

    public static final class PerSymbol {
        public long peakAbsPosition, markedShares, unmarkedFills;
        public double markoutUsd;
        final ArrayDeque<Fill> waiting = new ArrayDeque<>();
    }

    public final Map<Integer, PerSymbol> symbols = new TreeMap<>();
    public final Map<String, Integer> eventCounts = new TreeMap<>();
    public final PriorityQueue<Marked> worst = new PriorityQueue<>(Comparator.comparingDouble(Marked::usd).reversed());
    public double peakGross, peakNet, peakDrawdown, peakRejects;

    private PerSymbol of(int id) { return symbols.computeIfAbsent(id, k -> new PerSymbol()); }

    public void onFill(Fill f) { of(f.symId()).waiting.addLast(f); }

    public void onEvent(String kind) { eventCounts.merge(kind, 1, Integer::sum); }

    public void onSnapshot(Snapshot s, RiskAggregator.Status r) {
        PerSymbol p = of(s.symId());
        p.peakAbsPosition = Math.max(p.peakAbsPosition, Math.abs(s.position()));
        peakGross = Math.max(peakGross, r.grossUsd());
        peakNet = Math.max(peakNet, Math.abs(r.netUsd()));
        peakDrawdown = Math.max(peakDrawdown, r.drawdownUsd());
        peakRejects = Math.max(peakRejects, r.rejectsPerMinute());
        while (!p.waiting.isEmpty() && s.ts() - p.waiting.peekFirst().ts() >= HORIZON_NS) {
            Fill f = p.waiting.pollFirst();
            long after = s.ts() - f.ts();
            if (after > LATEST_NS || s.bidPx() <= 0 || s.askPx() <= 0) { p.unmarkedFills++; continue; }
            double mid = (s.bidPx() + s.askPx()) / 2.0;
            double usd = (f.buy() ? mid - f.price() : f.price() - mid) * f.qty() / Model.PRICE_SCALE;
            p.markoutUsd += usd;
            p.markedShares += f.qty();
            worst.add(new Marked(f.ts(), f.symId(), f.buy(), f.taker(), f.price(), f.qty(), after / 1e9, usd));
            if (worst.size() > WORST) worst.poll();
        }
    }
}
