package com.quantapp.warm.ingest.social;

import java.util.Locale;

/** A company to listen for: its ticker and the name people use for it. */
public record Topic(String symbol, String name) {
    /** What to search for. Bare tickers (T, F, C) and bare names mean too many other things, so both need a marker. */
    public String phrase() { return name + " stock"; }

    public String cashtag() { return "$" + symbol; }

    /** "Bank of America" -> "bankofamericastock". */
    public String hashtag() { return phrase().toLowerCase(Locale.ROOT).replaceAll("[^a-z0-9]", ""); }
}
