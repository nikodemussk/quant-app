package com.quantapp.warm.ingest;

import com.quantapp.warm.ingest.InfoEvent.Kind;
import com.quantapp.warm.json.Json;

import java.util.ArrayList;
import java.util.Arrays;
import java.util.Collection;
import java.util.HashMap;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.Set;

/**
 * Filings from data.sec.gov. The SEC requires a User-Agent that says who is asking (a name and an email)
 * and at most 10 requests a second; this polls one company every few seconds. Without a User-Agent the
 * source stays off.
 */
public final class Edgar implements Source {
    static final Set<String> MATERIAL_FORMS = Set.of("8-K", "8-K/A", "6-K", "10-Q", "10-K", "SC 13D", "SC 13D/A", "SC TO-T", "SC TO-I", "425", "15-12B", "25");
    /** 8-K items that tend to move the price: agreements, bankruptcy, M&A, results, delisting, restatement, officer changes. */
    static final Set<String> HOT_ITEMS = Set.of("1.01", "1.03", "2.01", "2.02", "2.05", "2.06", "3.01", "4.02", "5.02");
    private final Http.Fetcher http;
    private final List<String> symbols;
    private final long lookbackMs;
    private Map<String, Long> cik;
    private int next;

    public Edgar(Http.Fetcher http, Collection<String> symbols, long lookbackMs) {
        this.http = http;
        this.symbols = new ArrayList<>(symbols);
        this.lookbackMs = lookbackMs;
    }

    @Override public String name() { return "sec-edgar"; }
    @Override public int intervalSeconds() { return 4; }

    @Override
    public List<InfoEvent> poll(long nowMs) throws Exception {
        if (cik == null) cik = parseTickers(http.get("https://www.sec.gov/files/company_tickers.json"));
        for (int tries = 0; tries < symbols.size(); tries++) {
            String sym = symbols.get(next++ % symbols.size());
            Long c = cik.get(sym);
            if (c == null) continue;  // ETFs and trusts file differently; nothing to watch
            return parseSubmissions(http.get(String.format("https://data.sec.gov/submissions/CIK%010d.json", c)), sym, c, nowMs, lookbackMs);
        }
        return List.of();
    }

    public static Map<String, Long> parseTickers(String json) {
        Map<String, Long> m = new HashMap<>();
        for (Object v : Json.parseObject(json).values())
            if (v instanceof Map<?, ?> e && e.get("ticker") instanceof String t && e.get("cik_str") instanceof Number n) m.put(t.toUpperCase(Locale.ROOT), n.longValue());
        return m;
    }

    @SuppressWarnings("unchecked")
    public static List<InfoEvent> parseSubmissions(String json, String sym, long cik, long nowMs, long lookbackMs) {
        Map<String, Object> root = Json.parseObject(json);
        if (!(root.get("filings") instanceof Map<?, ?> f) || !(f.get("recent") instanceof Map<?, ?> r)) return List.of();
        List<Object> acc = (List<Object>) r.get("accessionNumber"), form = (List<Object>) r.get("form"),
                when = (List<Object>) r.get("acceptanceDateTime"), doc = (List<Object>) r.get("primaryDocument"),
                items = (List<Object>) r.get("items"), desc = (List<Object>) r.get("primaryDocDescription");
        List<InfoEvent> out = new ArrayList<>();
        if (acc == null || form == null || when == null) return out;
        for (int i = 0; i < acc.size() && i < form.size() && i < when.size(); i++) {
            long ts = Feeds.date(String.valueOf(when.get(i)));
            if (ts < nowMs - lookbackMs) continue;
            String fm = String.valueOf(form.get(i)), a = String.valueOf(acc.get(i));
            String it = items != null && i < items.size() ? String.valueOf(items.get(i)) : "";
            boolean hot = fm.startsWith("8-K") && Arrays.stream(it.split(",")).map(String::trim).anyMatch(HOT_ITEMS::contains);
            String d = desc != null && i < desc.size() && desc.get(i) != null ? String.valueOf(desc.get(i)) : "";
            String url = "https://www.sec.gov/Archives/edgar/data/" + cik + "/" + a.replace("-", "") + "/" + (doc != null && i < doc.size() ? doc.get(i) : "");
            out.add(new InfoEvent("edgar:" + a, ts, nowMs, "sec-edgar", Kind.FILING, sym,
                    sym + " filed " + fm + (it.isEmpty() ? "" : " (items " + it + ")") + (d.isEmpty() ? "" : ": " + d), url, 0,
                    MATERIAL_FORMS.contains(fm), fm + (hot ? "|hot" : "") + (it.isEmpty() ? "" : "|" + it)));
        }
        return out;
    }
}
