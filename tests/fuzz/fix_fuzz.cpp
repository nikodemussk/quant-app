// Fuzzes the FIX codec and the session state machine: random bytes, damaged real messages, and well-framed messages
// with odd fields and sequence numbers. Build with -DQA_SANITIZE=ON.   fix_fuzz [seconds] [seed]
#include <chrono>
#include <cstdio>
#include <cstdlib>

#include "tests/fix_harness.hpp"

using namespace qa;
using namespace qa::fix;

namespace {
[[noreturn]] void fail(const char* what, const std::string& in) { std::printf("FAILED: %s\n%s\n", what, printable(in).c_str()); std::exit(1); }

std::string framed(const std::string& body) {
    std::string m = "8=FIXT.1.1\x01" "9=" + std::to_string(body.size()) + kSoh + body;
    char t[16];
    std::snprintf(t, sizeof t, "10=%03u\x01", checksum(m.data(), m.size()));
    return m + t;
}

struct Gen {
    std::mt19937_64 r;
    std::uint64_t n(std::uint64_t k) { return r() % k; }
    std::string value() {
        static const char* const odd[] = {"", "0", "-1", "1", "Y", "N", "99999999999999999999", "9223372036854775807", "1e9", "0.00000000000001", "99999999999.9999", "NONE",
                                          "20260101-00:00:00.000", "20260101-00:00:00", "QA0000001-1", "QA0000002-1", "QA0000001-999999999", "QA000000-", "TEST", "I", "F", "4", "5", "8", "2", "7", "9"};
        if (n(4)) return odd[n(std::size(odd))];
        std::string s;
        for (std::uint64_t i = n(40); i > 0; --i) s += static_cast<char>(n(8) ? 32 + n(95) : n(256));
        return s;
    }
    std::string field() {
        static const int tags[] = {1, 6, 7, 11, 14, 16, 17, 31, 32, 34, 36, 37, 38, 39, 40, 41, 43, 44, 45, 52, 54, 55, 58, 95, 96, 102, 108, 112, 122, 123, 136, 141, 150, 151, 382, 384, 372, 385, 379, 380, 434, 447, 448, 452, 453, 584, 790, 802, 803, 851, 911, 912, 1128, 1137};
        return std::to_string(n(12) ? tags[n(std::size(tags))] : static_cast<int>(n(80'000))) + "=" + value() + kSoh;
    }
    std::string report() {  // close to a real execution report about one of the first orders
        auto q = [&] { return std::to_string(n(300)); };
        const char* et[] = {"0", "4", "5", "8", "F", "F", "F", "I", "I", "C", "3", "D", "E", "6"};
        const char* st[] = {"0", "1", "2", "4", "8", "A", "E", "6", "C"};
        std::string s = "37=V1\x01" "17=1\x01" "11=QA000000" + std::to_string(1 + n(4)) + "-" + std::to_string(1 + n(4)) + kSoh;
        s += std::string("150=") + et[n(std::size(et))] + kSoh + "39=" + st[n(std::size(st))] + kSoh + "54=" + (n(9) ? "1" : "2") + kSoh;
        s += "151=" + q() + kSoh + "14=" + q() + kSoh + "32=" + q() + kSoh + "31=" + (n(5) ? "100.01" : value()) + kSoh + "6=" + (n(5) ? "100.0" : value()) + kSoh;
        if (n(3) == 0) s += "44=100\x01" "38=" + q() + kSoh;
        if (n(5) == 0) s += "584=1\x01" "912=Y\x01";
        return s;
    }
    std::string message(std::uint64_t next_in, std::int64_t now) {
        static const char* const types[] = {"0", "1", "2", "3", "4", "5", "A", "8", "8", "8", "8", "8", "9", "j", "ZZ", "h"};
        const std::string type = types[n(std::size(types))];
        const std::uint64_t seq = n(10) ? next_in : next_in + n(8) - std::min<std::uint64_t>(next_in - 1, n(4));
        Encoder t; t.begin("0"); t.time(52, now);
        const std::string tm(t.finish());
        std::string b = "35=" + type + kSoh + (n(60) ? "49=VENUE\x01" : "49=X\x01") + "56=CLIENT\x01" "34=" + std::to_string(seq) + kSoh;
        if (n(8) == 0) b += "43=Y\x01";
        b += tm.substr(tm.find("52="), 25);
        if (n(12) == 0) b += tm.substr(tm.find("52="), 25).replace(0, 2, "122");
        if (type == "A") b += "98=0\x01" "108=30\x01" "1137=9\x01";
        if (type == "8" && n(6)) b += report();
        if (type == "4") b += (n(3) ? "123=Y\x01" : "") + std::string("36=") + std::to_string(next_in + n(6)) + kSoh;
        if (type == "2") b += "7=" + std::to_string(n(20)) + kSoh + "16=" + std::to_string(n(20)) + kSoh;
        if (n(3) == 0) for (std::uint64_t i = n(5); i > 0; --i) b += field();
        return framed(b);
    }
    void damage(std::string& s) {
        for (std::uint64_t k = 1 + n(4); k > 0 && !s.empty(); --k) {
            const std::size_t at = n(s.size());
            switch (n(4)) {
                case 0: s[at] = static_cast<char>(n(256)); break;
                case 1: s.erase(at, 1 + n(8)); break;
                case 2: s.insert(at, 1, n(2) ? kSoh : static_cast<char>(n(256))); break;
                default: s.insert(at, s.substr(n(s.size()), n(30)));
            }
        }
    }
};
}  // namespace

int main(int argc, char** argv) {
    const double seconds = argc > 1 ? std::atof(argv[1]) : 10.0;
    Gen g{std::mt19937_64(argc > 2 ? std::strtoull(argv[2], nullptr, 10) : 1)};
    const auto t0 = std::chrono::steady_clock::now();
    auto left = [&](double share) { return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count() < seconds * share; };
    std::uint64_t parsed = 0, accepted = 0, sessions = 0, messages = 0, logons = 0, orders = 0, troubled = 0;

    while (left(0.4)) {  // codec
        std::string s = g.n(5) ? g.message(1 + g.n(100), kT0) : std::string();
        if (s.empty()) for (std::uint64_t i = g.n(300); i > 0; --i) s += static_cast<char>(g.n(256));
        if (g.n(2)) g.damage(s);
        (void)printable(s);
        std::unique_ptr<char[]> exact(new char[s.size()]);  // so that a read past the end is seen
        std::memcpy(exact.get(), s.data(), s.size());
        for (std::size_t at = 0; at < s.size();) {
            const Frame f = frame(exact.get() + at, s.size() - at);
            if (f.status == Frame::NeedMore) break;
            if (f.bytes == 0 || at + f.bytes > s.size()) fail("frame size", s);
            if (f.status == Frame::Ready) {
                Message m;
                const bool ok = static_cast<bool>(parse(exact.get() + at, f.bytes, m));
                ++parsed;
                if (ok) {  // an accepted message is exactly its fields
                    ++accepted;
                    std::string again;
                    for (std::size_t i = 0; i < m.count; ++i) again += std::to_string(m.field[i].tag) + "=" + std::string(m.value(m.field[i])) + kSoh;
                    if (again != std::string(exact.get() + at, f.bytes)) fail("round trip", s);
                }
                for (std::size_t i = 0; i < m.count; ++i) { const auto v = m.value(m.field[i]); (void)parse_e4(v); (void)parse_fixed<8>(v); (void)parse_time(v); (void)parse_uint(v); }
            }
            at += f.bytes;
        }
    }
    while (left(1.0)) {  // session with gateway and market maker behind it
        ++sessions;
        MessageStore store;
        GatewayConfig gc;
        gc.prefix = "QA"; gc.symbol = "TEST";
        FixOrderGateway gw(gc, store);
        SessionConfig sc;
        sc.sender = "CLIENT"; sc.target = "VENUE";
        Session s(sc, store, gw);
        gw.attach(s);
        SimClock clock{Timestamp{kT0}};
        NullJournal j;
        MarketMakerConfig mc;
        mc.initial_var_per_sec = 1e4;
        World::Maker mm(mc, gw, clock, j);
        TradingLoop<World::Maker> loop(mm, gw);
        Pipe pipe;
        std::int64_t now = kT0;
        for (int i = 0; i < 300; ++i) {
            if (s.state() == Session::State::Disconnected) {
                pipe = Pipe{};
                s.on_connect(pipe, now);
                const std::string a = framed("35=A\x01" "49=VENUE\x01" "56=CLIENT\x01" "34=" + std::to_string(store.next_in()) + "\x01" "52=20260101-00:00:00\x01" "98=0\x01" "108=30\x01" "1137=9\x01");
                s.on_bytes(a.data(), a.size(), now);
                logons += s.active();
            }
            std::string m = g.message(store.next_in(), now);
            if (g.n(20) == 0) g.damage(m);
            const std::size_t cut = g.n(m.size() + 1);
            s.on_bytes(m.data(), cut, now);
            s.on_bytes(m.data() + cut, m.size() - cut, now);
            ++messages;
            now += static_cast<std::int64_t>(g.n(200)) * kNsPerMs;
            clock.t = Timestamp{now};
            s.on_timer(now);
            if (g.n(2)) {
                for (Side side : {Side::Buy, Side::Sell}) mm.on_level(side, Price{1'000'000 + (side == Side::Buy ? -100 : 100)}, Qty{static_cast<std::int64_t>(100 * (1 + g.n(9)))});
                mm.on_book_changed(clock.t);
            }
            loop.run(clock.t);
            if (gw.ready()) (void)gw.cancel(OrderId{1 + g.n(4)}, clock.t);
            if (g.n(6) == 0 && mm.killed()) { gw.clear_trouble(); mm.rearm_kill_switch(clock.t); }
            // Whatever came in, what goes out is well formed and carries the next number.
            if (pipe.bytes.size() > (1U << 24)) fail("unbounded output", {});
            std::string replies;
            for (std::size_t at = 0; at < pipe.bytes.size();) {
                const Frame f = frame(pipe.bytes.data() + at, pipe.bytes.size() - at);
                Message out;
                if (f.status != Frame::Ready || !parse(pipe.bytes.data() + at, f.bytes, out)) fail("sent a malformed message", pipe.bytes);
                auto answer = [&](const std::string& rest) {
                    const std::string a = framed("35=8\x01" "49=VENUE\x01" "56=CLIENT\x01" "34=" + std::to_string(store.next_in()) + "\x01" "52=20260101-00:00:00\x01" "37=V1\x01" "17=1\x01" + rest);
                    replies += a;
                };
                const std::string id(out.get(tag::ClOrdID)), side(out.get(tag::Side)), qty(out.get(tag::OrderQty));
                if (replies.empty() && g.n(8)) {  // mostly behave, so that orders get out
                    if (out.type() == "AF") answer("11=NONE\x01" "150=I\x01" "39=8\x01" "54=1\x01" "151=0\x01" "14=0\x01" "584=" + std::string(out.get(tag::MassStatusReqID)) + "\x01" "911=0\x01" "912=Y\x01");
                    if (out.type() == "H") answer("11=" + id + "\x01" "150=I\x01" "39=8\x01" "54=" + side + "\x01" "151=0\x01" "14=0\x01");
                    if (out.type() == "D") answer("11=" + id + "\x01" "150=0\x01" "39=0\x01" "54=" + side + "\x01" "151=" + qty + "\x01" "14=0\x01");
                }
                if (out.type() == "D") { ++orders; if (out.yes(tag::PossDupFlag)) fail("resent an order", pipe.bytes); }
                at += f.bytes;
            }
            pipe.bytes.clear();
            if (!replies.empty()) s.on_bytes(replies.data(), replies.size(), now);
        }
        troubled += gw.trouble() != nullptr;
        // A restart from the same store must come to the same books.
        FixOrderGateway again(gc, store);
        if (again.position().shares() != gw.position().shares() || again.cash_e4() != gw.cash_e4()) fail("restart changed the position", {});
    }
    const auto u = [](std::uint64_t v) { return static_cast<unsigned long long>(v); };
    std::printf("codec: %llu framed messages parsed, %llu accepted. sessions: %llu with %llu messages, %llu logons, %llu orders sent, %llu ended needing a person. no failures\n",
                u(parsed), u(accepted), u(sessions), u(messages), u(logons), u(orders), u(troubled));
    return 0;
}
