package com.quantapp.warm.refdata;

import com.quantapp.warm.model.Model.SymbolInfo;

import java.io.IOException;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.*;

/**
 * Reference Data context: what each instrument is. The engine announces its symbols (SymbolInfo); the
 * instruments file adds what the engine does not need on the hot path (name, venue, sector, notional
 * limits). A symbol the engine trades but the file does not know is reported, not guessed.
 */
public final class ReferenceData {
    public record Instrument(String symbol, String name, String venue, String currency, long tick, long lot,
                             double maxGrossUsd) {}

    private final Map<String, Instrument> fromFile = new HashMap<>();
    private final Map<Integer, Instrument> bySymId = new TreeMap<>();
    private final List<String> warnings = new ArrayList<>();

    public static ReferenceData load(Path csv) throws IOException {
        ReferenceData r = new ReferenceData();
        if (csv != null && Files.exists(csv)) {
            for (String line : Files.readAllLines(csv)) {
                if (line.isBlank() || line.startsWith("#") || line.startsWith("symbol,")) continue;
                String[] f = line.split(",", -1);
                if (f.length < 7) { r.warnings.add("bad instruments line: " + line); continue; }
                r.fromFile.put(f[0].trim(), new Instrument(f[0].trim(), f[1].trim(), f[2].trim(), f[3].trim(),
                        Long.parseLong(f[4].trim()), Long.parseLong(f[5].trim()), Double.parseDouble(f[6].trim())));
            }
        }
        return r;
    }

    /** Called when the engine announces a symbol. */
    public Instrument onSymbol(SymbolInfo s) {
        Instrument known = fromFile.get(s.symbol());
        Instrument i;
        if (known == null) {
            warnings.add(s.symbol() + " is not in the instruments file; using the engine's tick and lot");
            i = new Instrument(s.symbol(), s.symbol(), "?", "USD", s.tick(), s.lot(), 1_000_000);
        } else {
            if (known.tick() != s.tick() || known.lot() != s.lot())
                warnings.add(s.symbol() + ": engine tick/lot " + s.tick() + "/" + s.lot() + " differ from reference "
                        + known.tick() + "/" + known.lot());
            i = known;
        }
        bySymId.put(s.symId(), i);
        return i;
    }

    public Instrument bySymId(int id) { return bySymId.get(id); }
    public Map<Integer, Instrument> all() { return Collections.unmodifiableMap(bySymId); }
    public List<String> warnings() { return Collections.unmodifiableList(warnings); }
}
