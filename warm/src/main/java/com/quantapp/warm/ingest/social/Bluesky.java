package com.quantapp.warm.ingest.social;

import com.quantapp.warm.ingest.social.SocialApi.Caller;
import com.quantapp.warm.json.Json;

import java.util.ArrayList;
import java.util.List;
import java.util.Map;

/** Bluesky post search, signed in with an app password (never the account's own password). */
public final class Bluesky implements SocialPlatform {
    private static final String XRPC = "https://bsky.social/xrpc/";
    private static final long SESSION_LIFE_MS = 60 * 60_000L;
    private final Caller http;
    private final String handle, appPassword;
    private String session;
    private long sessionUntilMs;

    public Bluesky(Caller http, String handle, String appPassword) {
        this.http = http;
        this.handle = handle;
        this.appPassword = appPassword;
    }

    @Override public String name() { return "bluesky"; }
    @Override public int intervalSeconds() { return 10; }

    @Override
    public List<SocialPost> latest(Topic topic, long nowMs) throws Exception {
        if (nowMs >= sessionUntilMs) {
            session = SocialApi.required(http.call(XRPC + "com.atproto.server.createSession", Map.of("Content-Type", "application/json"),
                    Json.object("identifier", handle, "password", appPassword)), "accessJwt", name());
            sessionUntilMs = nowMs + SESSION_LIFE_MS;
        }
        return parse(http.call(XRPC + "app.bsky.feed.searchPosts?sort=latest&limit=50&q=" + SocialApi.enc("\"" + topic.phrase() + "\""), SocialApi.bearer(session), null));
    }

    static List<SocialPost> parse(String json) {
        List<SocialPost> out = new ArrayList<>();
        for (Map<?, ?> p : SocialApi.objects(json, "posts")) {
            String uri = SocialApi.text(p, "uri");  // at://<account>/app.bsky.feed.post/<key>
            // indexedAt is the server's clock; createdAt is whatever the author's program claims
            out.add(new SocialPost(uri, SocialApi.time(p, "indexedAt"), SocialApi.text(SocialApi.object(p, "record"), "text"),
                    uri.replace("at://", "https://bsky.app/profile/").replace("/app.bsky.feed.post/", "/post/")));
        }
        return out;
    }
}
