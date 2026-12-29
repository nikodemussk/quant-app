package com.quantapp.warm.ingest.social;

import com.quantapp.warm.ingest.social.SocialApi.Caller;
import com.quantapp.warm.json.Json;

import java.util.List;
import java.util.Map;

/** Public hashtag timeline of one Mastodon server. Most servers need no key. */
public final class Mastodon implements SocialPlatform {
    private final Caller http;
    private final String host;

    public Mastodon(Caller http, String host) {
        if (!host.matches("[A-Za-z0-9.-]+")) throw new IllegalArgumentException("mastodon.host must be a plain host name");
        this.http = http;
        this.host = host;
    }

    @Override public String name() { return "mastodon"; }
    @Override public int intervalSeconds() { return 15; }

    @Override
    public List<SocialPost> latest(Topic topic, long nowMs) throws Exception {
        return parse(http.call("https://" + host + "/api/v1/timelines/tag/" + topic.hashtag() + "?limit=40", Map.of(), null));
    }

    static List<SocialPost> parse(String json) {
        return SocialApi.objects("{\"posts\":" + json + "}", "posts").stream().map(p -> new SocialPost(SocialApi.text(p, "id"), SocialApi.time(p, "created_at"),
                SocialApi.text(p, "content").replaceAll("<[^>]*>", " "), SocialApi.text(p, "url"))).toList();
    }
}
