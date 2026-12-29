package com.quantapp.warm.app;

import com.quantapp.warm.ingest.Calendar;
import com.quantapp.warm.ingest.Edgar;
import com.quantapp.warm.ingest.Gdelt;
import com.quantapp.warm.ingest.Halts;
import com.quantapp.warm.ingest.Http;
import com.quantapp.warm.ingest.InfoEvent.Kind;
import com.quantapp.warm.ingest.Rss;
import com.quantapp.warm.ingest.Source;
import com.quantapp.warm.ingest.social.SocialSetup;

import java.io.IOException;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.*;
import java.util.function.LongSupplier;

/** Builds the sources from the config files and command-line options (the composition root of the information layer). */
public final class IngestSetup {
    private static final String USER_AGENT = "quant-app-desk/1.0 (research; local use)";

    private IngestSetup() {}

    public static Map<String, String> queries(Path csv) throws IOException {
        Map<String, String> m = new LinkedHashMap<>();
        for (String line : rows(csv)) {
            String[] f = line.split(",", 2);
            if (f.length == 2) m.put(f[0].trim(), f[1].trim());
        }
        return m;
    }

    /**
     * @param replayClockMs the replayed day's clock (epoch ms), for the replay calendar
     * @param network       false leaves out every source that needs the internet
     */
    public static List<Source> sources(Map<String, String> a, LongSupplier replayClockMs, boolean network) throws IOException {
        List<Source> out = new ArrayList<>(calendars(a, replayClockMs));
        if (!network) return out;
        List<String> symbols = symbols(a);
        Map<String, String> companies = queries(Path.of(a.getOrDefault("--news-queries", "warm/config/news_queries.csv")));
        companies.keySet().retainAll(symbols);
        // The SEC asks every client to say who it is; without that we do not call it.
        String secAgent = a.getOrDefault("--sec-user-agent", System.getenv().getOrDefault("QA_SEC_USER_AGENT", ""));
        Http plain = new Http(USER_AGENT, 5_000), sec = secAgent.isBlank() ? null : new Http(secAgent, 500);
        if (sec != null) out.add(new Edgar(sec::get, symbols, 24 * 3_600_000L));
        out.add(new Halts(plain::get, symbols));
        out.add(new Gdelt(plain::get, companies));
        out.addAll(feeds(Path.of(a.getOrDefault("--feeds", "warm/config/feeds.csv")), plain, sec, companies));
        out.addAll(SocialSetup.sources(properties(a.get("--social")), System.getenv(), new Http(USER_AGENT, 1_000)::call, companies));
        return out;
    }

    private static List<Source> calendars(Map<String, String> a, LongSupplier replayClockMs) throws IOException {
        Path replay = Path.of(a.getOrDefault("--replay-events", "warm/config/replay_events.csv"));
        Path live = Path.of(a.getOrDefault("--calendar", "warm/config/calendar.csv"));
        return List.of(new Calendar("replay-calendar", Calendar.load(replay), replayClockMs),
                new Calendar("calendar", Calendar.load(live), System::currentTimeMillis));
    }

    /** --ingest-symbols, or everything in the reference data. */
    private static List<String> symbols(Map<String, String> a) throws IOException {
        if (a.containsKey("--ingest-symbols")) return Arrays.asList(a.get("--ingest-symbols").split(","));
        return rows(Path.of(a.getOrDefault("--instruments", "warm/config/instruments.csv"))).stream()
                .filter(l -> !l.startsWith("symbol,")).map(l -> l.split(",", 2)[0].trim()).toList();
    }

    private static List<Source> feeds(Path csv, Http plain, Http sec, Map<String, String> companies) throws IOException {
        List<Source> out = new ArrayList<>();
        for (String line : rows(csv)) {
            String[] f = line.split(",", 3);
            if (f.length < 3) continue;
            Http http = f[2].contains("sec.gov") ? sec : plain;
            if (http != null) out.add(new Rss(http::get, f[0].trim(), Kind.valueOf(f[1].trim()), f[2].trim(), companies));
        }
        return out;
    }

    private static Properties properties(String file) throws IOException {
        Properties p = new Properties();
        if (file != null) try (var in = Files.newBufferedReader(Path.of(file))) { p.load(in); }
        return p;
    }

    /** The lines of a config file without blanks and comments; none when there is no file. */
    private static List<String> rows(Path csv) throws IOException {
        if (!Files.exists(csv)) return List.of();
        return Files.readAllLines(csv).stream().filter(l -> !l.isBlank() && !l.startsWith("#")).toList();
    }
}
