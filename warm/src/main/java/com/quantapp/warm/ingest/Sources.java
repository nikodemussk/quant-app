package com.quantapp.warm.ingest;

import com.quantapp.warm.ingest.InfoEvent.Kind;
import com.quantapp.warm.web.Json;
import org.w3c.dom.Document;
import org.w3c.dom.Element;
import org.w3c.dom.Node;
import org.w3c.dom.NodeList;

import javax.xml.parsers.DocumentBuilderFactory;
import java.io.ByteArrayInputStream;
import java.net.URLEncoder;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.time.*;
import java.time.format.DateTimeFormatter;
import java.util.*;
import java.util.function.LongSupplier;

/**
 * Source adapters: free, public feeds that need no key. Each one fetches through Http.Fetcher (so tests feed
 * it recorded text) and returns InfoEvents.
 *
 *   Edgar     SEC EDGAR: every filing by the companies we quote, with its acceptance time (official, minutes fresh)
 *   Halts     Nasdaq Trader trading-halt feed: halts and resumptions for every US-listed stock
 *   Gdelt     GDELT DOC 2.0: world news headlines mentioning a company (updates every 15 minutes)
 *   Rss       any RSS or Atom feed: central-bank and regulator press releases, company newsrooms
 *   Calendar  scheduled events from a file: macro releases, earnings times (also drives historical replays)
 */
public final class Sources {
    private Sources() {}

    static final ZoneId NY = ZoneId.of("America/New_York");

    // ---------------------------------------------------------------- XML helpers
    public static Document xml(String text) throws Exception {
        DocumentBuilderFactory f = DocumentBuilderFactory.newInstance();
        f.setNamespaceAware(true);
        // Feeds are untrusted input: no DTDs, no external entities.
        f.setFeature("http://apache.org/xml/features/disallow-doctype-decl", true);
        f.setFeature(javax.xml.XMLConstants.FEATURE_SECURE_PROCESSING, true);
        f.setXIncludeAware(false);
        f.setExpandEntityReferences(false);
        var b = f.newDocumentBuilder();
        b.setErrorHandler(null);  // malformed feeds are reported by the exception, not printed
        return b.parse(new ByteArrayInputStream(text.getBytes(StandardCharsets.UTF_8)));
    }

    /** Text of the first child element with this local name, whatever its namespace. */
    static String child(Element e, String local) {
        for (Node n = e.getFirstChild(); n != null; n = n.getNextSibling())
            if (n instanceof Element c && local.equalsIgnoreCase(c.getLocalName())) return c.getTextContent().trim();
        return "";
    }

    static List<Element> elements(Document d, String local) {
        NodeList nl = d.getElementsByTagNameNS("*", local);
        List<Element> out = new ArrayList<>();
        for (int i = 0; i < nl.getLength(); i++) out.add((Element) nl.item(i));
        return out;
    }

    public static long parseDate(String s) {
        if (s == null || s.isBlank()) return 0;
        s = s.trim();
        try { return Instant.parse(s).toEpochMilli(); } catch (Exception ignored) { }
        try { return OffsetDateTime.parse(s).toInstant().toEpochMilli(); } catch (Exception ignored) { }
        try { return OffsetDateTime.parse(s, DateTimeFormatter.ofPattern("yyyy-MM-dd'T'HH:mm:ssZ")).toInstant().toEpochMilli(); } catch (Exception ignored) { }  // +0000
        try { return ZonedDateTime.parse(s, DateTimeFormatter.RFC_1123_DATE_TIME).toInstant().toEpochMilli(); } catch (Exception ignored) { }
        try { return LocalDateTime.parse(s, DateTimeFormatter.ofPattern("yyyyMMdd'T'HHmmss'Z'")).toInstant(ZoneOffset.UTC).toEpochMilli(); } catch (Exception ignored) { }
        return 0;
    }

    // ---------------------------------------------------------------- SEC EDGAR
    /**
     * Filings from data.sec.gov. The SEC requires a User-Agent that says who is asking (a name and an email)
     * and at most 10 requests a second; this polls one company every few seconds. Without a User-Agent the
     * source stays off.
     */
    public static final class Edgar implements Source {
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
                long ts = parseDate(String.valueOf(when.get(i)));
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

    // ---------------------------------------------------------------- Nasdaq Trader halts
    /** The consolidated trading-halt feed (all US exchanges). A halt in a name we quote pauses it until it resumes. */
    public static final class Halts implements Source {
        public static final String URL = "https://www.nasdaqtrader.com/rss.aspx?feed=tradehalts";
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
                return LocalDateTime.of(LocalDate.parse(date.trim(), DateTimeFormatter.ofPattern("MM/dd/yyyy")), LocalTime.parse(time.trim())).atZone(NY).toInstant().toEpochMilli();
            } catch (Exception e) {
                return 0;
            }
        }

        public static List<InfoEvent> parse(String text, Set<String> symbols, long nowMs) throws Exception {
            List<InfoEvent> out = new ArrayList<>();
            for (Element item : elements(xml(text), "item")) {
                String sym = child(item, "IssueSymbol");
                if (!symbols.contains(sym)) continue;
                String reason = child(item, "ReasonCode"), hd = child(item, "HaltDate"), ht = child(item, "HaltTime");
                long halt = nyTime(hd, ht);
                String rd = child(item, "ResumptionDate"), rt = child(item, "ResumptionTradeTime");
                out.add(new InfoEvent("halt:" + sym + ":" + hd + ":" + ht, halt, nowMs, "nasdaq-halts", Kind.HALT, sym,
                        sym + " halted (" + reason + ")", URL, 0, true, reason));
                long resume = rt.isBlank() ? 0 : nyTime(rd.isBlank() ? hd : rd, rt);
                if (resume > 0) out.add(new InfoEvent("resume:" + sym + ":" + hd + ":" + ht, resume, nowMs, "nasdaq-halts", Kind.RESUME, sym,
                        sym + " resumes trading", URL, 0, true, reason));
            }
            return out;
        }
    }

    // ---------------------------------------------------------------- GDELT news
    /** News headlines by company name from the GDELT DOC API. GDELT asks for a gap between requests, so one company per poll. */
    public static final class Gdelt implements Source {
        private final Http.Fetcher http;
        private final List<Map.Entry<String, String>> queries;  // symbol -> search phrase
        private int next;

        public Gdelt(Http.Fetcher http, Map<String, String> queries) {
            this.http = http;
            this.queries = new ArrayList<>(queries.entrySet());
        }

        @Override public String name() { return "gdelt-news"; }
        @Override public int intervalSeconds() { return 8; }

        @Override
        public List<InfoEvent> poll(long nowMs) throws Exception {
            if (queries.isEmpty()) return List.of();
            var q = queries.get(next++ % queries.size());
            String url = "https://api.gdeltproject.org/api/v2/doc/doc?query=" + URLEncoder.encode("\"" + q.getValue() + "\" sourcelang:english", StandardCharsets.UTF_8)
                    + "&mode=artlist&maxrecords=25&timespan=60min&sort=datedesc&format=json";
            return parse(http.get(url), q.getKey(), nowMs);
        }

        public static List<InfoEvent> parse(String json, String sym, long nowMs) {
            List<InfoEvent> out = new ArrayList<>();
            if (json == null || !json.trim().startsWith("{")) return out;  // GDELT answers errors in plain text
            if (!(Json.parseObject(json).get("articles") instanceof List<?> arts)) return out;
            for (Object o : arts) {
                if (!(o instanceof Map<?, ?> a) || !(a.get("url") instanceof String url)) continue;
                String title = String.valueOf(a.get("title"));
                Sentiment.Score sc = Sentiment.score(title);
                out.add(new InfoEvent("gdelt:" + url, parseDate(String.valueOf(a.get("seendate"))), nowMs, "gdelt-news", Kind.NEWS, sym, title, url,
                        sc.sentiment(), sc.material(), String.valueOf(a.get("domain"))));
            }
            return out;
        }
    }

    // ---------------------------------------------------------------- RSS / Atom
    /** Any RSS 2.0 or Atom feed. Headlines are tagged with a symbol when they mention one of our companies. */
    public static final class Rss implements Source {
        private final Http.Fetcher http;
        private final String name, url;
        private final Kind kind;
        private final Map<String, String> mentions;  // symbol -> phrase to look for in the title

        public Rss(Http.Fetcher http, String name, Kind kind, String url, Map<String, String> mentions) {
            this.http = http;
            this.name = name;
            this.kind = kind;
            this.url = url;
            this.mentions = mentions;
        }

        @Override public String name() { return name; }
        @Override public int intervalSeconds() { return 60; }
        @Override public List<InfoEvent> poll(long nowMs) throws Exception { return parse(http.get(url), name, kind, mentions, nowMs); }

        public static List<InfoEvent> parse(String text, String name, Kind kind, Map<String, String> mentions, long nowMs) throws Exception {
            Document d = xml(text);
            List<Element> items = elements(d, "item");
            boolean atom = items.isEmpty();
            if (atom) items = elements(d, "entry");
            List<InfoEvent> out = new ArrayList<>();
            for (Element e : items) {
                String title = child(e, "title");
                String link = child(e, "link");
                if (link.isEmpty())
                    for (Node n = e.getFirstChild(); n != null; n = n.getNextSibling())
                        if (n instanceof Element c && "link".equals(c.getLocalName()) && c.hasAttribute("href")) { link = c.getAttribute("href"); break; }
                String id = child(e, atom ? "id" : "guid");
                long ts = parseDate(child(e, atom ? "updated" : "pubDate"));
                if (ts == 0 && atom) ts = parseDate(child(e, "published"));
                String sym = "";
                String lower = " " + title.toLowerCase(Locale.ROOT) + " ";
                for (var m : mentions.entrySet())
                    if (lower.contains(" " + m.getValue().toLowerCase(Locale.ROOT) + " ") || lower.contains(" " + m.getValue().toLowerCase(Locale.ROOT) + "'")) { sym = m.getKey(); break; }
                Sentiment.Score sc = Sentiment.score(title);
                out.add(new InfoEvent(name + ":" + (id.isEmpty() ? link + title : id), ts, nowMs, name, kind, kind == Kind.MACRO ? "" : sym, title, link,
                        sc.sentiment(), kind == Kind.MACRO || sc.material(), ""));
            }
            return out;
        }
    }

    // ---------------------------------------------------------------- scheduled events
    /**
     * Scheduled events from a CSV file: local date, local time, time zone, scope (ALL or a symbol), kind, level
     * (1 caution, 2 pause), minutes before, minutes after, title. An event is emitted when its window opens, on
     * the supplied clock: the wall clock when trading live, the replayed exchange clock in a replay.
     */
    public static final class Calendar implements Source {
        public record Entry(long atMs, String scope, Kind kind, int level, int beforeMin, int afterMin, String title) {}

        private final String name;
        private final List<Entry> entries;
        private final LongSupplier clockMs;

        public Calendar(String name, List<Entry> entries, LongSupplier clockMs) {
            this.name = name;
            this.entries = entries;
            this.clockMs = clockMs;
        }

        public static List<Entry> load(Path csv) throws java.io.IOException {
            List<Entry> out = new ArrayList<>();
            if (csv == null || !Files.exists(csv)) return out;
            for (String line : Files.readAllLines(csv)) {
                if (line.isBlank() || line.startsWith("#") || line.startsWith("date,")) continue;
                String[] f = line.split(",", 9);
                if (f.length < 9) continue;
                long at = LocalDateTime.of(LocalDate.parse(f[0].trim()), LocalTime.parse(f[1].trim())).atZone(ZoneId.of(f[2].trim())).toInstant().toEpochMilli();
                out.add(new Entry(at, f[3].trim(), Kind.valueOf(f[4].trim()), Integer.parseInt(f[5].trim()), Integer.parseInt(f[6].trim()),
                        Integer.parseInt(f[7].trim()), f[8].trim()));
            }
            return out;
        }

        @Override public String name() { return name; }
        @Override public int intervalSeconds() { return 1; }

        @Override
        public List<InfoEvent> poll(long wallMs) {
            long now = clockMs.getAsLong();
            List<InfoEvent> out = new ArrayList<>();
            if (now <= 0) return out;
            for (Entry e : entries) {
                long open = e.atMs() - e.beforeMin() * 60_000L, close = e.atMs() + e.afterMin() * 60_000L;
                if (now >= open && now < close)
                    out.add(new InfoEvent(name + ":" + e.atMs() + ":" + e.scope() + ":" + e.title(), open, now, name, e.kind(),
                            "ALL".equalsIgnoreCase(e.scope()) ? "" : e.scope(), e.title(), "", 0, true,
                            "level=" + e.level() + "|until=" + close));
            }
            return out;
        }
    }
}
