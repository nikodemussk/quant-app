package com.quantapp.warm.ingest.social;

import com.quantapp.warm.ingest.social.SocialApi.Caller;

import java.util.List;
import java.util.Map;

/** Posts of chosen Facebook Pages. Facebook has no public post search; other people's Pages need Page Public Content Access. */
public final class FacebookPages implements SocialPlatform {
    private final Caller http;
    private final String token;
    private final Map<String, String> pageBySymbol;

    public FacebookPages(Caller http, String token, Map<String, String> pageBySymbol) {
        this.http = http;
        this.token = token;
        this.pageBySymbol = Map.copyOf(pageBySymbol);
    }

    @Override public String name() { return "facebook"; }
    @Override public int intervalSeconds() { return 60; }
    @Override public boolean covers(Topic topic) { return pageBySymbol.containsKey(topic.symbol()); }

    @Override
    public List<SocialPost> latest(Topic topic, long nowMs) throws Exception {
        return MetaGraph.posts(http.call(MetaGraph.URL + SocialApi.enc(pageBySymbol.get(topic.symbol())) + "/posts?limit=25&fields=id,message,created_time,permalink_url",
                SocialApi.bearer(token), null), "message", "created_time", "permalink_url");
    }
}
