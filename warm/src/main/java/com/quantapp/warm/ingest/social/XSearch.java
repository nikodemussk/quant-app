package com.quantapp.warm.ingest.social;

import com.quantapp.warm.ingest.social.SocialApi.Caller;

import java.util.List;

/** X API v2 recent search. X charges for what is read, so it asks rarely and for few posts. */
public final class XSearch implements SocialPlatform {
    private final Caller http;
    private final String token;

    public XSearch(Caller http, String token) {
        this.http = http;
        this.token = token;
    }

    @Override public String name() { return "x"; }
    @Override public int intervalSeconds() { return 60; }

    @Override
    public List<SocialPost> latest(Topic topic, long nowMs) throws Exception {
        String query = "(\"" + topic.cashtag() + "\" OR \"" + topic.phrase() + "\") lang:en -is:retweet";
        return parse(http.call("https://api.x.com/2/tweets/search/recent?max_results=25&tweet.fields=created_at&query=" + SocialApi.enc(query),
                SocialApi.bearer(token), null));
    }

    static List<SocialPost> parse(String json) {
        return SocialApi.objects(json, "data").stream().map(d -> new SocialPost(SocialApi.text(d, "id"), SocialApi.time(d, "created_at"),
                SocialApi.text(d, "text"), "https://x.com/i/web/status/" + SocialApi.text(d, "id"))).toList();
    }
}
