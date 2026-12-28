package com.quantapp.warm.ingest;

import java.util.Locale;
import java.util.Set;

/**
 * Headline scoring with a small finance word list (in the spirit of Loughran-McDonald: general-purpose
 * sentiment lists get finance wrong, e.g. "liability" and "tax" are not negative here). Deliberately simple and
 * transparent: a count of positive and negative words, and a separate flag for words that mark a headline as
 * material whatever its tone. This scores headlines for the desk to see and for the caution rules; it is not a
 * validated alpha signal.
 */
public final class Sentiment {
    private Sentiment() {}

    private static final Set<String> NEG = Set.of("miss", "misses", "missed", "cut", "cuts", "cutting", "slash", "slashes", "downgrade",
            "downgrades", "downgraded", "lawsuit", "sues", "sued", "probe", "investigation", "fraud", "recall", "recalls", "bankruptcy",
            "bankrupt", "default", "defaults", "loss", "losses", "plunge", "plunges", "plunged", "tumble", "tumbles", "slump", "slumps",
            "fall", "falls", "fell", "drop", "drops", "dropped", "warn", "warns", "warning", "weak", "weaker", "decline", "declines",
            "layoffs", "layoff", "resigns", "resignation", "delay", "delays", "delayed", "halt", "halted", "breach", "fine", "fined",
            "charges", "charged", "disappoint", "disappoints", "disappointing", "shortfall", "selloff", "sinks", "sank", "crash");
    private static final Set<String> POS = Set.of("beat", "beats", "raise", "raises", "raised", "upgrade", "upgrades", "upgraded",
            "record", "surge", "surges", "surged", "jump", "jumps", "jumped", "soar", "soars", "soared", "rally", "rallies", "gain",
            "gains", "rise", "rises", "rose", "strong", "stronger", "growth", "profit", "profits", "approval", "approved", "approves",
            "wins", "win", "won", "buyback", "dividend", "outperform", "tops", "topped", "exceeds", "exceeded", "boost", "boosts");
    private static final Set<String> MATERIAL = Set.of("earnings", "results", "guidance", "forecast", "outlook", "merger", "acquire",
            "acquires", "acquisition", "takeover", "buyout", "tender", "bankruptcy", "fraud", "investigation", "probe", "recall",
            "halt", "halted", "fda", "sec", "doj", "antitrust", "ceo", "cfo", "resigns", "restatement", "downgrade", "downgrades",
            "downgraded", "upgrade", "upgrades", "upgraded", "offering", "delisting", "lawsuit", "default");

    public record Score(double sentiment, boolean material, int positive, int negative) {}

    public static Score score(String headline) {
        if (headline == null) return new Score(0, false, 0, 0);
        int pos = 0, neg = 0;
        boolean material = false;
        for (String w : headline.toLowerCase(Locale.ROOT).split("[^a-z]+")) {
            if (w.isEmpty()) continue;
            if (POS.contains(w)) pos++;
            if (NEG.contains(w)) neg++;
            if (MATERIAL.contains(w)) material = true;
        }
        double s = pos + neg == 0 ? 0 : (pos - neg) / (double) (pos + neg);
        return new Score(s, material, pos, neg);
    }
}
