package com.quantapp.warm.ingest;

import com.quantapp.warm.ingest.InfoEvent.Kind;

import java.io.IOException;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.*;
import java.util.function.LongSupplier;

/** Builds the sources from the config files and command-line options (the composition root of the information layer). */
public final class IngestSetup {
    private IngestSetup() {}

    public static Map<String, String> queries(Path csv) throws IOException {
        Map<String, String> m = new LinkedHashMap<>();
        if (!Files.exists(csv)) return m;
        for (String line : Files.readAllLines(csv)) {
            if (line.isBlank() || line.startsWith("#")) continue;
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
        List<Source> out = new ArrayList<>();
        Path replay = Path.of(a.getOrDefault("--replay-events", "warm/config/replay_events.csv"));
        out.add(new Sources.Calendar("replay-calendar", Sources.Calendar.load(replay), replayClockMs));
        out.add(new Sources.Calendar("calendar", Sources.Calendar.load(Path.of(a.getOrDefault("--calendar", "warm/config/calendar.csv"))), System::currentTimeMillis));
        if (!network) return out;
        Map<String, String> q = queries(Path.of(a.getOrDefault("--news-queries", "warm/config/news_queries.csv")));
        List<String> symbols = new ArrayList<>();
        if (a.containsKey("--ingest-symbols")) symbols.addAll(Arrays.asList(a.get("--ingest-symbols").split(",")));
        else {  // everything in the reference data
            Path inst = Path.of(a.getOrDefault("--instruments", "warm/config/instruments.csv"));
            if (Files.exists(inst))
                for (String line : Files.readAllLines(inst))
                    if (!line.isBlank() && !line.startsWith("#") && !line.startsWith("symbol,")) symbols.add(line.split(",", 2)[0].trim());
        }
        q.keySet().retainAll(symbols);
        // The SEC asks every client to say who it is; without that we do not call it.
        String secAgent = a.getOrDefault("--sec-user-agent", System.getenv().getOrDefault("QA_SEC_USER_AGENT", ""));
        Http plain = new Http("quant-app-desk/1.0 (research; local use)", 5_000);
        if (!secAgent.isBlank()) {
            Http sec = new Http(secAgent, 500);
            out.add(new Sources.Edgar(sec::get, symbols, 24 * 3_600_000L));
        }
        out.add(new Sources.Halts(plain::get, symbols));
        out.add(new Sources.Gdelt(plain::get, q));
        Path feeds = Path.of(a.getOrDefault("--feeds", "warm/config/feeds.csv"));
        if (Files.exists(feeds))
            for (String line : Files.readAllLines(feeds)) {
                if (line.isBlank() || line.startsWith("#")) continue;
                String[] f = line.split(",", 3);
                if (f.length < 3) continue;
                boolean secHost = f[2].contains("sec.gov");
                if (secHost && secAgent.isBlank()) continue;
                Http h = secHost ? new Http(secAgent, 500) : plain;
                out.add(new Sources.Rss(h::get, f[0].trim(), Kind.valueOf(f[1].trim()), f[2].trim(), q));
            }
        return out;
    }
}
