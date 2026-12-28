package com.quantapp.warm.report;

import java.util.*;

/** Renders the report's data (built by WarmApp, also served as JSON) as Markdown. */
public final class DailyReport {
    private DailyReport() {}

    static String esc(Object o) {
        return o == null ? "–" : String.valueOf(o).replaceAll("[\\r\\n]+", " ").replace("\\", "\\\\").replace("|", "\\|").replace("<", "&lt;");
    }

    private static String usd(Object o) {
        if (!(o instanceof Number n)) return "–";
        double v = n.doubleValue();
        return (v < 0 ? "−$" : "$") + String.format(Locale.ROOT, "%,.2f", Math.abs(v));
    }

    private static String num(Object o) { return o instanceof Number n ? String.format(Locale.ROOT, "%,d", n.longValue()) : "–"; }

    private static String cents(Object o) { return o instanceof Number n ? String.format(Locale.ROOT, "%.3f", n.doubleValue()) : "–"; }

    @SuppressWarnings("unchecked")
    private static List<Map<String, Object>> rows(Map<String, Object> r, String k) { return (List<Map<String, Object>>) r.get(k); }

    private static void table(StringBuilder b, String head, List<String> lines) {
        b.append(head).append('\n').append(head.replaceAll("[^|]+", " --- ")).append('\n');
        lines.forEach(l -> b.append(l).append('\n'));
        b.append('\n');
    }

    public static String markdown(Map<String, Object> r) {
        StringBuilder b = new StringBuilder();
        Map<?, ?> t = (Map<?, ?>) r.get("total"), rec = (Map<?, ?>) r.get("reconciliation");
        b.append("# Daily report, ").append(r.get("sessionDate")).append("\n\n");
        b.append(Boolean.TRUE.equals(r.get("final")) ? "Final, session over" : "Interim, taken before the session ended").append(". Generated ")
                .append(r.get("generatedUtc")).append(", exchange clock ").append(r.get("clock")).append(".\n\n");
        b.append("**Net PnL ").append(usd(t.get("netPnlUsd"))).append("** after fees of ").append(usd(t.get("feesUsd")))
                .append(" (negative fees are rebates earned), on ").append(num(t.get("shares"))).append(" shares in ")
                .append(num(t.get("fills"))).append(" fills.\n\n");
        b.append("## By symbol\n\n");
        List<String> l = new ArrayList<>();
        for (var s : rows(r, "symbols"))
            l.add("| " + esc(s.get("symbol")) + " | " + usd(s.get("netPnlUsd")) + " | " + usd(s.get("feesUsd")) + " | " + num(s.get("fills")) + " | "
                    + num(s.get("makerShares")) + " | " + num(s.get("takerShares")) + " | " + num(s.get("position")) + " | "
                    + num(s.get("peakAbsPosition")) + " / " + num(s.get("positionLimit")) + " | " + cents(s.get("markoutCentsPerShare")) + " |");
        table(b, "| Symbol | Net PnL | Fees | Fills | Maker shares | Taker shares | Position | Peak position / limit | Markout, ¢/share |", l);
        b.append("Markout is the mid at least 10 s after each fill against the fill price, before fees.\n\n## Worst fills\n\n");
        l = new ArrayList<>();
        for (var f : rows(r, "worstFills"))
            l.add("| " + f.get("ts") + " | " + esc(f.get("symbol")) + " | " + f.get("side") + " | " + f.get("liquidity") + " | " + num(f.get("qty")) + " | "
                    + String.format(Locale.ROOT, "%.4f", ((Number) f.get("price")).doubleValue()) + " | " + usd(f.get("markoutUsd")) + " | "
                    + String.format(Locale.ROOT, "%.0f s", ((Number) f.get("afterSeconds")).doubleValue()) + " |");
        if (l.isEmpty()) b.append("None lost money.\n\n");
        else table(b, "| Time | Symbol | Side | Liquidity | Shares | Price | Markout | Measured after |", l);
        b.append("## Limit usage\n\n");
        l = new ArrayList<>();
        for (var u : rows(r, "limits"))
            l.add("| " + u.get("limit") + " | " + num(u.get("peak")) + " | " + num(u.get("max")) + " | " + String.format(Locale.ROOT, "%.0f%%", 100 * ((Number) u.get("used")).doubleValue()) + " |");
        table(b, "| Limit | Peak | Maximum | Used |", l);
        b.append("## Reconciliation\n\n").append(num(rec.get("checks"))).append(" checks, ").append(num(rec.get("breaks"))).append(" breaks. Audit log: ")
                .append(rec.get("auditProblem") == null ? "hash chain intact" : "**PROBLEM: " + esc(rec.get("auditProblem")) + "**").append(".\n\n");
        section(b, "Alerts", rows(r, "alerts"), a -> esc(a.get("severity")) + ": " + esc(a.get("title")) + ". " + esc(a.get("text")));
        section(b, "Operator actions", rows(r, "actions"), a -> a.get("utc") + " " + esc(a.get("operator")) + " " + esc(a.get("action")) + " " + esc(a.get("detail")) + ": " + esc(a.get("outcome")));
        b.append("## Events\n\n");
        Map<?, ?> ev = (Map<?, ?>) r.get("eventCounts");
        if (ev.isEmpty()) b.append("None.\n");
        ev.forEach((k, v) -> b.append("- ").append(esc(k)).append(": ").append(v).append('\n'));
        return b.toString();
    }

    private static void section(StringBuilder b, String title, List<Map<String, Object>> xs, java.util.function.Function<Map<String, Object>, String> f) {
        b.append("## ").append(title).append("\n\n");
        if (xs.isEmpty()) b.append("None.\n");
        for (var x : xs) b.append("- ").append(f.apply(x)).append('\n');
        b.append('\n');
    }
}
