package com.quantapp.warm.ingest;

import com.quantapp.warm.ingest.InfoEvent.Kind;
import com.quantapp.warm.json.Json;

import java.net.URLEncoder;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.List;
import java.util.Map;

/** News headlines by company name from the GDELT DOC API. GDELT asks for a gap between requests, so one company per poll. */
public final class Gdelt implements Source {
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
            out.add(new InfoEvent("gdelt:" + url, Feeds.date(String.valueOf(a.get("seendate"))), nowMs, "gdelt-news", Kind.NEWS, sym, title, url,
                    sc.sentiment(), sc.material(), String.valueOf(a.get("domain"))));
        }
        return out;
    }
}
