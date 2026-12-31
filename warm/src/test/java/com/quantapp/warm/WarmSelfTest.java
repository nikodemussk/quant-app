package com.quantapp.warm;

import com.quantapp.warm.control.AuditLog;
import com.quantapp.warm.control.ControlPlane;
import com.quantapp.warm.ingest.*;
import com.quantapp.warm.ipc.MappedRing;
import com.quantapp.warm.ipc.RingCommands;
import com.quantapp.warm.ipc.Wire;
import com.quantapp.warm.model.Model.*;
import com.quantapp.warm.position.PositionKeeper;
import com.quantapp.warm.risk.RiskAggregator;
import com.quantapp.warm.tickstore.TickStore;
import com.quantapp.warm.json.Json;

import java.io.BufferedReader;
import java.io.InputStreamReader;
import java.net.ServerSocket;
import java.net.Socket;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.*;
import java.util.concurrent.atomic.AtomicReference;

/**
 * Self-test for the warm path, runnable with the JDK alone:
 *   java -cp out/classes:out/test-classes com.quantapp.warm.WarmSelfTest [codec DIR]
 * Without arguments it runs the unit cases. With "codec DIR" it plays the Java half of the cross-language
 * check with apps/ipc_selftest (run `ipc_selftest write DIR` before and `ipc_selftest check DIR` after).
 */
public final class WarmSelfTest {
    private static int passed, failed;

    private static final boolean VERBOSE = Boolean.getBoolean("verbose");  // -Dverbose=true lists every check

    private static void check(boolean ok, String what) {
        if (ok) { passed++; if (VERBOSE) System.out.println("  ok: " + what); }
        else { failed++; System.out.println("  FAIL: " + what); }
    }

    private static void expectThrows(Runnable r, String contains, String what) {
        try {
            r.run();
            check(false, what + " (no exception)");
        } catch (IllegalArgumentException e) {
            check(e.getMessage().contains(contains), what + " (message: " + e.getMessage() + ")");
        }
    }

    static Params sample() {
        return new Params(0.05, 300, 30, 0.5, 3, 0.5, 100, 1000, 1, 1_000_000, 1, 500, 500_000, 1000, 50, 200);
    }

    public static void main(String[] args) throws Exception {
        if (args.length == 2 && args[0].equals("codec")) { codec(Path.of(args[1])); return; }
        Path tmp = Files.createTempDirectory("warm-selftest");
        json();
        fourEyes(tmp);
        auditChain(tmp);
        reconciliation();
        aggregateRisk();
        tickStore(tmp);
        ringWrap(tmp);
        ingest(tmp);
        new HttpSecurityTest(WarmSelfTest::check).run(Files.createDirectories(tmp.resolve("http")));
        System.out.printf("WarmSelfTest: %d checks passed, %d failed%n", passed, failed);
        if (failed > 0) System.exit(1);
    }

    static void json() {
        Map<String, Object> m = Json.parseObject("{\"a\":1,\"b\":[true,null,\"x\\\"y\"],\"c\":{\"d\":-2.5e1}}");
        check(((Number) m.get("a")).longValue() == 1, "json integer");
        check(((List<?>) m.get("b")).get(2).equals("x\"y"), "json escaped string");
        check(((Number) ((Map<?, ?>) m.get("c")).get("d")).doubleValue() == -25.0, "json exponent");
        check(Json.write(Map.of("k", "a\nb")).equals("{\"k\":\"a\\nb\"}"), "json writer escapes");
        expectThrows(() -> Json.parseObject("{\"a\":1} x"), "trailing", "json rejects trailing garbage");
    }

    static void fourEyes(Path tmp) throws Exception {
        MappedRing ring = MappedRing.create(tmp.resolve("ctl4.ring"), 1 << 16);
        AuditLog audit = new AuditLog(tmp.resolve("audit4.log"));
        ControlPlane cp = new ControlPlane(new RingCommands(ring), audit);
        Params p = sample();
        // Lowering a limit or tuning the strategy applies at once.
        Object r = cp.changeParams("alice", 0, "INTC", p, Map.of("maxPosition", 500.0, "gamma", 0.1), "tighten");
        check(r instanceof ControlPlane.Command c && c.status() == ControlPlane.Status.SENT, "a decrease is sent at once");
        // Raising one needs a second person.
        Object q = cp.changeParams("alice", 0, "INTC", p, Map.of("maxPosition", 2000.0), "more room");
        check(q instanceof ControlPlane.Proposal pr && pr.status() == ControlPlane.Status.PENDING_APPROVAL
                && pr.raised().equals(List.of("maxPosition")), "an increase waits for approval");
        long id = ((ControlPlane.Proposal) q).id();
        expectThrows(() -> cp.approve(id, "ALICE"), "four eyes", "the proposer cannot approve");
        expectThrows(() -> cp.approve(id, "risk"), "cannot approve", "the system cannot approve");
        ControlPlane.Command c = cp.approve(id, "bob");
        check(c.status() == ControlPlane.Status.SENT, "a second person approves and it is sent");
        expectThrows(() -> cp.approve(id, "carol"), "no open proposal", "a proposal is approved once");
        expectThrows(() -> cp.rearm("bob", " ", 1), "reason", "re-arming needs a reason");
        expectThrows(() -> cp.rearm("risk", "auto", 1), "person", "the system cannot re-arm");
        expectThrows(() -> cp.enable("risk", 0, "INTC", true), "system", "the system cannot switch quoting on");
        expectThrows(() -> cp.kill("", "x"), "operator", "an operator name is required");
        check(cp.kill("risk", "drawdown").status() == ControlPlane.Status.SENT, "the system can trip the kill switch");
        cp.onAck(new CommandAck(c.seq(), 0, false, "quote size above the max order size"));
        check(cp.command(c.seq()).status() == ControlPlane.Status.REJECTED, "an engine rejection is recorded");
        // What reached the ring: decrease, approved increase, kill. The proposal itself sent nothing.
        List<Integer> types = new ArrayList<>();
        AtomicReference<Long> approvedQty = new AtomicReference<>();
        ring.read((t, b) -> {
            types.add(t);
            if (t == Wire.CMD_SET_PARAMS) approvedQty.set(b.getLong(16 + 56));  // maxPosition in the last params command
        }, 100);
        check(approvedQty.get() == 2000L, "the approved command carries the proposed value");
        check(types.equals(List.of(Wire.CMD_SET_PARAMS, Wire.CMD_SET_PARAMS, Wire.CMD_KILL)), "ring holds exactly the sent commands: " + types);
        audit.close();
        ring.close();
    }

    static void auditChain(Path tmp) throws Exception {
        Path f = tmp.resolve("audit-chain.log");
        try (AuditLog a = new AuditLog(f)) {
            a.record("alice", "kill", "test", "sent");
            a.record("bob", "rearm", "checked the book", "sent");
        }
        try (AuditLog a = new AuditLog(f)) {  // reopening continues the chain
            a.record("carol", "params", "INTC gamma 0.05 -> 0.1", "sent");
        }
        check(AuditLog.verify(f) == null, "an untouched audit log verifies");
        List<String> lines = new ArrayList<>(Files.readAllLines(f));
        lines.set(1, lines.get(1).replace("checked the book", "did not check"));
        Path g = tmp.resolve("audit-tampered.log");
        Files.write(g, lines);
        String v = AuditLog.verify(g);
        check(v != null && v.startsWith("line 2"), "an edited line is found: " + v);
        lines = new ArrayList<>(Files.readAllLines(f));
        lines.remove(1);
        Files.write(g, lines);
        v = AuditLog.verify(g);
        check(v != null && v.startsWith("line 2"), "a deleted line is found: " + v);
    }

    static void reconciliation() {
        PositionKeeper k = new PositionKeeper(-0.0020, 0.0030);
        k.onFill(new Fill(1, 0, true, false, 1_000_000, 300, 300));   // buy 300 @ 100.00, maker
        k.onFill(new Fill(2, 0, false, true, 1_000_100, 100, 200));   // sell 100 @ 100.01, taker
        PositionKeeper.Book b = k.book(0);
        check(b.position == 200, "position from fills");
        // cash -30000 + 10001 = -19999; fees -0.6 + 0.3 = -0.3; mark 100.005 -> 200 * 100.005 = 20001
        double expect = -19_999 + 20_001 - (-0.3);
        Snapshot s = new Snapshot(3, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 200, expect, -0.3, 1_000_050, 0, 0, 0, 0, 2, 300, 100);
        check(k.reconcile(s).isEmpty(), "warm and engine agree");
        Snapshot wrong = new Snapshot(4, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 100, expect, -0.3, 1_000_050, 0, 0, 0, 0, 2, 300, 100);
        check(k.reconcile(wrong).map(x -> x.what().equals("position")).orElse(false), "a position break is reported");
        Snapshot early = new Snapshot(5, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 300, 0, 0, 1_000_050, 0, 0, 0, 0, 3, 0, 0);
        check(k.reconcile(early).isEmpty(), "no comparison until the warm side has seen the same fills");
    }

    static void aggregateRisk() {
        RiskAggregator r = new RiskAggregator(new RiskAggregator.Limits(1e6, 1e6, 100, 1e9));
        Snapshot up = new Snapshot(1, 1_000_000_000L, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 100, 150.0, 0, 1_000_000, 0, 0, 0, 0, 0, 0, 0);
        check(r.onSnapshot(up) == null, "no breach while making money");
        Snapshot down = new Snapshot(2, 2_000_000_000L, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 100, 40.0, 0, 1_000_000, 0, 0, 0, 0, 0, 0, 0);
        String b = r.onSnapshot(down);
        check(b != null && b.startsWith("drawdown"), "a 110 drawdown breaches a 100 limit: " + b);
        r.resetPeak();
        check(r.onSnapshot(down) == null, "after a re-arm the drawdown restarts from there");
        Snapshot big = new Snapshot(3, 3_000_000_000L, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 20_000, 40.0, 0, 1_000_000, 0, 0, 0, 0, 0, 0, 0);
        String g = r.onSnapshot(big);
        check(g != null && g.startsWith("gross"), "20,100 shares at $100 breach a $1m gross limit: " + g);
    }

    static void tickStore(Path tmp) throws Exception {
        String line = TickStore.Ilp.fill("BRK B", 1_548_858_600_000_000_000L, true, false, 100.01, 200, 300);
        check(line.equals("fills,symbol=BRK\\ B,side=buy,liquidity=make price=100.010000,qty=200i,position=300i 1548858600000000000\n"),
                "ILP fill line: " + line);
        check(TickStore.Ilp.event("X", 1, "risk", "a \"quoted\" text").contains("text=\"a \\\"quoted\\\" text\""), "ILP string escaping");
        // A QuestDB that isn't there falls back to the file store.
        TickStore.FileStore files = new TickStore.FileStore(tmp.resolve("ticks"));
        int closedPort;
        try (ServerSocket s = new ServerSocket(0)) { closedPort = s.getLocalPort(); }
        TickStore.QuestDbStore q = new TickStore.QuestDbStore("127.0.0.1", closedPort, files);
        check(q.describe().contains("not reachable"), "falls back when QuestDB is down: " + q.describe());
        q.fill("INTC", 1, true, false, 50, 100, 100);
        q.close();
        long fileLines = Files.list(tmp.resolve("ticks")).mapToLong(p -> { try { return Files.readAllLines(p).size(); } catch (Exception e) { return 0; } }).sum();
        check(fileLines == 1, "the row went to the file instead");
        // A listening "QuestDB" receives the lines over TCP.
        try (ServerSocket srv = new ServerSocket(0)) {
            List<String> got = Collections.synchronizedList(new ArrayList<>());
            Thread t = new Thread(() -> {
                try (Socket c = srv.accept(); BufferedReader in = new BufferedReader(new InputStreamReader(c.getInputStream()))) {
                    for (String l; (l = in.readLine()) != null; ) got.add(l);
                } catch (Exception ignored) { }
            });
            t.start();
            TickStore.QuestDbStore live = new TickStore.QuestDbStore("127.0.0.1", srv.getLocalPort(), new TickStore.FileStore(tmp.resolve("ticks2")));
            check(live.describe().startsWith("QuestDB at"), "connects to a listening ILP port");
            live.quote("AMD", 5, 20.01, 100, 20.02, 300, 20.01, 20.02, -100, 1.5);
            live.close();
            t.join(2000);
            check(got.size() == 1 && got.get(0).startsWith("quotes,symbol=AMD bid=20.010000"), "the ILP line arrived: " + got);
        }
    }

    static void ringWrap(Path tmp) throws Exception {
        MappedRing w = MappedRing.create(tmp.resolve("wrap.ring"), 1 << 12);
        MappedRing r = MappedRing.open(tmp.resolve("wrap.ring"), 1000);
        long sent = 0, recv = 0;
        long[] sum = {0};
        for (int round = 0; round < 1000; round++) {
            for (int i = 0; i < 7; i++) {
                java.nio.ByteBuffer b = java.nio.ByteBuffer.allocate(8 + (i * 13) % 40).order(java.nio.ByteOrder.LITTLE_ENDIAN);
                b.putLong(0, sent);
                if (w.write(7, b)) sum[0] += sent++;
            }
            recv += r.read((t, b) -> sum[0] -= b.getLong(0), 1000);
        }
        check(recv == sent && sum[0] == 0 && sent == 7000, "7,000 records through a 4 KB ring, wrapping, in order and intact");
        w.close();
        r.close();
    }

    /** The information layer on recorded samples of each feed's format: no network. */
    static void ingest(Path tmp) throws Exception {
        long now = java.time.Instant.parse("2026-11-13T15:00:00Z").toEpochMilli();
        // SEC EDGAR
        var ciks = Edgar.parseTickers("{\"0\":{\"cik_str\":50863,\"ticker\":\"INTC\",\"title\":\"INTEL CORP\"},\"1\":{\"cik_str\":2488,\"ticker\":\"AMD\",\"title\":\"ADVANCED MICRO DEVICES INC\"}}");
        check(ciks.get("INTC") == 50863L && ciks.get("AMD") == 2488L, "EDGAR ticker map");
        String sub = "{\"cik\":\"50863\",\"filings\":{\"recent\":{\"accessionNumber\":[\"0000050863-26-000101\",\"0000050863-26-000100\",\"0000050863-26-000001\"],"
                + "\"form\":[\"8-K\",\"4\",\"10-Q\"],\"acceptanceDateTime\":[\"2026-11-13T14:58:30.000Z\",\"2026-11-13T14:50:00.000Z\",\"2026-08-01T20:05:00.000Z\"],"
                + "\"primaryDocument\":[\"intc-8k.htm\",\"form4.xml\",\"intc-10q.htm\"],\"items\":[\"2.02,9.01\",\"\",\"\"],\"primaryDocDescription\":[\"8-K\",\"FORM 4\",\"10-Q\"]}}}";
        List<InfoEvent> f = Edgar.parseSubmissions(sub, "INTC", 50863, now, 24 * 3_600_000L);
        check(f.size() == 2 && f.get(0).detail().contains("|hot") && f.get(0).material() && !f.get(1).material(), "EDGAR: recent filings only; 8-K item 2.02 is hot, a Form 4 is not material");
        check(f.get(0).url().equals("https://www.sec.gov/Archives/edgar/data/50863/000005086326000101/intc-8k.htm"), "EDGAR document link: " + f.get(0).url());
        // Nasdaq halts
        String halts = "<?xml version=\"1.0\"?><rss version=\"2.0\" xmlns:ndaq=\"http://www.nasdaqtrader.com/\"><channel><title>halts</title>"
                + "<item><title>AMD</title><ndaq:HaltDate>11/13/2026</ndaq:HaltDate><ndaq:HaltTime>09:45:10</ndaq:HaltTime><ndaq:IssueSymbol>AMD</ndaq:IssueSymbol><ndaq:ReasonCode>LUDP</ndaq:ReasonCode><ndaq:ResumptionDate>11/13/2026</ndaq:ResumptionDate><ndaq:ResumptionTradeTime>09:50:10</ndaq:ResumptionTradeTime></item>"
                + "<item><title>MU</title><ndaq:HaltDate>11/13/2026</ndaq:HaltDate><ndaq:HaltTime>09:58:00</ndaq:HaltTime><ndaq:IssueSymbol>MU</ndaq:IssueSymbol><ndaq:ReasonCode>T1</ndaq:ReasonCode><ndaq:ResumptionDate></ndaq:ResumptionDate><ndaq:ResumptionTradeTime></ndaq:ResumptionTradeTime></item>"
                + "<item><title>ZZZZ</title><ndaq:IssueSymbol>ZZZZ</ndaq:IssueSymbol><ndaq:HaltDate>11/13/2026</ndaq:HaltDate><ndaq:HaltTime>09:58:00</ndaq:HaltTime><ndaq:ReasonCode>T1</ndaq:ReasonCode></item></channel></rss>";
        List<InfoEvent> h = Halts.parse(halts, Set.of("AMD", "MU"), now);
        check(h.size() == 3 && h.get(0).kind() == InfoEvent.Kind.HALT && h.get(1).kind() == InfoEvent.Kind.RESUME && h.get(2).symbol().equals("MU"), "halts feed: halt + resume for AMD, open halt for MU, other symbols ignored");
        check(h.get(0).publishedMs() == java.time.ZonedDateTime.of(2026, 11, 13, 9, 45, 10, 0, java.time.ZoneId.of("America/New_York")).toInstant().toEpochMilli(), "halt time read as New York time");
        // GDELT
        String gd = "{\"articles\":[{\"url\":\"https://example.com/a\",\"title\":\"Pfizer shares plunge after FDA probe, guidance cut\",\"seendate\":\"20261113T145500Z\",\"domain\":\"example.com\",\"language\":\"English\"},"
                + "{\"url\":\"https://example.com/b\",\"title\":\"Pfizer opens new campus\",\"seendate\":\"20261113T140000Z\",\"domain\":\"example.com\"}]}";
        List<InfoEvent> g = Gdelt.parse(gd, "PFE", now);
        check(g.size() == 2 && g.get(0).sentiment() < 0 && g.get(0).material() && !g.get(1).material() && g.get(0).publishedMs() == now - 5 * 60_000L, "GDELT: two headlines, the first negative and material");
        check(Gdelt.parse("Please limit requests to one every 5 seconds", "PFE", now).isEmpty(), "GDELT plain-text error is not an exception");
        // RSS and Atom
        String rss = "<rss version=\"2.0\"><channel><item><title>Federal Reserve issues FOMC statement</title><link>https://www.federalreserve.gov/x.htm</link><guid>g1</guid><pubDate>Fri, 13 Nov 2026 14:59:00 GMT</pubDate></item></channel></rss>";
        List<InfoEvent> r = Rss.parse(rss, "fed-press", InfoEvent.Kind.MACRO, Map.of(), now);
        check(r.size() == 1 && r.get(0).marketWide() && r.get(0).publishedMs() == now - 60_000L && r.get(0).material(), "RSS item parsed as a market-wide macro event");
        String atom = "<feed xmlns=\"http://www.w3.org/2005/Atom\"><entry><title>Intel to acquire startup</title><link href=\"https://x.example/1\"/><id>tag:1</id><updated>2026-11-13T14:59:30Z</updated></entry></feed>";
        List<InfoEvent> at = Rss.parse(atom, "newsroom", InfoEvent.Kind.NEWS, Map.of("INTC", "Intel"), now);
        check(at.size() == 1 && at.get(0).symbol().equals("INTC") && at.get(0).url().equals("https://x.example/1") && at.get(0).material(), "Atom entry tagged INTC and material (acquire)");
        boolean refused = false;
        try { Feeds.xml("<?xml version=\"1.0\"?><!DOCTYPE r [<!ENTITY x SYSTEM \"file:///etc/passwd\">]><r>&x;</r>"); } catch (Exception e) { refused = true; }
        check(refused, "a feed with a DOCTYPE (XXE attempt) is refused");
        check(Sentiment.score("Company beats estimates, raises outlook").sentiment() > 0 && Sentiment.score("Tax liability note").sentiment() == 0, "sentiment word list");

        // Rules: what each event does to the overlay, and that windows close
        EventRules rules = new EventRules(0);
        List<String> syms = List.of("INTC", "AMD", "MU", "PFE");
        for (InfoEvent e : f) rules.onEvent(e, now);
        for (InfoEvent e : h) rules.onEvent(e, now);
        for (InfoEvent e : g) rules.onEvent(e, now);
        Map<String, Integer> lv = new HashMap<>();
        for (var c : rules.changes(syms, now)) lv.put(c.symbol(), c.level());
        check(lv.get("INTC") == 2, "hot 8-K pauses INTC");
        check(lv.get("MU") == 2, "open halt pauses MU");
        check(!lv.containsKey("AMD"), "AMD halt already resumed more than 5 minutes ago: nothing");
        check(lv.get("PFE") == 1, "material headline puts PFE on caution");
        lv.clear();
        for (var c : rules.changes(syms, now + 4 * 60_000L)) lv.put(c.symbol(), c.level());
        check(lv.get("INTC") == 1 && !lv.containsKey("PFE"), "after 3 minutes the INTC pause becomes caution; PFE still on caution");
        lv.clear();
        for (var c : rules.changes(syms, now + 20 * 60_000L)) lv.put(c.symbol(), c.level());
        check(lv.get("INTC") == 0 && lv.get("PFE") == 0 && !lv.containsKey("MU"), "windows close: INTC and PFE back to normal, MU still halted");
        EventRules stale = new EventRules(0);
        stale.onEvent(g.get(1), now);  // an hour old
        stale.onEvent(new InfoEvent("old", now - 30 * 60_000L, now, "x", InfoEvent.Kind.FILING, "INTC", "old 8-K", "", 0, true, "8-K|hot"), now);
        check(stale.changes(syms, now).isEmpty(), "stale headlines and filings open nothing");
        EventRules burst = new EventRules(0.4);
        for (int i = 0; i < 4; i++) burst.onEvent(new InfoEvent("n" + i, now, now, "x", InfoEvent.Kind.NEWS, "AMD", "AMD shares fall", "", -1, false, ""), now);
        var bc = burst.changes(syms, now);
        check(bc.size() == 1 && bc.get(0).level() == 1 && bc.get(0).bias() == -0.4, "four headlines in ten minutes: caution, and the optional sentiment bias: " + bc);

        // Calendar on a replayed clock, and the service's de-duplication and archive
        long fomc = java.time.ZonedDateTime.of(2019, 1, 30, 14, 0, 0, 0, java.time.ZoneId.of("America/New_York")).toInstant().toEpochMilli();
        Path cal = tmp.resolve("cal.csv");
        Files.writeString(cal, "date,time,zone,scope,kind,level,before_min,after_min,title\n2019-01-30,14:00,America/New_York,ALL,MACRO,2,2,5,FOMC statement\n");
        long[] clock = {fomc - 10 * 60_000L};
        com.quantapp.warm.ingest.Calendar c = new com.quantapp.warm.ingest.Calendar("replay-calendar", com.quantapp.warm.ingest.Calendar.load(cal), () -> clock[0]);
        IngestService svc = new IngestService(List.of(c), tmp.resolve("events"));
        svc.pollOnce(c, 0);
        check(svc.drain().isEmpty(), "calendar: nothing ten minutes before");
        clock[0] = fomc - 60_000L;
        svc.pollOnce(c, 0);
        svc.pollOnce(c, 0);
        List<InfoEvent> ce = svc.drain();
        check(ce.size() == 1 && ce.get(0).marketWide(), "calendar: one event when the window opens, duplicates dropped");
        EventRules cr = new EventRules(0);
        cr.onEvent(ce.get(0), clock[0]);
        check(cr.effective("SPY", clock[0]).level() == 2 && cr.effective("SPY", fomc + 6 * 60_000L).level() == 0, "FOMC window pauses every symbol until five minutes after");
        svc.close();
        long archived = Files.list(tmp.resolve("events")).mapToLong(p -> { try { return Files.readAllLines(p).size(); } catch (Exception e) { return 0; } }).sum();
        check(archived == 1, "the event was archived as one JSON line");

        // The events operator can set overlays and nothing else
        MappedRing ring = MappedRing.create(tmp.resolve("ctl-ev.ring"), 1 << 16);
        AuditLog audit = new AuditLog(tmp.resolve("audit-ev.log"));
        ControlPlane cp = new ControlPlane(new RingCommands(ring), audit);
        check(cp.overlay("events", 0, "INTC", 2, 0, "8-K").status() == ControlPlane.Status.SENT, "the information layer can set an overlay");
        expectThrows(() -> cp.enable("events", 0, "INTC", true), "system", "it cannot switch quoting on");
        expectThrows(() -> cp.rearm("events", "x", 1), "person", "it cannot re-arm");
        expectThrows(() -> cp.changeParams("events", 0, "INTC", sample(), Map.of("gamma", 0.1), ""), "system", "it cannot change parameters");
        expectThrows(() -> cp.overlay("alice", 0, "INTC", 3, 0, ""), "0, 1 or 2", "overlay level is checked");
        expectThrows(() -> cp.overlay("risk", 0, "INTC", 1, 0, ""), "risk layer", "the risk layer does not set overlays");
        audit.close();
        ring.close();
    }

    /** Java half of the cross-language codec check. */
    static void codec(Path dir) throws Exception {
        MappedRing tel = MappedRing.open(dir.resolve("telemetry.ring"), 5000);
        MappedRing ctl = MappedRing.open(dir.resolve("control.ring"), 5000);
        Map<Integer, Integer> counts = new TreeMap<>();
        List<String> problems = new ArrayList<>();
        tel.read((t, b) -> {
            counts.merge(t, 1, Integer::sum);
            switch (t) {
                case Wire.SYMBOL_INFO -> { var s = Wire.symbolInfo(b); if (!(s.symId() == 3 && s.symbol().equals("QQQ") && s.tick() == 100 && s.lot() == 100)) problems.add("SymbolInfo " + s); }
                case Wire.SNAPSHOT -> {
                    var s = Wire.snapshot(b);
                    if (!(s.ts() == 34_200_000_000_000L && s.symId() == 3 && s.working() == 2 && s.has(Snapshot.QUOTING) && !s.has(Snapshot.KILLED)
                            && s.bidPx() == 1_550_100 && s.askQty() == 900 && s.ourAskPx() == 1_550_200 && s.position() == -300
                            && s.netPnlUsd() == 12.34 && s.feesUsd() == -5.5 && s.fairPx() == 1_550_150.5 && s.ordersSent() == 11
                            && s.riskRejects() == 14 && s.makerShares() == 1600 && s.takerShares() == 17)) problems.add("Snapshot " + s);
                }
                case Wire.FILL -> { var f = Wire.fill(b); if (!(f.symId() == 3 && !f.buy() && f.taker() && f.price() == 1_550_100 && f.qty() == 200 && f.positionAfter() == -300)) problems.add("Fill " + f); }
                case Wire.EVENT -> { var e = Wire.event(b); if (!(e.kind() == JournalKind.RISK_BREACH && e.detail() == 7 && e.orderId() == 77 && e.qty() == 100)) problems.add("Event " + e); }
                case Wire.PARAMS -> { var p = Wire.params(b); if (!(p.cmdSeq() == 42 && p.symId() == 3 && p.params().equals(sample()))) problems.add("Params " + p); }
                case Wire.HEARTBEAT -> { var h = Wire.heartbeat(b); if (!(h.speed() == 60.0 && h.progress() == 0.25 && h.messages() == 123_456 && h.killed() && !h.done() && h.killId() == 1_800_000_000_123L)) problems.add("Heartbeat " + h); }
                case Wire.COMMAND_ACK -> { var a = Wire.ack(b); if (!(a.cmdSeq() == 42 && !a.ok() && a.reason().equals("quote size above the max order size"))) problems.add("Ack " + a); }
                default -> problems.add("unexpected type " + t);
            }
        }, 10_000);
        check(problems.isEmpty(), "every C++-encoded message decodes: " + problems);
        check(counts.getOrDefault(Wire.SNAPSHOT, 0) == 300 && counts.size() == 7, "all 306 records arrived: " + counts);
        check(tel.producerHeartbeatNs() == 123, "producer heartbeat readable");
        boolean ok = ctl.write(Wire.CMD_ENABLE, Wire.enable(1, 3, true)) && ctl.write(Wire.CMD_KILL, Wire.simple(2))
                && ctl.write(Wire.CMD_REARM, Wire.rearm(3, 1_800_000_000_123L)) && ctl.write(Wire.CMD_SET_PARAMS, Wire.setParams(4, Wire.ALL_SYMBOLS, sample()))
                && ctl.write(Wire.CMD_FLATTEN, Wire.flatten(5, 3)) && ctl.write(Wire.CMD_SET_SPEED, Wire.speed(6, 120.5))
                && ctl.write(Wire.CMD_SET_OVERLAY, Wire.overlay(7, 3, 2, -0.25));
        check(ok, "commands written for the C++ check");
        System.out.printf("WarmSelfTest codec: %d checks passed, %d failed%n", passed, failed);
        if (failed > 0) System.exit(1);
    }
}
