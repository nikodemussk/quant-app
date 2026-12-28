// Mock FIX 5.0 venue on loopback, for trying the client by hand and for interoperability tests.
//   FIX_USERNAME=u FIX_PASSWORD=p fix_acceptor [--port 18270] [--store FILE] [--seconds N] [--trade-every-ms 200]
#include <chrono>
#include <cstdio>
#include <map>
#include <memory>

#include "adapters/fix/tcp.hpp"
#include "apps/fix_acceptor/mock_venue.hpp"

using namespace qa;
using namespace qa::fix;

int main(int argc, char** argv) try {
    std::map<std::string, std::string> a{{"--port", "18270"}, {"--host", "127.0.0.1"}, {"--store", ""}, {"--seconds", "0"}, {"--trade-every-ms", "200"},
                                         {"--sender", "VENUE"}, {"--target", "CLIENT"}, {"--seed", "1"}};
    for (int i = 1; i < argc; i += 2) {
        if (!a.contains(argv[i]) || i + 1 >= argc) { std::fprintf(stderr, "unknown or incomplete option %s\n", argv[i]); return 2; }
        a[argv[i]] = argv[i + 1];
    }
    const Credentials c = credentials_from_env();
    if (c.username.empty() || c.password.empty()) { std::fprintf(stderr, "set FIX_USERNAME and FIX_PASSWORD\n"); return 2; }
    SessionConfig cfg;
    cfg.sender = a["--sender"]; cfg.target = a["--target"]; cfg.initiator = false; cfg.queue_offline = true; cfg.reset = ResetPolicy::Accept;
    MockVenue venue(std::stoull(a["--seed"]));
    venue.rules.username = c.username; venue.rules.password = c.password;
    std::unique_ptr<MessageStore> store = a["--store"].empty() ? std::make_unique<MessageStore>() : std::make_unique<MessageStore>(a["--store"], cfg.sender + ">" + cfg.target);
    Session session(cfg, *store, venue);
    venue.attach(session);
    TcpListener listener(a["--host"], std::stoi(a["--port"]));
    TcpConnection conn;
    const auto t0 = std::chrono::steady_clock::now();
    const std::int64_t wall0 = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    const std::int64_t end = std::stoll(a["--seconds"]) * kNsPerSec, every = std::stoll(a["--trade-every-ms"]) * kNsPerMs;
    std::int64_t next = every;
    std::printf("listening on %s:%s\n", a["--host"].c_str(), a["--port"].c_str());
    std::fflush(stdout);
    for (;;) {
        const std::int64_t up = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count(), now = wall0 + up;
        if (end != 0 && up > end) break;
        if (!conn.open()) {
            const int fd = listener.accept(20);
            if (fd < 0) continue;
            conn.adopt(fd);
            session.on_connect(conn, now);
            std::printf("connection\n");
        } else if (const int extra = listener.accept(0); extra >= 0) ::close(extra);  // one client at a time
        session.on_timer(now);
        if (every > 0 && up >= next && session.active()) { venue.trade_one(); next = up + every; }
        if (!conn.pump(session, now, 5)) std::printf("disconnected: %s\n", session.last_reason().c_str());
        std::fflush(stdout);
    }
    std::printf("orders %llu, trades %llu, repeated ids %llu, open %zu, client shares %lld, client cash_e4 %lld\n",
                static_cast<unsigned long long>(venue.new_orders), static_cast<unsigned long long>(venue.trades),
                static_cast<unsigned long long>(venue.duplicate_ids), venue.open_count(), static_cast<long long>(venue.shares), static_cast<long long>(venue.cash_e4));
    return 0;
} catch (const std::exception& e) {
    std::fprintf(stderr, "error: %s\n", e.what());
    return 1;
}
