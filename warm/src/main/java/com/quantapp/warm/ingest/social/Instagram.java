package com.quantapp.warm.ingest.social;

import com.quantapp.warm.ingest.social.SocialApi.Caller;

import java.util.HashMap;
import java.util.List;
import java.util.Map;

/** Instagram hashtag search. Needs a business or creator account; it may look at 30 different hashtags in any 7 days. */
public final class Instagram implements SocialPlatform {
    static final int MAX_HASHTAGS = 30;
    private final Caller http;
    private final String token, userId;
    private final Map<String, String> hashtagIds = new HashMap<>();
    private final java.util.Set<Topic> covered = new java.util.HashSet<>();

    public Instagram(Caller http, String token, String userId) {
        this.http = http;
        this.token = token;
        this.userId = userId;
    }

    @Override public String name() { return "instagram"; }
    @Override public int intervalSeconds() { return 60; }

    /** The first 30 companies asked about; the rest would exceed the quota. */
    @Override public boolean covers(Topic topic) { return covered.contains(topic) || (covered.size() < MAX_HASHTAGS && covered.add(topic)); }

    @Override
    public List<SocialPost> latest(Topic topic, long nowMs) throws Exception {
        String user = "user_id=" + SocialApi.enc(userId), id = hashtagIds.get(topic.hashtag());
        if (id == null) {
            var found = SocialApi.objects(http.call(MetaGraph.URL + "ig_hashtag_search?" + user + "&q=" + topic.hashtag(), SocialApi.bearer(token), null), "data");
            if (found.isEmpty()) return List.of();  // nobody uses it
            id = SocialApi.text(found.get(0), "id");
            hashtagIds.put(topic.hashtag(), id);
        }
        return MetaGraph.posts(http.call(MetaGraph.URL + SocialApi.enc(id) + "/recent_media?" + user + "&fields=id,caption,timestamp,permalink",
                SocialApi.bearer(token), null), "caption", "timestamp", "permalink");
    }
}
