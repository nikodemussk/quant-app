package com.quantapp.warm.ingest;

import com.quantapp.warm.ingest.InfoEvent.Kind;
import org.w3c.dom.Element;

import java.time.LocalDate;
import java.time.LocalDateTime;
import java.time.LocalTime;
import java.time.ZoneId;
import java.time.format.DateTimeFormatter;
import java.util.ArrayList;
import java.util.Collection;
import java.util.HashSet;
import java.util.List;
import java.util.Set;

/** The consolidated trading-halt feed (all US exchanges). A halt in a name we quote pauses it until it resumes. */
public final class Halts implements Source {
    public static final String URL = "https://www.nasdaqtrader.com/rss.aspx?feed=tradehalts";
    private static final ZoneId NEW_YORK = ZoneId.of("America/New_York");
    private final Http.Fetcher http;
    private final Set<String> symbols;

    public Halts(Http.Fetcher http, Collection<String> symbols) {
        this.http = http;
        this.symbols = new HashSet<>(symbols);
    }

    @Override public String name() { return "nasdaq-halts"; }
    @Override public int intervalSeconds() { return 15; }
    @Override public List<InfoEvent> poll(long nowMs) throws Exception { return parse(http.get(URL), symbols, nowMs); }

    static long nyTime(String date, String time) {
        try {
            return LocalDateTime.of(LocalDate.parse(date.trim(), DateTimeFormatter.ofPattern("MM/dd/yyyy")), LocalTime.parse(time.trim())).atZone(NEW_YORK).toInstant().toEpochMilli();
        } catch (Exception e) {
            return 0;
        }
    }

    public static List<InfoEvent> parse(String text, Set<String> symbols, long nowMs) throws Exception {
        List<InfoEvent> out = new ArrayList<>();
        for (Element item : Feeds.elements(Feeds.xml(text), "item")) {
            String sym = Feeds.child(item, "IssueSymbol");
            if (!symbols.contains(sym)) continue;
            String reason = Feeds.child(item, "ReasonCode"), hd = Feeds.child(item, "HaltDate"), ht = Feeds.child(item, "HaltTime");
            long halt = nyTime(hd, ht);
            String rd = Feeds.child(item, "ResumptionDate"), rt = Feeds.child(item, "ResumptionTradeTime");
            out.add(new InfoEvent("halt:" + sym + ":" + hd + ":" + ht, halt, nowMs, "nasdaq-halts", Kind.HALT, sym,
                    sym + " halted (" + reason + ")", URL, 0, true, reason));
            long resume = rt.isBlank() ? 0 : nyTime(rd.isBlank() ? hd : rd, rt);
            if (resume > 0) out.add(new InfoEvent("resume:" + sym + ":" + hd + ":" + ht, resume, nowMs, "nasdaq-halts", Kind.RESUME, sym,
                    sym + " resumes trading", URL, 0, true, reason));
        }
        return out;
    }
}
