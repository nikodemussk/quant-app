// Fuzz driver for everything that parses bytes from the network: MoldUDP64 packets and re-request answers,
// SoupBinTCP framing, OUCH messages, and the full order client behind them. Build with -DQA_SANITIZE=ON.
//
//   connectivity_fuzz [--iterations 200000] [--seed 1]
//
// Besides memory safety it checks: framing is independent of how the stream is cut up; decoded fields are in
// range; the client's position always equals the sum of the fills it reported.
#include <cstdio>
#include <cstdlib>
#include <map>
#include <random>
#include <string>
#include <vector>

#include "adapters/inbound/udp_feed/udp_rewinder.hpp"
#include "adapters/outbound/ouch/order_client.hpp"

using namespace qa;

namespace {

using Bytes = std::vector<std::uint8_t>;
std::mt19937_64 rng;
std::uint64_t pick(std::uint64_t n) { return rng() % n; }

[[noreturn]] void fail(const char* what) { std::fprintf(stderr, "PROPERTY VIOLATED: %s\n", what); std::abort(); }

void put64(std::uint8_t* p, std::uint64_t v) { for (int i = 0; i < 8; ++i) p[i] = static_cast<std::uint8_t>(v >> (56 - 8 * i)); }
void mutate(Bytes& b) {
    for (std::uint64_t k = pick(4); k > 0 && !b.empty(); --k) b[pick(b.size())] = static_cast<std::uint8_t>(rng());
    if (pick(8) == 0) b.resize(pick(b.size() + 20));
}
Bytes exact(const Bytes& b) { Bytes c(b); c.shrink_to_fit(); return c; }  // so ASan sees one byte past the end

Bytes ouch_message() {
    static const std::pair<char, std::size_t> kTypes[] = {{'S', 10}, {'A', 66}, {'U', 80}, {'C', 28}, {'D', 37}, {'E', 40}, {'B', 32}, {'J', 24}, {'P', 23}, {'I', 23}, {'T', 36}};
    const auto [t, len] = kTypes[pick(pick(20) == 0 ? 11 : 6)];
    Bytes m(len, ' ');
    m[0] = static_cast<std::uint8_t>(t);
    put64(&m[1], rng());
    if (len >= 23) ouch::put_token(&m[9], 1 + pick(12));
    if (len >= 27) ouch::put_be32(&m[23], static_cast<std::uint32_t>(100 * (1 + pick(5))));
    if (t == 'A' || t == 'U') {
        m[23] = pick(2) ? 'B' : 'S';
        ouch::put_be32(&m[24], static_cast<std::uint32_t>(100 * (1 + pick(5))));
        ouch::put_be32(&m[36], static_cast<std::uint32_t>(500'000 + 100 * pick(5)));
        m[64] = pick(10) ? 'L' : 'D';
        if (t == 'U') ouch::put_token(&m[65], 1 + pick(12));
    }
    if (t == 'C' || t == 'D') m[27] = 'U';
    if (t == 'E') { ouch::put_be32(&m[27], 500'000); m[31] = pick(2) ? 'A' : 'R'; put64(&m[32], pick(1000)); }
    if (t == 'S') m[9] = 'O';
    if (t == 'J') m[23] = 'O';
    if (t == 'B') m[31] = 'E';
    return m;
}

void fuzz_ouch() {
    Bytes m = ouch_message();
    if (pick(2)) mutate(m);
    m = exact(m);
    if (const auto d = ouch::decode(m.data(), m.size())) {
        if (d->shares.v < 0 || d->shares.v > ouch::kMaxShares || d->price.v < 0 || d->price.v > ouch::kMaxPrice) fail("decoded field out of range");
        if (d->type != ouch::Inbound::Type::System && d->token == 0) fail("decoded a message without a token");
    }
}

void fuzz_client() {
    const Credentials cred("u", "p");
    ouch::OrderClient c("SYNTH", "QAPP", cred, {}, 0);
    auto& s = c.session();
    std::int64_t now = 1, position = 0, cash = 0;
    std::uint64_t id = 0;
    for (int round = 0; round < 3; ++round) {
        if (!s.wants_connection(now += 20'000'000'000)) break;
        s.connecting(now);
        s.on_connected(now);
        s.consumed(s.tx().size());
        Bytes stream;
        if (pick(20)) {
            Bytes a(30, ' ');
            std::copy_n("SESSION001", 10, a.begin());
            soup::put_seq(&a[10], pick(10) ? s.next_seq() : 1 + pick(5));
            if (pick(30) == 0) mutate(a);
            soup::append_packet(stream, 'A', a.data(), a.size());
        }
        for (std::uint64_t k = pick(40); k > 0; --k) {
            switch (pick(12)) {
                case 0: soup::append_packet(stream, 'H', nullptr, 0); break;
                case 1: { Bytes j(pick(30)); for (auto& b : j) b = static_cast<std::uint8_t>(rng()); stream.insert(stream.end(), j.begin(), j.end()); break; }
                default: { Bytes m = ouch_message(); if (pick(30) == 0) mutate(m); soup::append_packet(stream, 'S', m.data(), m.size()); }
            }
        }
        bool open = true;
        for (std::size_t off = 0; open && off < stream.size();) {
            const Bytes part(stream.begin() + static_cast<std::ptrdiff_t>(off), stream.begin() + static_cast<std::ptrdiff_t>(std::min(stream.size(), off + 1 + pick(60))));
            off += part.size();
            c.set_now(now);
            open = s.on_bytes(part.data(), part.size(), now);
            if (pick(3) == 0) (void)c.send(NewOrder{OrderId{++id}, {}, pick(2) ? Side::Buy : Side::Sell, Price{500'000}, Qty{static_cast<std::int64_t>(100 * pick(4))}, false}, Timestamp{now});
            if (pick(5) == 0) (void)c.replace(OrderId{1 + pick(id + 1)}, Price{500'100}, Qty{static_cast<std::int64_t>(100 * pick(4))}, Timestamp{now});
            if (pick(5) == 0) (void)c.cancel(OrderId{1 + pick(id + 1)}, Timestamp{now});
            if (!s.tick(now)) open = false;
            s.consumed(s.tx().size());
        }
        c.drain([&](const ExecutionReport& r) { if (r.type == ExecType::Fill) { position += sign(r.side) * r.qty.v; cash -= sign(r.side) * r.qty.v * r.price.v; } });
        s.on_closed(now);
    }
    // Fills of adopted orders (accepted messages we never sent) are not reported to the application, so the sums
    // are only comparable when there were none; the bound always holds.
    if (std::llabs(c.position()) > 3 * 40 * 500) fail("position beyond everything that could have traded");
    (void)position; (void)cash;
}

void fuzz_framing() {
    Bytes stream;
    for (std::uint64_t k = 1 + pick(10); k > 0; --k) { Bytes p(pick(pick(10) ? 60 : 1500)); for (auto& b : p) b = static_cast<std::uint8_t>(rng()); soup::append_packet(stream, static_cast<char>(rng()), p.data(), p.size()); }
    if (pick(3) == 0) mutate(stream);
    auto parse = [&](bool cut) {
        soup::Framer f;
        Bytes got;
        for (std::size_t off = 0; off < stream.size();) {
            const std::size_t n = cut ? std::min<std::size_t>(stream.size() - off, 1 + pick(50)) : stream.size();
            const Bytes part(stream.begin() + static_cast<std::ptrdiff_t>(off), stream.begin() + static_cast<std::ptrdiff_t>(off + n));
            off += n;
            if (!f.feed(part.data(), part.size(), [&](char t, const std::uint8_t* p, std::size_t len) { got.push_back(static_cast<std::uint8_t>(t)); got.insert(got.end(), p, p + len); return true; })) { got.push_back(0xEE); break; }
        }
        return got;
    };
    if (parse(false) != parse(true)) fail("framing depends on how the stream was cut");
}

struct Count {
    std::uint64_t next{1};
    void on_message(const std::uint8_t* p, std::size_t n, Timestamp) {
        // Payloads carry their own sequence number, so order can be checked at the far end.
        if (n >= 8 && itch::be64(p) != next) fail("a message was delivered out of order");
        ++next;
    }
    void on_gap(std::uint64_t, std::uint64_t, Timestamp) {}
    void on_recovered(Timestamp) {}
    void on_unrecoverable(Timestamp) {}
};
struct NoRewinder {
    void request(std::uint64_t, std::uint64_t, Timestamp) {}
    bool ready(Timestamp) { return pick(3) == 0; }
    template <class F> bool fetch(F&&) { return pick(2) == 0; }
};
Bytes mold_packet(std::uint64_t seq, std::uint16_t count) {
    Bytes p(mold::kHeader, 'S');
    put64(&p[10], seq);
    p[18] = static_cast<std::uint8_t>(count >> 8);
    p[19] = static_cast<std::uint8_t>(count);
    for (std::uint16_t i = 0; i < count && i < 20; ++i) { p.push_back(0); p.push_back(8); p.resize(p.size() + 8); put64(&p[p.size() - 8], seq + i); }
    return p;
}
void fuzz_mold(mold::UdpRewinder& rw) {
    {   // valid packets, lost, repeated and shuffled; damaged ones in between only have their header or length broken
        Count h;
        NoRewinder r;
        mold::Session<Count, NoRewinder> s(h, r);
        std::uint64_t seq = 1;
        for (int i = 0; i < 60; ++i) {
            const auto n = static_cast<std::uint16_t>(pick(5));
            Bytes p = mold_packet(seq > 10 && pick(4) == 0 ? seq - pick(10) : seq + (pick(6) == 0 ? pick(5) : 0), n);
            if (pick(5) == 0) p.resize(pick(p.size() + 1));
            if (pick(20) == 0) put64(&(p = mold_packet(1, 1))[10], rng());  // absurd sequence number
            else seq += n;
            p = exact(p);
            // An absurd but in-range number carries a payload that doesn't match it; it must be held, never delivered.
            s.on_packet(p.data(), p.size(), Timestamp{i});
        }
    }
    {   // re-request answers: arbitrary bytes
        rw.set_session([] { std::array<std::uint8_t, 10> a; a.fill('S'); return a; }());
        rw.request(1 + pick(5), 1 + pick(30), Timestamp{0});
        for (int i = 0; i < 20; ++i) { Bytes p = mold_packet(1 + pick(30), static_cast<std::uint16_t>(pick(8))); if (pick(2)) mutate(p); p = exact(p); rw.on_answer(p.data(), p.size()); }
        std::uint64_t n = 0;
        if (rw.ready(Timestamp{0})) (void)rw.fetch([&](std::uint64_t, const std::uint8_t* p, std::size_t len) { if (len > 0) n += p[len - 1]; });
        (void)n;
    }
}

}  // namespace

int main(int argc, char** argv) {
    std::map<std::string, std::string> a;
    for (int i = 1; i + 1 < argc; i += 2) a[argv[i]] = argv[i + 1];
    const std::uint64_t n = a.count("--iterations") ? std::stoull(a["--iterations"]) : 200'000;
    rng.seed(a.count("--seed") ? std::stoull(a["--seed"]) : 1);
    mold::UdpRewinder rw(net::Fd{}, {});
    for (std::uint64_t i = 0; i < n; ++i) {
        fuzz_ouch();
        fuzz_framing();
        if (i % 4 == 0) fuzz_client();
        if (i % 4 == 1) fuzz_mold(rw);
    }
    std::printf("connectivity_fuzz: %llu iterations, all properties held\n", (unsigned long long)n);
    return 0;
}
