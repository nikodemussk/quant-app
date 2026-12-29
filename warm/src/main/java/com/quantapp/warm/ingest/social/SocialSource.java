package com.quantapp.warm.ingest.social;

import com.quantapp.warm.ingest.InfoEvent;
import com.quantapp.warm.ingest.Sentiment;
import com.quantapp.warm.ingest.Source;

import java.util.ArrayList;
import java.util.List;

/** Asks one platform about one company at a time, within a daily request budget, and turns posts into events. */
public final class SocialSource implements Source {
    private static final long DAY_MS = 86_400_000L;
    private static final int MAX_TEXT = 200;
    private final SocialPlatform platform;
    private final List<Topic> topics;
    private final int maxRequestsPerDay;
    private int next, requestsToday;
    private long day = -1;

    public SocialSource(SocialPlatform platform, List<Topic> topics, int maxRequestsPerDay) {
        this.platform = platform;
        this.topics = topics.stream().filter(platform::covers).toList();
        this.maxRequestsPerDay = maxRequestsPerDay;
    }

    @Override public String name() { return platform.name(); }
    @Override public int intervalSeconds() { return platform.intervalSeconds(); }

    @Override
    public List<InfoEvent> poll(long nowMs) throws Exception {
        if (topics.isEmpty() || !withinBudget(nowMs)) return List.of();
        Topic topic = topics.get(next);
        next = (next + 1) % topics.size();
        List<InfoEvent> events = new ArrayList<>();
        for (SocialPost p : platform.latest(topic, nowMs)) events.add(event(topic, p, nowMs));
        return events;
    }

    /** Some platforms charge per request, so failed ones count too. */
    private boolean withinBudget(long nowMs) {
        if (nowMs / DAY_MS != day) { day = nowMs / DAY_MS; requestsToday = 0; }
        return requestsToday++ < maxRequestsPerDay;
    }

    private InfoEvent event(Topic topic, SocialPost p, long nowMs) {
        String text = p.text().replaceAll("\\s+", " ").trim();
        if (text.length() > MAX_TEXT) text = text.substring(0, MAX_TEXT) + "...";
        // The symbol is part of the id: one post can be about two companies.
        return new InfoEvent(name() + ":" + topic.symbol() + ":" + p.id(), p.publishedMs(), nowMs, name(), InfoEvent.Kind.SOCIAL, topic.symbol(),
                text, p.url(), Sentiment.score(text).sentiment(), false, "");
    }
}
