package com.quantapp.warm.ingest.social;

import java.util.List;

/** Instagram, Facebook and Threads answer in one shape with different field names. */
final class MetaGraph {
    static final String URL = "https://graph.facebook.com/v24.0/";

    private MetaGraph() {}

    static List<SocialPost> posts(String json, String text, String time, String link) {
        return SocialApi.objects(json, "data").stream().map(d -> new SocialPost(SocialApi.text(d, "id"), SocialApi.time(d, time),
                SocialApi.text(d, text), SocialApi.text(d, link))).toList();
    }
}
