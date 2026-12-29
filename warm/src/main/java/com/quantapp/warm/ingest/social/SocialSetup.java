package com.quantapp.warm.ingest.social;

import com.quantapp.warm.ingest.Source;
import com.quantapp.warm.ingest.social.SocialApi.Caller;

import java.util.ArrayList;
import java.util.HashMap;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.Properties;

/** Switches on the platforms that have credentials. Without any, nothing is contacted. */
public final class SocialSetup {
    private SocialSetup() {}

    /** Settings from the properties file; the environment wins: reddit.client.id is QA_SOCIAL_REDDIT_CLIENT_ID. */
    record Settings(Properties file, Map<String, String> env) {
        String get(String key) {
            String v = env.get("QA_SOCIAL_" + key.toUpperCase(Locale.ROOT).replace('.', '_'));
            return (v != null ? v : file.getProperty(key, "")).trim();
        }

        boolean has(String... keys) {
            for (String k : keys) if (get(k).isEmpty()) return false;
            return true;
        }

        int budget(String platform) {
            String v = get(platform + ".max.requests.per.day");
            return v.isEmpty() ? DAILY_BUDGET.getOrDefault(platform, 5_000) : Integer.parseInt(v);
        }
    }

    /** X charges per request; YouTube has a small free quota. */
    private static final Map<String, Integer> DAILY_BUDGET = Map.of("x", 100, "youtube", 95);

    public static List<Source> sources(Properties file, Map<String, String> env, Caller http, Map<String, String> nameBySymbol) {
        Settings s = new Settings(file, env);
        List<SocialPlatform> on = new ArrayList<>();
        if (s.has("reddit.client.id", "reddit.client.secret")) on.add(new Reddit(http, s.get("reddit.client.id"), s.get("reddit.client.secret")));
        if (s.has("x.bearer.token")) on.add(new XSearch(http, s.get("x.bearer.token")));
        if (s.has("threads.token")) on.add(new Threads(http, s.get("threads.token")));
        if (s.has("instagram.token", "instagram.user.id")) on.add(new Instagram(http, s.get("instagram.token"), s.get("instagram.user.id")));
        if (s.has("facebook.token", "facebook.pages")) on.add(new FacebookPages(http, s.get("facebook.token"), pages(s.get("facebook.pages"))));
        if (s.has("bluesky.handle", "bluesky.app.password")) on.add(new Bluesky(http, s.get("bluesky.handle"), s.get("bluesky.app.password")));
        if (s.has("mastodon.host")) on.add(new Mastodon(http, s.get("mastodon.host")));
        if (s.has("youtube.api.key")) on.add(new YouTube(http, s.get("youtube.api.key")));
        List<Topic> topics = nameBySymbol.entrySet().stream().map(e -> new Topic(e.getKey(), e.getValue())).toList();
        List<Source> out = new ArrayList<>();
        for (SocialPlatform p : on) out.add(new SocialSource(p, topics, s.budget(p.name())));
        return out;
    }

    /** "INTC:Intel,F:ford" -> page by symbol. */
    static Map<String, String> pages(String spec) {
        Map<String, String> m = new HashMap<>();
        for (String pair : spec.split(",")) {
            String[] f = pair.split(":", 2);
            if (f.length == 2 && f[1].trim().matches("[A-Za-z0-9._-]+")) m.put(f[0].trim(), f[1].trim());
        }
        return m;
    }
}
