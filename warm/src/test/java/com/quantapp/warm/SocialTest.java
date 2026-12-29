package com.quantapp.warm;

import com.quantapp.warm.ingest.AttentionMonitor;
import com.quantapp.warm.ingest.EventRules;
import com.quantapp.warm.ingest.InfoEvent;
import com.quantapp.warm.ingest.Source;
import com.quantapp.warm.ingest.social.*;
import com.quantapp.warm.json.Json;

import java.util.*;

/** Social sources on canned answers in each API's documented shape: no network, no keys. */
public final class SocialTest {
    private static final long NOW = java.time.Instant.parse("2026-12-10T15:00:00Z").toEpochMilli(), MINUTE = 60_000L;
    private static int passed, failed;

    private static void check(boolean ok, String what) {
        if (ok) passed++;
        else { failed++; System.out.println("  FAIL: " + what); }
    }

    /** Answers by the first matching piece of the URL and remembers what was asked. */
    private static final class Canned implements SocialApi.Caller {
        final Map<String, String> answers = new LinkedHashMap<>();
        final List<String> urls = new ArrayList<>();
        final List<Map<String, String>> headers = new ArrayList<>();

        Canned on(String part, String answer) { answers.put(part, answer); return this; }

        @Override public String call(String url, Map<String, String> h, String body) {
            urls.add(url);
            headers.add(h);
            return answers.entrySet().stream().filter(e -> url.contains(e.getKey())).findFirst().orElseThrow().getValue();
        }
    }

    public static void main(String[] args) throws Exception {
        platforms();
        credentials();
        budget();
        attention();
        archive();
        System.out.printf("SocialTest: %d checks passed, %d failed%n", passed, failed);
        if (failed > 0) System.exit(1);
    }

    private static void one(SocialPlatform p, String id, String text, String url) throws Exception {
        List<SocialPost> posts = p.latest(new Topic("INTC", "Intel"), NOW);
        check(posts.size() == 1 && posts.get(0).equals(new SocialPost(id, NOW - MINUTE, text, url)), p.name() + ": " + posts);
    }

    private static void platforms() throws Exception {
        one(new Reddit(new Canned().on("access_token", "{\"access_token\":\"t\"}").on("/search", "{\"data\":{\"children\":[{\"data\":{\"name\":\"t3_1\",\"created_utc\":"
                + (NOW - MINUTE) / 1000 + ".0,\"title\":\"Intel stock\",\"permalink\":\"/r/stocks/1/\",\"author\":\"someone\"}}]}}"), "i", "s"), "t3_1", "Intel stock", "https://www.reddit.com/r/stocks/1/");
        one(new XSearch(new Canned().on("api.x.com", "{\"data\":[{\"id\":\"7\",\"text\":\"$INTC up\",\"created_at\":\"2026-12-10T14:59:00.000Z\"}]}"), "t"),
                "7", "$INTC up", "https://x.com/i/web/status/7");
        one(new Threads(new Canned().on("keyword_search", "{\"data\":[{\"id\":\"8\",\"text\":\"hi\",\"timestamp\":\"2026-12-10T14:59:00+0000\",\"permalink\":\"https://t/8\"}]}"), "t"), "8", "hi", "https://t/8");
        one(new Instagram(new Canned().on("ig_hashtag_search", "{\"data\":[{\"id\":\"17\"}]}").on("/17/recent_media",
                "{\"data\":[{\"id\":\"9\",\"caption\":\"chip\",\"timestamp\":\"2026-12-10T14:59:00+0000\",\"permalink\":\"https://i/9\"}]}"), "t", "u"), "9", "chip", "https://i/9");
        one(new FacebookPages(new Canned().on("/Intel/posts", "{\"data\":[{\"id\":\"3\",\"message\":\"news\",\"created_time\":\"2026-12-10T14:59:00+0000\",\"permalink_url\":\"https://f/3\"}]}"),
                "t", Map.of("INTC", "Intel")), "3", "news", "https://f/3");
        one(new Bluesky(new Canned().on("createSession", "{\"accessJwt\":\"j\"}").on("searchPosts",
                "{\"posts\":[{\"uri\":\"at://did:plc:a/app.bsky.feed.post/k\",\"record\":{\"text\":\"Intel\"},\"indexedAt\":\"2026-12-10T14:59:00.000Z\"}]}"), "h", "p"),
                "at://did:plc:a/app.bsky.feed.post/k", "Intel", "https://bsky.app/profile/did:plc:a/post/k");
        one(new Mastodon(new Canned().on("/tag/intelstock", "[{\"id\":\"5\",\"created_at\":\"2026-12-10T14:59:00.000Z\",\"content\":\"<p>Intel\",\"url\":\"https://m/5\"}]"), "mastodon.example"),
                "5", " Intel", "https://m/5");
        one(new YouTube(new Canned().on("youtube/v3/search", "{\"items\":[{\"id\":{\"videoId\":\"v\"},\"snippet\":{\"title\":\"Intel\",\"publishedAt\":\"2026-12-10T14:59:00Z\"}}]}"), "k"),
                "v", "Intel", "https://www.youtube.com/watch?v=v");
        check(new XSearch(new Canned().on("api.x.com", "{\"meta\":{\"result_count\":0}}"), "t").latest(new Topic("F", "Ford"), NOW).isEmpty(), "no results is not an error");
    }

    private static void credentials() throws Exception {
        Properties p = new Properties();
        Canned http = new Canned().on("", "{}");
        check(SocialSetup.sources(p, Map.of(), http, Map.of("INTC", "Intel")).isEmpty(), "no keys: nothing is switched on");
        p.setProperty("x.bearer.token", "from-file");
        List<Source> on = SocialSetup.sources(p, Map.of("QA_SOCIAL_X_BEARER_TOKEN", "SECRET", "QA_SOCIAL_THREADS_TOKEN", "SECRET"), http, Map.of("INTC", "Intel"));
        check(on.stream().map(Source::name).toList().equals(List.of("x", "threads")), "only platforms with keys");
        for (Source s : on) s.poll(NOW);
        check(http.headers.stream().allMatch(h -> "Bearer SECRET".equals(h.get("Authorization"))), "the environment wins over the file");
        check(http.urls.stream().noneMatch(u -> u.contains("SECRET")), "a token never appears in a URL");
        boolean refused = false;
        try { new Mastodon(http, "evil.example/x?"); } catch (IllegalArgumentException e) { refused = true; }
        check(refused, "a Mastodon host that is not a plain name is refused");
        Instagram ig = new Instagram(http, "t", "u");
        long covered = java.util.stream.IntStream.range(0, 50).filter(i -> ig.covers(new Topic("S" + i, "N" + i))).count();
        check(covered == 30 && ig.covers(new Topic("S0", "N0")) && !ig.covers(new Topic("S40", "N40")), "Instagram stays within 30 hashtags");
    }

    private static void budget() throws Exception {
        Canned http = new Canned().on("", "{}");
        SocialSource s = new SocialSource(new XSearch(http, "t"), List.of(new Topic("INTC", "Intel"), new Topic("F", "Ford")), 3);
        for (int i = 0; i < 10; i++) s.poll(NOW);
        check(http.urls.size() == 3, "the daily budget holds: " + http.urls.size());
        s.poll(NOW + 24 * 60 * MINUTE);
        check(http.urls.size() == 4, "a new day has a new budget");
    }

    private static InfoEvent post(String text, int i, long at) {
        return new InfoEvent("x:INTC:" + at + ":" + i, at, at, "x", InfoEvent.Kind.SOCIAL, "INTC", text, "", -1, false, "");
    }

    /** letters only: digits do not make a text different */
    private static String word(int i) { return "w" + (char) ('a' + i % 26) + (char) ('a' + i / 26 % 26); }

    private static int levelAfter(int posts, boolean sameText) {
        EventRules rules = new EventRules(0.4);
        for (int m = 60; m > 10; m--) rules.onEvent(post(word(m), m, NOW - m * MINUTE), NOW - m * MINUTE);  // one a minute
        for (int i = 0; i < posts; i++) rules.onEvent(post(sameText ? "buy now " + i : word(100 + i), i, NOW), NOW);
        check(rules.bias("INTC", NOW) == 0, "posts never move the price we quote");
        return rules.effective("INTC", NOW).level();
    }

    private static void attention() {
        check(levelAfter(60, false) == 1, "far more posts than usual: caution");
        check(levelAfter(20, false) == 0, "somewhat more than usual: nothing");
        check(levelAfter(500, true) == 0, "one text sent 500 times is one voice");
        AttentionMonitor fresh = new AttentionMonitor();
        boolean burst = false;
        for (int i = 0; i < 100; i++) burst |= fresh.onPost("F", word(i), NOW, NOW);
        check(!burst, "no judgement before there is something to compare with");
    }

    private static void archive() {
        String stored = Json.write(post("someone's own words", 1, NOW).archivable());
        check(!stored.contains("own words") && stored.contains("INTC"), "a post's text is not stored: " + stored);
    }

    private SocialTest() {}
}
