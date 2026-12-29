package com.quantapp.warm.ingest.social;

import java.util.List;

/** Port: a network that can be asked for its latest public posts about a topic, through its official API. */
public interface SocialPlatform {
    String name();

    /** Seconds between requests, chosen to stay inside the platform's quota. */
    int intervalSeconds();

    /** Whether this platform can say anything about the topic (hashtag quotas, configured pages). */
    default boolean covers(Topic topic) { return true; }

    List<SocialPost> latest(Topic topic, long nowMs) throws Exception;
}
