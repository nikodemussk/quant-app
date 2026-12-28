package com.quantapp.warm.risk;

import com.quantapp.warm.model.Model;
import com.quantapp.warm.model.Model.Snapshot;

import java.util.*;

/**
 * Risk context, aggregate layer: firm-wide gross and net exposure, the PnL drawdown from its peak, and the
 * rate of pre-trade rejects. The inline checks in the engine protect each order; this layer protects the
 * firm, and its only lever is the kill switch (through the control plane, as the operator "risk").
 */
public final class RiskAggregator {
    public record Limits(double maxGrossUsd, double maxNetUsd, double maxDrawdownUsd, double maxRejectsPerMinute) {}

    public record Status(double grossUsd, double netUsd, double pnlUsd, double peakPnlUsd, double drawdownUsd,
                         double rejectsPerMinute, String breach) {}

    private Limits limits;
    private final Map<Integer, Snapshot> last = new TreeMap<>();
    private double peakPnl = 0;
    private final ArrayDeque<long[]> rejectHistory = new ArrayDeque<>(); // {exchange ns, total rejects}
    private Status status = new Status(0, 0, 0, 0, 0, 0, null);

    public RiskAggregator(Limits limits) { this.limits = limits; }

    public void setLimits(Limits l) { this.limits = l; }

    /** After a re-arm the drawdown is measured from where the operator restarted, not from the old peak. */
    public void resetPeak() { peakPnl = status.pnlUsd(); }
    public Limits limits() { return limits; }
    public Status status() { return status; }

    /** Updates the firm view; returns a breach description when a limit is crossed (null otherwise). */
    public String onSnapshot(Snapshot s) {
        last.put(s.symId(), s);
        double gross = 0, net = 0, pnl = 0;
        long rejects = 0;
        for (Snapshot x : last.values()) {
            double px = x.fairPx() / Model.PRICE_SCALE;
            gross += Math.abs(x.position()) * px;
            net += x.position() * px;
            pnl += x.netPnlUsd();
            rejects += x.riskRejects();
        }
        peakPnl = Math.max(peakPnl, pnl);
        // Rates use exchange time, so a replay at 60x is judged like the live day it represents.
        rejectHistory.addLast(new long[]{s.ts(), rejects});
        while (rejectHistory.size() > 2 && rejectHistory.peekFirst()[0] < s.ts() - 60_000_000_000L) rejectHistory.pollFirst();
        double minutes = Math.max(1e-9, (s.ts() - rejectHistory.peekFirst()[0]) / 60e9);
        double rpm = rejectHistory.size() < 2 ? 0 : (rejects - rejectHistory.peekFirst()[1]) / Math.max(minutes, 1.0 / 60);
        String breach = null;
        if (gross > limits.maxGrossUsd()) breach = String.format("gross exposure $%,.0f above limit $%,.0f", gross, limits.maxGrossUsd());
        else if (Math.abs(net) > limits.maxNetUsd()) breach = String.format("net exposure $%,.0f above limit $%,.0f", net, limits.maxNetUsd());
        else if (peakPnl - pnl > limits.maxDrawdownUsd()) breach = String.format("drawdown $%,.2f above limit $%,.2f", peakPnl - pnl, limits.maxDrawdownUsd());
        else if (rpm > limits.maxRejectsPerMinute()) breach = String.format("%.0f risk rejects per minute above limit %.0f", rpm, limits.maxRejectsPerMinute());
        status = new Status(gross, net, pnl, peakPnl, peakPnl - pnl, rpm, breach);
        return breach;
    }
}
