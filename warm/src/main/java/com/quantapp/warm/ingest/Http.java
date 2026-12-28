package com.quantapp.warm.ingest;

import java.io.IOException;
import java.net.URI;
import java.net.http.HttpClient;
import java.net.http.HttpRequest;
import java.net.http.HttpResponse;
import java.time.Duration;
import java.util.HashMap;
import java.util.Map;

/**
 * The only way the information layer touches the network: HTTPS GET only, short timeouts, a size cap, a
 * minimum gap between requests to the same host (public data sources ask for this), and an honest User-Agent.
 * Whatever comes back is data: it is parsed, never executed, and never trusted to say what to do.
 */
public class Http {
    /** What a source needs from the network; tests supply canned text instead. */
    @FunctionalInterface
    public interface Fetcher {
        String get(String url) throws IOException, InterruptedException;
    }

    public static final int MAX_BYTES = 8 << 20;
    private final HttpClient client = HttpClient.newBuilder().connectTimeout(Duration.ofSeconds(5))
            .followRedirects(HttpClient.Redirect.NORMAL).build();
    private final String userAgent;
    private final long minGapMs;
    private final Map<String, Long> lastByHost = new HashMap<>();

    public Http(String userAgent, long minGapMs) {
        this.userAgent = userAgent;
        this.minGapMs = minGapMs;
    }

    public synchronized String get(String url) throws IOException, InterruptedException {
        URI uri = URI.create(url);
        if (!"https".equals(uri.getScheme())) throw new IOException("only https is fetched: " + url);
        long wait = lastByHost.getOrDefault(uri.getHost(), 0L) + minGapMs - System.currentTimeMillis();
        if (wait > 0) Thread.sleep(wait);
        lastByHost.put(uri.getHost(), System.currentTimeMillis());
        HttpRequest req = HttpRequest.newBuilder(uri).timeout(Duration.ofSeconds(10)).header("User-Agent", userAgent)
                .header("Accept", "application/json, application/xml, text/xml, */*").GET().build();
        HttpResponse<byte[]> r = client.send(req, HttpResponse.BodyHandlers.ofByteArray());
        if (r.statusCode() != 200) throw new IOException("HTTP " + r.statusCode() + " from " + uri.getHost());
        if (r.body().length > MAX_BYTES) throw new IOException("response too large from " + uri.getHost());
        return new String(r.body(), java.nio.charset.StandardCharsets.UTF_8);
    }
}
