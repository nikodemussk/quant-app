package com.quantapp.warm.ingest.social;

/** One public post. The author is deliberately left out: the desk needs to know how much is said, not by whom. */
public record SocialPost(String id, long publishedMs, String text, String url) {}
