package com.quantapp.warm.alert;

import com.quantapp.warm.json.Json;

import java.io.IOException;
import java.net.URI;
import java.net.http.*;
import java.nio.charset.StandardCharsets;
import java.time.Duration;
import java.util.*;

/** The two HTTP sinks: a generic JSON webhook, and an ntfy-style push topic (text body, title and priority headers). */
public final class HttpSinks {
    private HttpSinks() {}

    // Redirects are not followed: a token must only ever go to the host that was configured.
    private static final HttpClient CLIENT = HttpClient.newBuilder().connectTimeout(Duration.ofSeconds(3))
            .followRedirects(HttpClient.Redirect.NEVER).version(HttpClient.Version.HTTP_1_1).build();

    static URI checked(String url) {
        URI u = URI.create(url.trim());
        String h = u.getHost();
        boolean local = "localhost".equals(h) || "127.0.0.1".equals(h) || "[::1]".equals(h);
        if (h == null || !("https".equals(u.getScheme()) || ("http".equals(u.getScheme()) && local)))
            throw new IllegalArgumentException("alert URLs must be https (http only to this machine)");
        return u;
    }

    private static void post(HttpRequest.Builder b, String auth) throws IOException, InterruptedException {
        if (auth != null && !auth.isBlank()) b.header("Authorization", auth.trim());
        HttpResponse<Void> r = CLIENT.send(b.timeout(Duration.ofSeconds(5)).build(), HttpResponse.BodyHandlers.discarding());
        if (r.statusCode() / 100 != 2) throw new IOException("HTTP " + r.statusCode());
    }

    public static AlertSink webhook(String url, String auth) {
        URI u = checked(url);
        return new AlertSink() {
            @Override public String describe() { return "webhook " + u.getHost(); }
            @Override public void send(Alert a) throws IOException, InterruptedException {
                String body = Json.object("source", "quant-app", "severity", a.severity(), "kind", a.kind(), "title", a.title(),
                        "text", a.text(), "wallMs", a.wallMs());
                post(HttpRequest.newBuilder(u).header("Content-Type", "application/json")
                        .POST(HttpRequest.BodyPublishers.ofString(body, StandardCharsets.UTF_8)), auth);
            }
        };
    }

    public static AlertSink ntfy(String topicUrl, String token) {
        URI u = checked(topicUrl);
        return new AlertSink() {
            @Override public String describe() { return "ntfy " + u.getHost(); }
            @Override public void send(Alert a) throws IOException, InterruptedException {
                boolean crit = Alert.CRITICAL.equals(a.severity());
                post(HttpRequest.newBuilder(u).header("Title", a.title().replaceAll("[^\\x20-\\x7e]", "?"))
                        .header("Priority", crit ? "urgent" : "high").header("Tags", crit ? "rotating_light" : "warning")
                        .POST(HttpRequest.BodyPublishers.ofString(a.text(), StandardCharsets.UTF_8)),
                        token == null || token.isBlank() ? null : "Bearer " + token.trim());
            }
        };
    }

    /** Sinks from a properties file, each value overridable by an environment variable. None configured = alerts off. */
    public static List<AlertSink> fromConfig(Properties p, Map<String, String> env) {
        List<AlertSink> out = new ArrayList<>();
        String wh = env.getOrDefault("QA_ALERT_WEBHOOK_URL", p.getProperty("webhook.url", ""));
        String nt = env.getOrDefault("QA_ALERT_NTFY_URL", p.getProperty("ntfy.url", ""));
        if (!wh.isBlank()) out.add(webhook(wh, env.getOrDefault("QA_ALERT_WEBHOOK_AUTH", p.getProperty("webhook.authorization", ""))));
        if (!nt.isBlank()) out.add(ntfy(nt, env.getOrDefault("QA_ALERT_NTFY_TOKEN", p.getProperty("ntfy.token", ""))));
        return out;
    }
}
