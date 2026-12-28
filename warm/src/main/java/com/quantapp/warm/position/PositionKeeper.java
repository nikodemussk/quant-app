package com.quantapp.warm.position;

import com.quantapp.warm.model.Model;
import com.quantapp.warm.model.Model.Fill;
import com.quantapp.warm.model.Model.Snapshot;

import java.util.*;

/**
 * Position and PnL context, warm side: rebuilds every position and its PnL from the fills alone, with its own
 * fee schedule, and reconciles against the engine's numbers on every snapshot. A difference in position is a
 * break (someone's books are wrong); PnL is compared with a small tolerance for rounding in the marks.
 */
public final class PositionKeeper {
    public static final class Book {
        public long position;
        public double cashUsd;       // signed: buys spend cash
        public double feesUsd;       // negative = rebates earned
        public long makerShares, takerShares, fills;
        public double markPx;        // price units
        public double netPnlUsd() { return cashUsd + position * markPx / Model.PRICE_SCALE - feesUsd; }
    }

    public record Break(int symId, String what, double warm, double engine) {}

    private final double makerFeePerShare, takerFeePerShare;
    private final Map<Integer, Book> books = new TreeMap<>();
    private final List<Break> breaks = new ArrayList<>();
    private long reconciliations;

    private final double secFeeRate, tafPerShareUnits;

    public PositionKeeper(double makerFeePerShare, double takerFeePerShare) { this(makerFeePerShare, takerFeePerShare, 0, 0); }

    /** @param secFeePerMillion SEC Section 31 fee on sales, USD per million; @param tafPerShare FINRA TAF per share sold, USD */
    public PositionKeeper(double makerFeePerShare, double takerFeePerShare, double secFeePerMillion, double tafPerShare) {
        this.makerFeePerShare = makerFeePerShare;
        this.takerFeePerShare = takerFeePerShare;
        this.secFeeRate = secFeePerMillion * 1e-6;
        this.tafPerShareUnits = tafPerShare * Model.PRICE_SCALE;
    }

    public void onFill(Fill f) {
        Book b = books.computeIfAbsent(f.symId(), k -> new Book());
        long signed = f.buy() ? f.qty() : -f.qty();
        b.position += signed;
        b.cashUsd -= signed * f.price() / Model.PRICE_SCALE;
        b.feesUsd += f.qty() * (f.taker() ? takerFeePerShare : makerFeePerShare);
        // Regulatory fees on sales, rounded per share to the engine's price unit exactly as the engine does.
        if (!f.buy()) b.feesUsd += f.qty() * Math.round(f.price() * secFeeRate + tafPerShareUnits) / Model.PRICE_SCALE;
        if (f.taker()) b.takerShares += f.qty(); else b.makerShares += f.qty();
        b.fills++;
    }

    /** The engine is about to resend every fill of the session. */
    public void reset() { books.clear(); }

    /** Returns a break if the engine disagrees; the caller raises it. */
    public Optional<Break> reconcile(Snapshot s) {
        Book b = books.computeIfAbsent(s.symId(), k -> new Book());
        if (s.fairPx() > 0) b.markPx = s.fairPx();
        reconciliations++;
        Break br = null;
        if (b.fills == s.fills()) {  // compare only once the warm side has seen the same fills
            if (b.position != s.position()) br = new Break(s.symId(), "position", b.position, s.position());
            else if (Math.abs(b.netPnlUsd() - s.netPnlUsd()) > 0.01 + 1e-6 * Math.abs(s.netPnlUsd()))
                br = new Break(s.symId(), "net PnL", b.netPnlUsd(), s.netPnlUsd());
        }
        if (br != null) breaks.add(br);
        return Optional.ofNullable(br);
    }

    public Book book(int symId) { return books.computeIfAbsent(symId, k -> new Book()); }
    public Map<Integer, Book> books() { return Collections.unmodifiableMap(books); }
    public List<Break> breaks() { return Collections.unmodifiableList(breaks); }
    public long reconciliations() { return reconciliations; }
}
