package com.quantapp.warm.ingest;

import com.quantapp.warm.ingest.InfoEvent.Kind;
import com.quantapp.warm.ingest.social.AttentionMonitor;

import java.util.*;

/**
 * Event risk: what the desk does about a piece of information. The rules are defensive, the way market makers
 * use news: information that is public but not yet in the price is a reason to stop offering both sides
 * cheaply, not a reason to bet. Each rule opens a window on one symbol (or all) at a level:
 *   2  paused   no quotes
 *   1  caution  half size, one tick behind
 * and the overlay for a symbol is the highest level of its open windows.
 *
 *   trading halt                         paused until it resumes (at most 60 min), then caution for 5 min
 *   8-K with a price-moving item         paused 3 min, then caution 15 min
 *   other material filing                caution 10 min
 *   material headline                    caution 5 min
 *   4 or more headlines in 10 minutes    caution 10 min
 *   central-bank / regulator release     all symbols, caution 3 min
 *   burst of social posts                caution 10 min (how much is said counts, what is said does not)
 *   scheduled event (calendar)           the level and window the calendar gives
 * Headlines and filings older than five minutes open nothing: by then the price has them.
 * Optional and off by default: a fair-value bias from recent headline sentiment (it is not validated).
 */
public final class EventRules {
    public record Window(String key, String symbol, int level, long untilMs, String reason) {}

    public static final double MAX_AGE_MIN = 5.0;
    private final double biasTicksPerUnitSentiment;
    private final Map<String, Window> windows = new LinkedHashMap<>();
    private final Map<String, ArrayDeque<long[]>> headlines = new HashMap<>();  // symbol -> {time, sentiment x 1000}
    private final AttentionMonitor attention = new AttentionMonitor();
    private final Map<String, int[]> lastLevel = new HashMap<>();
    private final Map<String, Double> lastBias = new HashMap<>();

    public EventRules(double biasTicksPerUnitSentiment) { this.biasTicksPerUnitSentiment = biasTicksPerUnitSentiment; }

    private void open(String key, String symbol, int level, long untilMs, String reason, long nowMs) {
        if (untilMs > nowMs) windows.put(key, new Window(key, symbol, level, untilMs, reason));
    }

    public void onEvent(InfoEvent e, long nowMs) {
        String s = e.marketWide() ? "" : e.symbol();
        switch (e.kind()) {
            case HALT -> open("halt:" + s, s, 2, nowMs + 60 * 60_000L, e.headline(), nowMs);
            case RESUME -> {
                windows.remove("halt:" + s);
                long from = Math.max(e.publishedMs(), 0);
                open("resume:" + s, s, 1, (from > 0 ? from : nowMs) + 5 * 60_000L, e.headline(), nowMs);
            }
            case FILING -> {
                if (e.ageMinutes(nowMs) > MAX_AGE_MIN) return;
                if (e.detail() != null && e.detail().contains("|hot")) {
                    open("filing-pause:" + e.id(), s, 2, nowMs + 3 * 60_000L, e.headline(), nowMs);
                    open("filing:" + e.id(), s, 1, nowMs + 18 * 60_000L, e.headline(), nowMs);
                } else if (e.material()) {
                    open("filing:" + e.id(), s, 1, nowMs + 10 * 60_000L, e.headline(), nowMs);
                }
            }
            case NEWS -> {
                if (s.isEmpty() || e.ageMinutes(nowMs) > MAX_AGE_MIN) return;
                ArrayDeque<long[]> q = headlines.computeIfAbsent(s, k -> new ArrayDeque<>());
                q.addLast(new long[]{nowMs, Math.round(e.sentiment() * 1000)});
                while (!q.isEmpty() && q.peekFirst()[0] < nowMs - 15 * 60_000L) q.pollFirst();
                if (e.material()) open("news:" + e.id(), s, 1, nowMs + 5 * 60_000L, e.headline(), nowMs);
                long recent = q.stream().filter(x -> x[0] >= nowMs - 10 * 60_000L).count();
                if (recent >= 4) open("burst:" + s, s, 1, nowMs + 10 * 60_000L, recent + " headlines in 10 minutes", nowMs);
            }
            case SOCIAL -> {
                if (attention.onPost(s, e.headline(), e.publishedMs(), nowMs))
                    open("social:" + s, s, 1, nowMs + 10 * 60_000L, "burst of social posts", nowMs);
            }
            case MACRO, EARNINGS -> {
                int level = 1;
                long until = nowMs + 3 * 60_000L;
                if (e.detail() != null && e.detail().startsWith("level=")) {  // from the calendar
                    for (String kv : e.detail().split("\\|")) {
                        if (kv.startsWith("level=")) level = Integer.parseInt(kv.substring(6));
                        if (kv.startsWith("until=")) until = Long.parseLong(kv.substring(6));
                    }
                } else if (e.ageMinutes(nowMs) > MAX_AGE_MIN) return;
                open("sched:" + e.id(), s, Math.max(1, Math.min(2, level)), until, e.headline(), nowMs);
            }
        }
    }

    /** Highest open level for a symbol, with its reason; level 0 when nothing is open. */
    public Window effective(String symbol, long nowMs) {
        Window best = null;
        for (Window w : windows.values())
            if (w.untilMs() > nowMs && (w.symbol().isEmpty() || w.symbol().equals(symbol)) && (best == null || w.level() > best.level())) best = w;
        return best == null ? new Window("", symbol, 0, 0, "") : best;
    }

    public double bias(String symbol, long nowMs) {
        if (biasTicksPerUnitSentiment == 0) return 0;
        ArrayDeque<long[]> q = headlines.get(symbol);
        if (q == null) return 0;
        double sum = 0;
        int n = 0;
        for (long[] x : q) if (x[0] >= nowMs - 15 * 60_000L) { sum += x[1] / 1000.0; n++; }
        double b = n == 0 ? 0 : biasTicksPerUnitSentiment * sum / n;
        return Math.round(Math.max(-0.5, Math.min(0.5, b)) * 20) / 20.0;  // steps of 0.05 tick, so it does not chatter
    }

    public record Change(String symbol, int level, double bias, String reason) {}

    /** Overlays that differ from what was last reported for these symbols. Also drops closed windows. */
    public List<Change> changes(Collection<String> symbols, long nowMs) {
        windows.values().removeIf(w -> w.untilMs() <= nowMs);
        List<Change> out = new ArrayList<>();
        for (String s : symbols) {
            Window w = effective(s, nowMs);
            double b = bias(s, nowMs);
            int[] last = lastLevel.computeIfAbsent(s, k -> new int[]{0});
            if (w.level() != last[0] || b != lastBias.getOrDefault(s, 0.0)) {
                last[0] = w.level();
                lastBias.put(s, b);
                out.add(new Change(s, w.level(), b, w.level() == 0 ? "window closed" : w.reason()));
            }
        }
        return out;
    }

    public Collection<Window> open(long nowMs) {
        List<Window> out = new ArrayList<>();
        for (Window w : windows.values()) if (w.untilMs() > nowMs) out.add(w);
        return out;
    }
}
