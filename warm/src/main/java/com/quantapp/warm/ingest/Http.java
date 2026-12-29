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
 * The only way the information layer touches the network: HTTPS only, short timeouts, a size cap, a
 * minimum gap between requests to the same host (public data sources ask for this), and an honest User-Agent.
 * Whatever comes back is data: it is parsed, never executed, and never trusted to say what to do.
 */
public class Http {
    /** What a source needs from the network; tests supply canned text instead. */
    @FunctionalInterface
    public interface Fetcher {
        String get(String url) throws IOException, InterruptedException;
    }

    private static final Duration TIMEOUT = Duration.ofSeconds(10);
    public static final int MAX_BYTES = 8 << 20;
    private final HttpClient client = HttpClient.newBuilder().connectTimeout(Duration.ofSeconds(5))
            .followRedirects(HttpClient.Redirect.NORMAL).build();
    /** Calls that carry a credential never follow a redirect: it could hand the credential to another host. */
    private final HttpClient authenticated = HttpClient.newBuilder().connectTimeout(Duration.ofSeconds(5))
            .followRedirects(HttpClient.Redirect.NEVER).build();
    private final String userAgent;
    private final long minGapMs;
    private final Map<String, Long> lastByHost = new HashMap<>();

    public Http(String userAgent, long minGapMs) {
        this.userAgent = userAgent;
        this.minGapMs = minGapMs;
    }

    public String get(String url) throws IOException, InterruptedException {
        return send(client, url, Map.of("Accept", "application/json, application/xml, text/xml, */*"), null);
    }

    /** A call with headers, for APIs that need a credential; a null body means GET, anything else is POSTed. */
    public String call(String url, Map<String, String> headers, String body) throws IOException, InterruptedException {
        return send(authenticated, url, headers, body);
    }

    private synchronized String send(HttpClient via, String url, Map<String, String> headers, String body) throws IOException, InterruptedException {
        URI uri = URI.create(url);
        if (!"https".equals(uri.getScheme())) throw new IOException("only https is fetched: " + uri.getHost());
        long wait = lastByHost.getOrDefault(uri.getHost(), 0L) + minGapMs - System.currentTimeMillis();
        if (wait > 0) Thread.sleep(wait);
        lastByHost.put(uri.getHost(), System.currentTimeMillis());
        HttpRequest.Builder req = HttpRequest.newBuilder(uri).timeout(TIMEOUT).header("User-Agent", userAgent);
        headers.forEach(req::header);
        if (body != null) req.POST(HttpRequest.BodyPublishers.ofString(body));
        HttpResponse<byte[]> r = via.send(req.build(), HttpResponse.BodyHandlers.ofByteArray());
        if (r.statusCode() != 200) throw new IOException("HTTP " + r.statusCode() + " from " + uri.getHost());
        if (r.body().length > MAX_BYTES) throw new IOException("response too large from " + uri.getHost());
        return new String(r.body(), java.nio.charset.StandardCharsets.UTF_8);
    }
}
