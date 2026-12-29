package com.quantapp.warm.ingest.social;

import com.quantapp.warm.ingest.Sources;
import com.quantapp.warm.web.Json;

import java.io.IOException;
import java.net.URLEncoder;
import java.nio.charset.StandardCharsets;
import java.util.List;
import java.util.Map;

/** What the platform adapters share: the authenticated call they need from the network, and reading JSON answers. */
public final class SocialApi {
    private SocialApi() {}

    /** An HTTPS call with headers; {@code body} null means GET. Tests answer it from recorded text. */
    @FunctionalInterface
    public interface Caller {
        String call(String url, Map<String, String> headers, String body) throws IOException, InterruptedException;
    }

    static Map<String, String> bearer(String token) { return Map.of("Authorization", "Bearer " + token); }

    static String enc(String s) { return URLEncoder.encode(s, StandardCharsets.UTF_8); }

    /** The objects of a JSON array found by walking {@code path} from the root; empty when it is not there. */
    static List<Map<?, ?>> objects(String json, String... path) {
        Object at = Json.parseObject(json);
        for (String key : path) at = at instanceof Map<?, ?> m ? m.get(key) : null;
        if (!(at instanceof List<?> list)) return List.of();
        return list.stream().<Map<?, ?>>mapMulti((o, out) -> { if (o instanceof Map<?, ?> m) out.accept(m); }).toList();
    }

    static Map<?, ?> object(Map<?, ?> m, String key) { return m.get(key) instanceof Map<?, ?> o ? o : Map.of(); }

    static String text(Map<?, ?> m, String key) { return m.get(key) instanceof String s ? s : ""; }

    static long time(Map<?, ?> m, String key) { return Sources.parseDate(text(m, key)); }

    static String required(String json, String key, String platform) throws IOException {
        String v = text(Json.parseObject(json), key);
        if (v.isEmpty()) throw new IOException(platform + " gave no " + key);
        return v;
    }
}
