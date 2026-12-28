// Runs the market maker over FIX 5.0 against a counterparty on loopback, on a synthetic random-walk book. A demo and
// an interoperability driver, not a production trading process: it has no real market data.
//   FIX_USERNAME=u FIX_PASSWORD=p fix_client --store client.fixstore [--port 18270] [--seconds 10]
// Credentials come from the environment or --credentials FILE (mode 0600), never from an option.
#include <charconv>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <map>
#include <memory>
#include <random>

#include "adapters/fix/credentials.hpp"
#include "adapters/fix/tcp.hpp"
#include "adapters/fix/trading_loop.hpp"
#include "adapters/outbound/journal/journal.hpp"
#include "platform/clock.hpp"

using namespace qa;
using namespace qa::fix;

namespace {
volatile std::sig_atomic_t g_stop = 0;
using Maker = MarketMaker<FixOrderGateway, SimClock, NullJournal>;
}

int main(int argc, char** argv) try {
    std::map<std::string, std::string> a{{"--port", "18270"}, {"--host", "127.0.0.1"}, {"--store", ""}, {"--credentials", ""}, {"--seconds", "10"},
                                         {"--sender", "CLIENT"}, {"--target", "VENUE"}, {"--symbol", "TEST"}, {"--prefix", "QA"}, {"--heartbeat", "30"},
                                         {"--reset", "never"}, {"--sync", "no"}, {"--clear-trouble", "no"}};
    for (int i = 1; i < argc; i += 2) {
        if (!a.contains(argv[i]) || i + 1 >= argc) { std::fprintf(stderr, "unknown or incomplete option %s\n", argv[i]); return 2; }
        a[argv[i]] = argv[i + 1];
    }
    if (a["--store"].empty()) { std::fprintf(stderr, "--store FILE is required: sequence numbers and orders must survive a restart\n"); return 2; }
    std::signal(SIGINT, [](int) { g_stop = 1; });
    std::signal(SIGTERM, [](int) { g_stop = 1; });
    const Credentials c = a["--credentials"].empty() ? credentials_from_env() : credentials_from_file(a["--credentials"]);
    SessionConfig cfg;
    cfg.sender = a["--sender"]; cfg.target = a["--target"]; cfg.heartbeat_s = std::stoi(a["--heartbeat"]);
    cfg.username = c.username; cfg.password = c.password; cfg.new_password = c.new_password;
    if (a["--reset"] != "never" && a["--reset"] != "request") { std::fprintf(stderr, "--reset is never or request\n"); return 2; }
    cfg.reset = a["--reset"] == "request" ? ResetPolicy::Request : ResetPolicy::Never;
    MessageStore store(a["--store"], cfg.sender + ">" + cfg.target, a["--sync"] == "yes");
    GatewayConfig gc;
    gc.prefix = a["--prefix"]; gc.symbol = a["--symbol"];
    auto gw = std::make_unique<FixOrderGateway>(gc, store);
    if (gw->trouble() != nullptr) {
        std::fprintf(stderr, "from an earlier run: %s\n", gw->trouble());
        if (a["--clear-trouble"] != "yes") { std::fprintf(stderr, "check with the venue, then start with --clear-trouble yes\n"); return 3; }
        gw->clear_trouble();
    }
    auto session = std::make_unique<Session>(cfg, store, *gw);
    gw->attach(*session);
    std::printf("store: next out %llu, next in %llu, %zu orders to clean up, position %lld\n", static_cast<unsigned long long>(store.next_out()),
                static_cast<unsigned long long>(store.next_in()), gw->orphans_at_start(), static_cast<long long>(gw->position().shares().v));

    SimClock clock;
    NullJournal journal;
    MarketMakerConfig mc;
    mc.initial_var_per_sec = 1e4;
    mc.book_includes_own_orders = false;
    mc.strict_pull = true;  // no order in flight may outlive a stop
    std::unique_ptr<Maker> mm;
    std::unique_ptr<TradingLoop<Maker>> loop;
    std::mt19937_64 rng(7);
    TcpConnection conn;
    std::int64_t mid = 1'000'000, next_move = 0, retry_at = 0, backoff = kNsPerSec / 2;
    const auto t0 = std::chrono::steady_clock::now();
    const std::int64_t wall0 = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    const std::int64_t end = std::stoll(a["--seconds"]) * kNsPerSec;
    bool leaving = false;
    std::int64_t leave_by = 0;
    for (;;) {
        // Wall clock at the start plus monotonic time: a stepped clock cannot stall the timers.
        const std::int64_t up = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count(), now = wall0 + up;
        clock.t = Timestamp{now};
        if (!leaving && (up > end || g_stop)) { leaving = true; leave_by = up + 10 * kNsPerSec; if (mm) mm->trip_kill_switch(clock.t); }
        if (leaving && (gw->settled() || up > leave_by)) break;
        if (!conn.open()) {
            if (up < retry_at) { timespec ts{0, 10'000'000}; ::nanosleep(&ts, nullptr); continue; }
            retry_at = up + backoff;
            backoff = std::min(backoff * 2, 30 * kNsPerSec);  // a wrong password must not become a flood of logons
            if (!conn.connect(a["--host"], std::stoi(a["--port"]), 1000)) continue;
            session->on_connect(conn, now);
        }
        session->on_timer(now);
        if (session->active() && gw->ready()) backoff = kNsPerSec / 2;
        if (!mm) {
            gw->poll(now);
            if (gw->settled() && !leaving) {
                mm = std::make_unique<Maker>(mc, *gw, clock, journal);
                mm->restore(gw->position(), gw->last_order_id());
                loop = std::make_unique<TradingLoop<Maker>>(*mm, *gw);
                mm->on_timer(clock.t);
            }
        }
        if (mm) {
            loop->run(clock.t);
            if (up >= next_move) {
                next_move = up + 20 * kNsPerMs;
                for (int s : {-1, 1}) for (int d = 1; d <= 3; ++d) mm->on_level(s < 0 ? Side::Buy : Side::Sell, Price{mid + s * d * 100}, Qty{0});
                mid += (static_cast<std::int64_t>(rng() % 3) - 1) * 100;
                for (int s : {-1, 1}) for (int d = 1; d <= 3; ++d) mm->on_level(s < 0 ? Side::Buy : Side::Sell, Price{mid + s * d * 100}, Qty{500 + static_cast<std::int64_t>(rng() % 5) * 100});
                mm->on_book_changed(clock.t);
            }
        }
        if (!conn.pump(*session, now, 1)) std::printf("disconnected: %s\n", session->last_reason().c_str());
    }
    const bool settled = gw->settled();
    if (session->active()) {
        session->logout("done", session->now());
        for (int i = 0; i < 1000 && conn.pump(*session, session->now(), 2); ++i) {}
    }
    if (session->password_changed()) std::printf("the venue accepted the new password\n");
    std::printf("orders sent %llu, open %zu, position %lld, cash_e4 %lld, fills %lld, recovered %llu, trouble: %s\n",
                static_cast<unsigned long long>(gw->last_order_id()), gw->open_orders(), static_cast<long long>(gw->position().shares().v),
                static_cast<long long>(gw->cash_e4()), static_cast<long long>(gw->position().fills()), static_cast<unsigned long long>(gw->recovered_fills()),
                gw->trouble() ? gw->trouble() : "none");
    return settled ? 0 : 4;
} catch (const std::exception& e) {
    std::fprintf(stderr, "error: %s\n", e.what());
    return 1;
}
