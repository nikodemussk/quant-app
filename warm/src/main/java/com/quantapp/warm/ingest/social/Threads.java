package com.quantapp.warm.ingest.social;

import com.quantapp.warm.ingest.social.SocialApi.Caller;

import java.util.List;

/** Threads keyword search. Needs an app with the threads_basic and threads_keyword_search permissions. */
public final class Threads implements SocialPlatform {
    private final Caller http;
    private final String token;

    public Threads(Caller http, String token) {
        this.http = http;
        this.token = token;
    }

    @Override public String name() { return "threads"; }
    @Override public int intervalSeconds() { return 60; }

    @Override
    public List<SocialPost> latest(Topic topic, long nowMs) throws Exception {
        return MetaGraph.posts(http.call("https://graph.threads.net/v1.0/keyword_search?search_type=RECENT&fields=id,text,timestamp,permalink&q="
                + SocialApi.enc(topic.phrase()), SocialApi.bearer(token), null), "text", "timestamp", "permalink");
    }
}
