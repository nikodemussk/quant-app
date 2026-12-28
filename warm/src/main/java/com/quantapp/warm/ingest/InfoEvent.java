package com.quantapp.warm.ingest;

/**
 * One piece of outside information, normalised: a filing, a halt, a headline, a scheduled release.
 * Everything the information layer ingests becomes one of these, whatever the source.
 *
 * @param id          stable across polls (source + the source's own id), used to drop duplicates
 * @param publishedMs when the source says it happened or was published (epoch ms); 0 if unknown
 * @param seenMs      when we first saw it (epoch ms)
 * @param kind        HALT, RESUME, FILING, NEWS, MACRO or EARNINGS
 * @param symbol      our symbol, or "" for the whole market
 * @param sentiment   -1 (bad) .. +1 (good), from the headline; 0 when not scored
 * @param material    the headline or form type is of a kind that moves prices
 * @param detail      source-specific: form type and items, halt reason code, window in minutes ...
 */
public record InfoEvent(String id, long publishedMs, long seenMs, String source, Kind kind, String symbol, String headline,
                        String url, double sentiment, boolean material, String detail) {
    public enum Kind { HALT, RESUME, FILING, NEWS, MACRO, EARNINGS }

    public boolean marketWide() { return symbol == null || symbol.isEmpty(); }

    /** Age in minutes at {@code nowMs}, from publication when known, otherwise from when we saw it. */
    public double ageMinutes(long nowMs) { return (nowMs - (publishedMs > 0 ? publishedMs : seenMs)) / 60_000.0; }
}
