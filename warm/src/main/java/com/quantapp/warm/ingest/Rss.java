package com.quantapp.warm.ingest;

import com.quantapp.warm.ingest.InfoEvent.Kind;
import org.w3c.dom.Document;
import org.w3c.dom.Element;
import org.w3c.dom.Node;

import java.util.ArrayList;
import java.util.List;
import java.util.Locale;
import java.util.Map;

/** Any RSS 2.0 or Atom feed. Headlines are tagged with a symbol when they mention one of our companies. */
public final class Rss implements Source {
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
        Document d = Feeds.xml(text);
        List<Element> items = Feeds.elements(d, "item");
        boolean atom = items.isEmpty();
        if (atom) items = Feeds.elements(d, "entry");
        List<InfoEvent> out = new ArrayList<>();
        for (Element e : items) {
            String title = Feeds.child(e, "title");
            String link = Feeds.child(e, "link");
            if (link.isEmpty())
                for (Node n = e.getFirstChild(); n != null; n = n.getNextSibling())
                    if (n instanceof Element c && "link".equals(c.getLocalName()) && c.hasAttribute("href")) { link = c.getAttribute("href"); break; }
            String id = Feeds.child(e, atom ? "id" : "guid");
            long ts = Feeds.date(Feeds.child(e, atom ? "updated" : "pubDate"));
            if (ts == 0 && atom) ts = Feeds.date(Feeds.child(e, "published"));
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
