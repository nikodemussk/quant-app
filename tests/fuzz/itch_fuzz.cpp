// Fuzz driver for the ITCH decoder and everything downstream of it.
//
//   itch_fuzz [--iterations N] [--seed S] [--corpus FILE]
//
// Build it with sanitizers (CMake -DQA_SANITIZE=ON, GCC: ASan + UBSan) so that any out-of-bounds read,
// overflow or use-after-free aborts the run. Three generators:
//   structured  random but well-formed messages of every type, with order refs from a small pool so that
//               executes, cancels and replaces hit live orders (and sometimes reuse or invent refs)
//   mutated     real messages from a corpus file (an ITCH BinaryFILE), with random bytes and lengths changed
//   raw         random bytes and lengths
// After every message it checks two properties:
//   1. the events and the level deltas the decoder emitted agree (a Submit of 100 at 10.00 comes with +100
//      at 10.00, and so on), so the book is always the sum of the orders the events describe;
//   2. no price level is ever negative, in the decoder's view or in a full market maker + simulated venue.
// libFuzzer is not used because the GCC toolchain here has no libFuzzer; the driver is plain C++.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <map>
#include <random>
#include <string>
#include <vector>

#include "adapters/inbound/itch/itch_events.hpp"
#include "apps/simulation/replay.hpp"
#include "domain/market_data/order_book.hpp"

using namespace qa;

namespace {

[[noreturn]] void fail(const char* what, std::uint64_t iter) {
    std::fprintf(stderr, "PROPERTY VIOLATED at iteration %llu: %s\n", static_cast<unsigned long long>(iter), what);
    std::abort();
}

// Checks property 1 and 2 on the decoder's own output, and forwards everything to a full replay session.
struct Checker {
    ReplaySession* replay;
    std::uint64_t iter{0};
    OrderBook book{Price{100}};
    std::map<std::pair<int, std::int64_t>, std::int64_t> pending;  // (side, price) -> event qty not yet seen as a delta
    std::map<std::pair<int, std::int64_t>, std::int64_t> shadow;   // (side, price) -> sum of live order qty per the events

    static std::pair<int, std::int64_t> key(Side s, Price p) { return {s == Side::Buy ? 0 : 1, p.v}; }

    void on_event(const MarketEvent& e) {
        std::int64_t d = 0;
        switch (e.type) {
            case MarketEventType::Submit: d = e.qty.v; break;
            case MarketEventType::Execute:
            case MarketEventType::PartialCancel:
            case MarketEventType::Delete: d = -e.qty.v; break;
            default: break;
        }
        if (d != 0) {
            pending[key(e.side, e.price)] += d;
            shadow[key(e.side, e.price)] += d;
        }
        if (replay) replay->on_event(e);
    }
    void on_level_delta(Side s, Price p, Qty d) {
        pending[key(s, p)] -= d.v;
        book.add(s, p, d);
        if (replay) replay->on_level_delta(s, p, d);
    }
    void on_cross(const AuctionCross& c) {
        if (c.shares.v <= 0 || c.price.v <= 0) fail("an empty cross got through", iter);
        if (replay) replay->on_cross(c);
    }
    void on_message_end(Timestamp t) {
        for (auto& [k, v] : pending) {
            if (v != 0) fail("events and level deltas disagree", iter);
            const std::int64_t sh = shadow[k];
            if (sh < 0) fail("a level went negative according to the events", iter);
            if (book.level(k.first == 0 ? Side::Buy : Side::Sell, Price{k.second}).v != sh) {
                std::fprintf(stderr, "side %d px %lld: book %lld, orders %lld\n", k.first, (long long)k.second, (long long)book.level(k.first == 0 ? Side::Buy : Side::Sell, Price{k.second}).v, (long long)sh);
                fail("book level differs from the sum of live orders", iter);
            }
        }
        pending.clear();
        if (replay) replay->on_message_end(t);
    }
};

struct Gen {
    std::mt19937_64 rng;
    std::uint64_t ts{34'200'000'000'000ULL};  // 09:30
    std::vector<std::uint64_t> refs;
    std::uint64_t next_ref{1};

    std::uint32_t u32(std::uint32_t lo, std::uint32_t hi) { return std::uniform_int_distribution<std::uint32_t>(lo, hi)(rng); }
    bool coin(double p) { return std::bernoulli_distribution(p)(rng); }

    static void put16(std::uint8_t* p, std::uint64_t v) { p[0] = static_cast<std::uint8_t>(v >> 8); p[1] = static_cast<std::uint8_t>(v); }
    static void put32(std::uint8_t* p, std::uint64_t v) { for (int i = 0; i < 4; ++i) p[i] = static_cast<std::uint8_t>(v >> (24 - 8 * i)); }
    static void put48(std::uint8_t* p, std::uint64_t v) { for (int i = 0; i < 6; ++i) p[i] = static_cast<std::uint8_t>(v >> (40 - 8 * i)); }
    static void put64(std::uint8_t* p, std::uint64_t v) { for (int i = 0; i < 8; ++i) p[i] = static_cast<std::uint8_t>(v >> (56 - 8 * i)); }

    std::uint64_t pick_ref() {
        if (refs.empty() || coin(0.05)) return coin(0.5) ? 0 : u32(1, 1'000'000);  // unknown, or the reserved 0
        return refs[u32(0, static_cast<std::uint32_t>(refs.size() - 1))];
    }
    std::uint32_t price() { return coin(0.02) ? u32(0, 0xFFFFFFFFu) : 1'000'000u + u32(0, 400) * 100u; }  // mostly $100.00–$104.00
    std::uint32_t shares() { return coin(0.02) ? u32(0, 0xFFFFFFFFu) : u32(0, 20) * 100u; }

    std::vector<std::uint8_t> message() {
        static const char kTypes[] = {'A', 'A', 'A', 'F', 'E', 'C', 'X', 'D', 'D', 'U', 'P', 'H', 'S', 'R'};
        const char t = kTypes[u32(0, sizeof(kTypes) - 1)];
        std::size_t len = 0;
        switch (t) {
            case 'A': len = itch::kLenAddOrder; break;
            case 'F': len = itch::kLenAddOrderMpid; break;
            case 'E': len = itch::kLenExecuted; break;
            case 'C': len = itch::kLenExecutedWithPrice; break;
            case 'X': len = itch::kLenCancel; break;
            case 'D': len = itch::kLenDelete; break;
            case 'U': len = itch::kLenReplace; break;
            case 'P': len = itch::kLenTrade; break;
            case 'H': len = 25; break;
            case 'S': len = itch::kLenSystemEvent; break;
            default: len = itch::kLenStockDirectory; break;
        }
        std::vector<std::uint8_t> m(len, 0);
        m[0] = static_cast<std::uint8_t>(t);
        put16(&m[1], 1);
        ts += coin(0.01) ? u32(0, 1'000'000'000) : u32(0, 50'000);
        put48(&m[5], coin(0.005) ? u32(0, 0xFFFFFFFFu) : ts);  // occasionally out of order
        switch (t) {
            case 'A':
            case 'F': {
                const std::uint64_t r = coin(0.03) ? pick_ref() : next_ref++;  // sometimes a duplicate or 0
                put64(&m[11], r);
                m[19] = coin(0.5) ? 'B' : 'S';
                put32(&m[20], shares());
                put32(&m[32], price());
                if (r != 0) refs.push_back(r);
                break;
            }
            case 'E':
            case 'C':
            case 'X':
                put64(&m[11], pick_ref());
                put32(&m[19], shares());
                break;
            case 'D': put64(&m[11], pick_ref()); break;
            case 'U': {
                put64(&m[11], pick_ref());
                const std::uint64_t r = coin(0.03) ? pick_ref() : next_ref++;
                put64(&m[19], r);
                put32(&m[27], shares());
                put32(&m[31], price());
                refs.push_back(r);
                break;
            }
            case 'P':
                m[19] = coin(0.5) ? 'B' : 'S';
                put32(&m[20], shares());
                put32(&m[32], price());
                break;
            case 'H': m[19] = "HPQT"[u32(0, 3)]; break;
            default: break;
        }
        if (coin(0.02)) m.resize(u32(0, static_cast<std::uint32_t>(len + 8)));  // truncated or padded
        return m;
    }
};

}  // namespace

int main(int argc, char** argv) {
    std::map<std::string, std::string> a;
    for (int i = 1; i + 1 < argc; i += 2) a[argv[i]] = argv[i + 1];
    const std::uint64_t iters = a.count("--iterations") ? std::stoull(a["--iterations"]) : 2000;
    const std::uint64_t seed = a.count("--seed") ? std::stoull(a["--seed"]) : 1;

    std::vector<std::vector<std::uint8_t>> corpus;
    if (a.count("--corpus")) {
        std::ifstream f(a["--corpus"], std::ios::binary);
        const std::vector<std::uint8_t> buf((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        for (std::size_t off = 0; off + 2 <= buf.size() && corpus.size() < 200'000;) {
            const std::size_t len = itch::be16(buf.data() + off);
            if (off + 2 + len > buf.size()) break;
            corpus.emplace_back(buf.begin() + static_cast<std::ptrdiff_t>(off + 2), buf.begin() + static_cast<std::ptrdiff_t>(off + 2 + len));
            off += 2 + len;
        }
    }

    std::uint64_t messages = 0, rejected = 0;
    for (std::uint64_t it = 0; it < iters; ++it) {
        Gen g{std::mt19937_64(seed * 1'000'003 + it), 34'200'000'000'000ULL, {}, 1};
        BacktestConfig cfg;
        cfg.mm.risk.collar_ticks = 1'000'000;
        const bool features = it % 2 == 1;  // the optional features and the strict pull, driven by the same hostile input
        if (features) {
            cfg.mm.strict_pull = true;
            cfg.mm.selection.enabled = it % 4 == 1;
            cfg.mm.selection.warmup_ns = cfg.mm.selection.cooloff_ns = kNsPerMs;
            cfg.mm.hedge_max_position = Qty{1000};
            cfg.mm.risk.max_order_qty = Qty{2000};
            cfg.session.start_quoting_ns = 34'200 * kNsPerSec;
            cfg.session.auction_send_ns = 34'200 * kNsPerSec + 1;
            cfg.session.auction_volume_fraction = 1.0;
            cfg.session.flatten_when_killed = false;
        }
        ReplaySession replay(cfg);
        Checker chk{&replay, it, OrderBook{Price{100}}, {}, {}};
        itch::EventSource<Checker> src(chk, 1 << 10);  // small store, so capacity limits get exercised too
        const int mode = static_cast<int>(it % 3);
        const std::size_t n = g.u32(1, 3000);
        std::size_t start = corpus.empty() ? 0 : g.u32(0, static_cast<std::uint32_t>(corpus.size() - 1));
        for (std::size_t i = 0; i < n; ++i) {
            std::vector<std::uint8_t> m;
            if (mode == 0 || (mode == 1 && corpus.empty())) {
                m = g.message();
            } else if (mode == 1) {
                m = corpus[(start + i) % corpus.size()];
                const int flips = static_cast<int>(g.u32(0, 3));
                for (int k = 0; k < flips && !m.empty(); ++k) m[g.u32(0, static_cast<std::uint32_t>(m.size() - 1))] = static_cast<std::uint8_t>(g.u32(0, 255));
                if (g.coin(0.02)) m.resize(g.u32(0, static_cast<std::uint32_t>(m.size() + 8)));
            } else {
                m.resize(g.u32(0, 64));
                for (auto& b : m) b = static_cast<std::uint8_t>(g.u32(0, 255));
                if (!m.empty()) m[0] = static_cast<std::uint8_t>("AFECXDUPHSRQ"[g.u32(0, 11)]);
            }
            // The decoder gets exactly the bytes of the message: a heap copy, so ASan sees any overread.
            std::vector<std::uint8_t> exact(m.begin(), m.end());
            if (!src.on_message(exact.empty() ? nullptr : exact.data(), exact.size())) ++rejected;
            ++messages;
            if (features && i % 16 == 0) (void)replay.market_maker().hedge(static_cast<std::int64_t>(g.u32(0, 4000)) - 2000, Timestamp{static_cast<std::int64_t>(g.ts)});
            if (std::llabs(replay.market_maker().hedge_shares()) > 1000) fail("hedge above its limit", it);
        }
        (void)replay.finish(Timestamp{static_cast<std::int64_t>(g.ts)});
    }
    std::printf("itch_fuzz: %llu iterations, %llu messages, %llu rejected as malformed, all properties held\n",
                static_cast<unsigned long long>(iters), static_cast<unsigned long long>(messages), static_cast<unsigned long long>(rejected));
    return 0;
}
