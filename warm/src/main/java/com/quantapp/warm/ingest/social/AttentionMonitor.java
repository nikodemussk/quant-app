package com.quantapp.warm.ingest.social;

import java.util.ArrayDeque;
import java.util.HashMap;
import java.util.HashSet;
import java.util.Locale;
import java.util.Map;
import java.util.Set;

/**
 * Notices when a company is suddenly talked about far more than usual. It counts posts and ignores what they claim:
 * social posts are cheap to fake, so tone is no reason to trade. The same text posted many times counts once.
 */
public final class AttentionMonitor {
    static final long WINDOW_MS = 10 * 60_000L, HISTORY_MS = 120 * 60_000L, MIN_HISTORY_MS = 30 * 60_000L;
    static final int MIN_POSTS = 15;
    static final double TIMES_USUAL = 4.0;

    private record Seen(long atMs, int textHash) {}

    private static final class History {
        final long sinceMs;
        final ArrayDeque<Seen> posts = new ArrayDeque<>();
        History(long sinceMs) { this.sinceMs = sinceMs; }
    }

    private final Map<String, History> bySymbol = new HashMap<>();

    /** Records a post; true when the last ten minutes are a burst. */
    public boolean onPost(String symbol, String text, long publishedMs, long nowMs) {
        History h = bySymbol.computeIfAbsent(symbol, k -> new History(nowMs));
        if (publishedMs > 0 && publishedMs <= nowMs && publishedMs > nowMs - HISTORY_MS) h.posts.addLast(new Seen(publishedMs, fingerprint(text)));
        h.posts.removeIf(p -> p.atMs() <= nowMs - HISTORY_MS);
        if (nowMs - h.sinceMs < MIN_HISTORY_MS) return false;  // nothing to compare with yet
        int recent = distinct(h, nowMs - WINDOW_MS, nowMs), before = distinct(h, nowMs - HISTORY_MS, nowMs - WINDOW_MS);
        double usual = before * (double) WINDOW_MS / Math.min(HISTORY_MS - WINDOW_MS, nowMs - h.sinceMs);
        return recent >= MIN_POSTS && recent >= TIMES_USUAL * usual;
    }

    private static int distinct(History h, long afterMs, long untilMs) {
        Set<Integer> texts = new HashSet<>();
        for (Seen p : h.posts) if (p.atMs() > afterMs && p.atMs() <= untilMs) texts.add(p.textHash());
        return texts.size();
    }

    private static int fingerprint(String text) {
        return text.toLowerCase(Locale.ROOT).replaceAll("https?://\\S+|[^\\p{L}]", "").hashCode();
    }
}
