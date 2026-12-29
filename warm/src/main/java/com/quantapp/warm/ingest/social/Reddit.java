package com.quantapp.warm.ingest.social;

import com.quantapp.warm.ingest.social.SocialApi.Caller;

import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.Base64;
import java.util.List;
import java.util.Map;

/** Reddit Data API, application-only OAuth. Reddit must approve the application first. */
public final class Reddit implements SocialPlatform {
    private static final long TOKEN_LIFE_MS = 50 * 60_000L;  // tokens last an hour
    private final Caller http;
    private final String basic;
    private String token;
    private long tokenUntilMs;

    public Reddit(Caller http, String clientId, String clientSecret) {
        this.http = http;
        this.basic = Base64.getEncoder().encodeToString((clientId + ":" + clientSecret).getBytes(StandardCharsets.UTF_8));
    }

    @Override public String name() { return "reddit"; }
    @Override public int intervalSeconds() { return 10; }

    @Override
    public List<SocialPost> latest(Topic topic, long nowMs) throws Exception {
        if (nowMs >= tokenUntilMs) {
            token = SocialApi.required(http.call("https://www.reddit.com/api/v1/access_token", Map.of("Authorization", "Basic " + basic,
                    "Content-Type", "application/x-www-form-urlencoded"), "grant_type=client_credentials"), "access_token", name());
            tokenUntilMs = nowMs + TOKEN_LIFE_MS;
        }
        return parse(http.call("https://oauth.reddit.com/search?raw_json=1&sort=new&t=hour&limit=50&q=" + SocialApi.enc("\"" + topic.phrase() + "\""),
                SocialApi.bearer(token), null));
    }

    static List<SocialPost> parse(String json) {
        List<SocialPost> out = new ArrayList<>();
        for (Map<?, ?> child : SocialApi.objects(json, "data", "children")) {
            Map<?, ?> d = SocialApi.object(child, "data");
            if (!(d.get("created_utc") instanceof Number created)) continue;
            out.add(new SocialPost(SocialApi.text(d, "name"), (long) (created.doubleValue() * 1000), SocialApi.text(d, "title"),
                    "https://www.reddit.com" + SocialApi.text(d, "permalink")));
        }
        return out;
    }
}
