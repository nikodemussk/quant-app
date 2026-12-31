package com.quantapp.warm.app;

import com.quantapp.warm.alert.AlertService;
import com.quantapp.warm.alert.HttpSinks;
import com.quantapp.warm.auth.Auth;
import com.quantapp.warm.auth.UserAdmin;
import com.quantapp.warm.auth.UserStore;
import com.quantapp.warm.backtest.BacktestStore;
import com.quantapp.warm.control.AuditLog;
import com.quantapp.warm.ingest.EventRules;
import com.quantapp.warm.ingest.IngestService;
import com.quantapp.warm.ipc.MappedRing;
import com.quantapp.warm.position.PositionKeeper;
import com.quantapp.warm.refdata.ReferenceData;
import com.quantapp.warm.risk.RiskAggregator;
import com.quantapp.warm.session.SessionRecorder;
import com.quantapp.warm.session.SessionStore;
import com.quantapp.warm.tickstore.TickStore;
import com.quantapp.warm.web.WebServer;

import java.io.IOException;
import java.nio.file.Files;
import java.nio.file.Path;
import java.time.LocalDate;
import java.util.HashMap;
import java.util.Map;
import java.util.Properties;
import java.util.Set;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicBoolean;

/** Starts the warm path: reads the options, builds every part, connects them, and stops them in order. */
public final class Bootstrap {
    /** Command-line options, "--name value". */
    record Options(Map<String, String> values) {
        static Options of(String[] args) {
            Map<String, String> m = new HashMap<>();
            for (int i = 0; i + 1 < args.length; i += 2) m.put(args[i], args[i + 1]);
            return new Options(m);
        }

        String text(String name, String otherwise) { return values.getOrDefault(name, otherwise); }
        double number(String name, String otherwise) { return Double.parseDouble(text(name, otherwise)); }
        int whole(String name, String otherwise) { return Integer.parseInt(text(name, otherwise)); }
        Path path(String name, String otherwise) { return Path.of(text(name, otherwise)); }
        boolean given(String name) { return values.containsKey(name); }
    }

    private final Options opt;
    private final Path run;

    private Bootstrap(Options opt) {
        this.opt = opt;
        this.run = opt.path("--run-dir", "run");
    }

    public static void main(String[] args) throws Exception { new Bootstrap(Options.of(args)).start(); }

    private void start() throws Exception {
        AuditLog audit = new AuditLog(opt.path("--audit", run.resolve("audit.log").toString()));
        TickStore store = tickStore();
        WarmApp app = desk(audit, store);
        attachInformation(app);
        audit.record("system", "start", "warm path on port " + port() + ", tick store: " + store.describe(), "ok");
        if (!"off".equals(opt.text("--record", "on")))
            app.attachRecorder(new SessionRecorder(sessionsDir(), sessionDate(), Long.parseLong(opt.text("--session-max-mb", "1024")) << 20));
        attachAlerts(app);
        WebServer web = web(app, audit);
        web.start();
        System.out.println("warm path: console at http://localhost:" + port() + "  (tick store: " + store.describe() + ")");
        runUntilStopped(app, web);
    }

    private int port() { return opt.whole("--port", "8080"); }
    private LocalDate sessionDate() { return LocalDate.parse(opt.text("--session-date", "2019-01-30")); }
    private Path sessionsDir() { return opt.path("--sessions-dir", "data/sessions"); }

    private TickStore tickStore() throws IOException {
        TickStore.FileStore files = new TickStore.FileStore(opt.path("--tickstore-dir", "data/tickstore"));
        if (!"questdb".equals(opt.text("--tickstore", "file"))) return files;
        return new TickStore.QuestDbStore(opt.text("--questdb-host", "localhost"), opt.whole("--questdb-port", "9009"), files);
    }

    private WarmApp desk(AuditLog audit, TickStore store) throws Exception {
        System.out.println("warm path: waiting for the engine's rings in " + run.toAbsolutePath());
        MappedRing telemetry = MappedRing.open(run.resolve("telemetry.ring"), 60_000);
        MappedRing control = MappedRing.open(run.resolve("control.ring"), 10_000);
        ReferenceData instruments = ReferenceData.load(opt.path("--instruments", "warm/config/instruments.csv"));
        PositionKeeper positions = new PositionKeeper(opt.number("--maker-fee", "-0.0020"), opt.number("--taker-fee", "0.0030"),
                opt.number("--sec-fee-per-million", "20.60"), opt.number("--taf-per-share", "0.000195"));
        RiskAggregator.Limits limits = new RiskAggregator.Limits(opt.number("--max-gross-usd", "8000000"), opt.number("--max-net-usd", "3000000"),
                opt.number("--max-drawdown-usd", "7500"), opt.number("--max-rejects-per-min", "600"));
        return new WarmApp(telemetry, control, audit, instruments, positions, new RiskAggregator(limits), store, sessionDate());
    }

    private void attachInformation(WarmApp app) throws IOException {
        String mode = opt.text("--ingest", "on"), acting = opt.text("--ingest-act", "replay");
        if ("off".equals(mode)) return;
        IngestService service = new IngestService(IngestSetup.sources(opt.values(), app::replayNowMs, !"replay-only".equals(mode)),
                opt.path("--events-dir", "data/events"));
        app.attachIngest(service, new EventRules(opt.number("--news-bias-ticks", "0")), acting);
        service.start();
        System.out.println("warm path: information layer on, " + service.sources().size() + " sources, acting mode: " + acting);
    }

    private void attachAlerts(WarmApp app) throws IOException {
        Properties p = new Properties();
        if (opt.given("--alerts")) try (var in = Files.newBufferedReader(Path.of(opt.text("--alerts", "")))) { p.load(in); }
        AlertService alerts = new AlertService(HttpSinks.fromConfig(p, System.getenv()), Long.parseLong(p.getProperty("dedupe.seconds", "300").trim()) * 1000,
                Integer.parseInt(p.getProperty("max.per.minute", "10").trim()), 2000, System::currentTimeMillis);
        app.attachAlerts(alerts);
        System.out.println("warm path: alerts " + (alerts.enabled() ? "go to " + alerts.status().get("sinks") : "off (no sink configured)"));
    }

    private WebServer web(WarmApp app, AuditLog audit) throws IOException {
        UserStore users = new UserStore(opt.path("--users", UserAdmin.DEFAULT_FILE));
        Auth auth = new Auth(users, audit, (long) (opt.number("--session-idle-min", "240") * 60_000),
                (long) (opt.number("--session-max-hours", "12") * 3_600_000), System::currentTimeMillis);
        if (auth.noUsers()) explainFirstUsers(users);
        Set<String> origins = opt.given("--allow-origin") ? Set.of(opt.text("--allow-origin", "").split(",")) : Set.of();
        return new WebServer(app, new WebServer.Config(port(), opt.path("--console", "warm/console-dist"), auth,
                new BacktestStore(opt.path("--results-dir", "results")), new SessionStore(sessionsDir()), origins, "1".equals(opt.text("--secure-cookie", "0"))));
    }

    private static void explainFirstUsers(UserStore users) {
        String add = "  java -cp \"" + System.getProperty("java.class.path") + "\" com.quantapp.warm.auth.UserAdmin add ", in = " --users \"" + users.file() + "\"";
        System.out.println("warm path: NO USERS in " + users.file() + ", so nobody can sign in. Create at least two (a limit increase needs a second person):\n"
                + add + "NAME --role trader" + in + "\n" + add + "OTHER --role approver" + in);
    }

    private static void runUntilStopped(WarmApp app, WebServer web) throws Exception {
        CountDownLatch closed = new CountDownLatch(1);
        Runtime.getRuntime().addShutdownHook(new Thread(() -> {
            web.stop();
            app.stop();
            try {
                closed.await(8, TimeUnit.SECONDS);  // let the loop write its files, the report and the last alerts
            } catch (InterruptedException e) {
                Thread.currentThread().interrupt();
            }
        }));
        AtomicBoolean died = new AtomicBoolean(true);
        Thread loop = new Thread(() -> { app.run(); died.set(false); }, "warm-loop");
        loop.start();
        loop.join();
        // Without the loop the console would go on showing the last state it had, and no command would arrive.
        if (died.get()) { System.err.println("warm path: its loop failed (see above), stopping"); web.stop(); }
        try { app.close(); } finally {
            closed.countDown();
            if (died.get()) System.exit(1);
        }
    }
}
