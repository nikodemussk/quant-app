package com.quantapp.warm.ingest;

import com.quantapp.warm.ingest.InfoEvent.Kind;

import java.nio.file.Files;
import java.nio.file.Path;
import java.time.LocalDate;
import java.time.LocalDateTime;
import java.time.LocalTime;
import java.time.ZoneId;
import java.util.ArrayList;
import java.util.List;
import java.util.function.LongSupplier;

/**
 * Scheduled events from a CSV file: local date, local time, time zone, scope (ALL or a symbol), kind, level
 * (1 caution, 2 pause), minutes before, minutes after, title. An event is emitted when its window opens, on
 * the supplied clock: the wall clock when trading live, the replayed exchange clock in a replay.
 */
public final class Calendar implements Source {
    public record Entry(long atMs, String scope, Kind kind, int level, int beforeMin, int afterMin, String title) {}

    private final String name;
    private final List<Entry> entries;
    private final LongSupplier clockMs;

    public Calendar(String name, List<Entry> entries, LongSupplier clockMs) {
        this.name = name;
        this.entries = entries;
        this.clockMs = clockMs;
    }

    public static List<Entry> load(Path csv) throws java.io.IOException {
        List<Entry> out = new ArrayList<>();
        if (csv == null || !Files.exists(csv)) return out;
        for (String line : Files.readAllLines(csv)) {
            if (line.isBlank() || line.startsWith("#") || line.startsWith("date,")) continue;
            String[] f = line.split(",", 9);
            if (f.length < 9) continue;
            long at = LocalDateTime.of(LocalDate.parse(f[0].trim()), LocalTime.parse(f[1].trim())).atZone(ZoneId.of(f[2].trim())).toInstant().toEpochMilli();
            out.add(new Entry(at, f[3].trim(), Kind.valueOf(f[4].trim()), Integer.parseInt(f[5].trim()), Integer.parseInt(f[6].trim()),
                    Integer.parseInt(f[7].trim()), f[8].trim()));
        }
        return out;
    }

    @Override public String name() { return name; }
    @Override public int intervalSeconds() { return 1; }

    @Override
    public List<InfoEvent> poll(long wallMs) {
        long now = clockMs.getAsLong();
        List<InfoEvent> out = new ArrayList<>();
        if (now <= 0) return out;
        for (Entry e : entries) {
            long open = e.atMs() - e.beforeMin() * 60_000L, close = e.atMs() + e.afterMin() * 60_000L;
            if (now >= open && now < close)
                out.add(new InfoEvent(name + ":" + e.atMs() + ":" + e.scope() + ":" + e.title(), open, now, name, e.kind(),
                        "ALL".equalsIgnoreCase(e.scope()) ? "" : e.scope(), e.title(), "", 0, true,
                        "level=" + e.level() + "|until=" + close));
        }
        return out;
    }
}
