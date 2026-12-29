package com.quantapp.warm.app;

import com.quantapp.warm.ingest.InfoEvent;
import com.quantapp.warm.ingest.Source;

import java.util.HashMap;
import java.util.List;
import java.util.Map;

/**
 * Polls every configured source once and prints what came back: the first live test of the feeds on this PC.
 *   java -cp bin\warm\quant-warm.jar com.quantapp.warm.app.IngestCheck [--sec-user-agent "Your Name you@example.com"]
 * Sources that rotate through companies (EDGAR, GDELT) are polled three times.
 */
public final class IngestCheck {
    public static void main(String[] args) throws Exception {
        Map<String, String> a = new HashMap<>();
        for (int i = 0; i + 1 < args.length; i += 2) a.put(args[i], args[i + 1]);
        List<Source> sources = IngestSetup.sources(a, System::currentTimeMillis, true);
        if (!a.containsKey("--sec-user-agent") && System.getenv("QA_SEC_USER_AGENT") == null)
            System.out.println("note: SEC sources are off; pass --sec-user-agent \"Name email\" (the SEC requires it) to test them\n");
        int failed = 0;
        for (Source s : sources) {
            int rounds = s.name().startsWith("sec-edgar") || s.name().startsWith("gdelt") ? 3 : 1;
            int n = 0;
            String err = null, first = null;
            for (int r = 0; r < rounds; r++) {
                try {
                    List<InfoEvent> ev = s.poll(System.currentTimeMillis());
                    n += ev.size();
                    if (first == null && !ev.isEmpty()) first = ev.get(0).kind() + " " + (ev.get(0).marketWide() ? "ALL" : ev.get(0).symbol()) + ": " + ev.get(0).headline();
                } catch (Exception e) {
                    err = e.getClass().getSimpleName() + ": " + e.getMessage();
                }
            }
            if (err != null) failed++;
            System.out.printf("%-16s %s  %d events%s%n", s.name(), err == null ? "OK  " : "FAIL", n, err != null ? "  (" + err + ")" : first != null ? "  e.g. " + first : "");
        }
        System.out.println(failed == 0 ? "\nall sources answered" : "\n" + failed + " source(s) failed: check the URL in warm/config/feeds.csv or your network");
        System.exit(failed == 0 ? 0 : 1);
    }
}
