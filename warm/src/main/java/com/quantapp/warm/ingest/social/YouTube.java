package com.quantapp.warm.ingest.social;

import com.quantapp.warm.ingest.social.SocialApi.Caller;

import java.time.Instant;
import java.util.List;
import java.util.Map;

/** New videos about a company, YouTube Data API. A search costs 100 of the 10,000 free units a day, so about 100 a day. */
public final class YouTube implements SocialPlatform {
    private final Caller http;
    private final String key;

    public YouTube(Caller http, String key) {
        this.http = http;
        this.key = key;
    }

    @Override public String name() { return "youtube"; }
    @Override public int intervalSeconds() { return 900; }

    @Override
    public List<SocialPost> latest(Topic topic, long nowMs) throws Exception {
        String after = Instant.ofEpochMilli(nowMs - 24 * 3_600_000L).toString();
        return parse(http.call("https://www.googleapis.com/youtube/v3/search?part=snippet&type=video&order=date&maxResults=25&publishedAfter="
                + SocialApi.enc(after) + "&q=" + SocialApi.enc("\"" + topic.phrase() + "\""), Map.of("X-goog-api-key", key), null));
    }

    static List<SocialPost> parse(String json) {
        return SocialApi.objects(json, "items").stream().map(i -> {
            String id = SocialApi.text(SocialApi.object(i, "id"), "videoId");
            Map<?, ?> s = SocialApi.object(i, "snippet");
            return new SocialPost(id, SocialApi.time(s, "publishedAt"), SocialApi.text(s, "title"), "https://www.youtube.com/watch?v=" + id);
        }).toList();
    }
}
