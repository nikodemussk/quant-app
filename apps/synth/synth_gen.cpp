// Synthetic order-book generator for pipeline tests.
// Writes one trading day in LOBSTER format (message + 10-level orderbook CSV) and the same
// events as a Nasdaq ITCH 5.0 BinaryFILE, so both feed adapters can be exercised.
//
// Model: a latent fair value follows a random walk with rare jumps; limit orders arrive near it,
// resting orders cancel at random, and a share of market orders is informed (trades toward the
// latent value). That gives the market maker realistic adverse selection to fight against.
// It is a test fixture, not a market: results on it say nothing about real profitability.
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <filesystem>
#include <map>
#include <random>
#include <string>
#include <unordered_map>
#include <vector>

namespace {

struct Ord { std::uint64_t id; std::int64_t qty; };
struct Loc { int side; std::int64_t px; std::size_t live_idx; };  // side: 1 buy, -1 sell

struct Gen {
    std::mt19937_64 rng;
    std::map<std::int64_t, std::deque<Ord>, std::greater<>> bids;
    std::map<std::int64_t, std::deque<Ord>> asks;
    std::unordered_map<std::uint64_t, Loc> where;
    std::vector<std::uint64_t> live;
    std::uint64_t next_id = 1000;
    std::int64_t tick = 100;
    std::FILE* msg = nullptr;
    std::FILE* ob = nullptr;
    std::FILE* itch = nullptr;
    std::int64_t now_ns = 0;

    explicit Gen(std::uint64_t seed) : rng(seed) {}

    double u() { return std::uniform_real_distribution<double>(0, 1)(rng); }
    int geom(double p, int cap) { int k = 1; while (k < cap && u() > p) ++k; return k; }

    std::int64_t best_bid() const { return bids.empty() ? 0 : bids.begin()->first; }
    std::int64_t best_ask() const { return asks.empty() ? 0 : asks.begin()->first; }

    // ---- ITCH 5.0 writer -------------------------------------------------------------
    static void be16(std::uint8_t* p, std::uint32_t v) { p[0] = std::uint8_t(v >> 8); p[1] = std::uint8_t(v); }
    static void be32(std::uint8_t* p, std::uint32_t v) { p[0] = std::uint8_t(v >> 24); p[1] = std::uint8_t(v >> 16); p[2] = std::uint8_t(v >> 8); p[3] = std::uint8_t(v); }
    static void be48(std::uint8_t* p, std::uint64_t v) { be16(p, std::uint32_t(v >> 32)); be32(p + 2, std::uint32_t(v)); }
    static void be64(std::uint8_t* p, std::uint64_t v) { be32(p, std::uint32_t(v >> 32)); be32(p + 4, std::uint32_t(v)); }
    void itch_write(std::uint8_t* m, std::size_t len) {
        std::uint8_t pre[2]; be16(pre, std::uint32_t(len));
        std::fwrite(pre, 1, 2, itch); std::fwrite(m, 1, len, itch);
    }
    void itch_header(std::uint8_t* m, char type) { m[0] = std::uint8_t(type); be16(m + 1, 1); be16(m + 3, 0); be48(m + 5, std::uint64_t(now_ns)); }
    void itch_directory() {
        std::uint8_t m[39]{}; itch_header(m, 'R'); std::memcpy(m + 11, "SYNTH   ", 8); m[19] = 'Q'; itch_write(m, 39);
    }
    void itch_add(std::uint64_t id, int side, std::int64_t qty, std::int64_t px) {
        std::uint8_t m[36]{}; itch_header(m, 'A'); be64(m + 11, id); m[19] = side == 1 ? 'B' : 'S';
        be32(m + 20, std::uint32_t(qty)); std::memcpy(m + 24, "SYNTH   ", 8); be32(m + 32, std::uint32_t(px)); itch_write(m, 36);
    }
    void itch_exec(std::uint64_t id, std::int64_t qty) {
        std::uint8_t m[31]{}; itch_header(m, 'E'); be64(m + 11, id); be32(m + 19, std::uint32_t(qty)); be64(m + 23, next_id); itch_write(m, 31);
    }
    void itch_cancel(std::uint64_t id, std::int64_t qty) {
        std::uint8_t m[23]{}; itch_header(m, 'X'); be64(m + 11, id); be32(m + 19, std::uint32_t(qty)); itch_write(m, 23);
    }
    void itch_delete(std::uint64_t id) { std::uint8_t m[19]{}; itch_header(m, 'D'); be64(m + 11, id); itch_write(m, 19); }

    // ---- LOBSTER writer --------------------------------------------------------------
    void emit(int type, std::uint64_t id, std::int64_t size, std::int64_t px, int dir) {
        std::fprintf(msg, "%lld.%09lld,%d,%llu,%lld,%lld,%d\n", (long long)(now_ns / 1'000'000'000), (long long)(now_ns % 1'000'000'000),
                     type, (unsigned long long)id, (long long)size, (long long)px, dir);
        auto a = asks.begin();
        auto b = bids.begin();
        for (int l = 0; l < 10; ++l) {
            long long ap = 9999999999LL, as = 0, bp = -9999999999LL, bs = 0;
            if (a != asks.end()) { ap = a->first; for (auto& o : a->second) as += o.qty; ++a; }
            if (b != bids.end()) { bp = b->first; for (auto& o : b->second) bs += o.qty; ++b; }
            std::fprintf(ob, l ? ",%lld,%lld,%lld,%lld" : "%lld,%lld,%lld,%lld", ap, as, bp, bs);
        }
        std::fputc('\n', ob);
    }

    // ---- book mechanics ----------------------------------------------------------------
    void add_live(std::uint64_t id, int side, std::int64_t px) { where[id] = Loc{side, px, live.size()}; live.push_back(id); }
    void remove_live(std::uint64_t id) {
        const auto it = where.find(id);
        const std::size_t idx = it->second.live_idx;
        live[idx] = live.back();
        where[live[idx]].live_idx = idx;
        live.pop_back();
        where.erase(it);
    }

    template <class Book>
    std::deque<Ord>* level(Book& bk, std::int64_t px) { auto it = bk.find(px); return it == bk.end() ? nullptr : &it->second; }

    void submit(int side, std::int64_t px, std::int64_t qty) {
        const std::uint64_t id = next_id++;
        if (side == 1) bids[px].push_back(Ord{id, qty}); else asks[px].push_back(Ord{id, qty});
        add_live(id, side, px);
        emit(1, id, qty, px, side);
        itch_add(id, side, qty, px);
    }

    void cancel_random() {
        if (live.size() < 40) return;
        const std::uint64_t id = live[std::uniform_int_distribution<std::size_t>(0, live.size() - 1)(rng)];
        const Loc loc = where[id];
        std::deque<Ord>* q = loc.side == 1 ? level(bids, loc.px) : level(asks, loc.px);
        auto it = std::find_if(q->begin(), q->end(), [&](const Ord& o) { return o.id == id; });
        if (it->qty > 100 && u() < 0.25) {
            const std::int64_t cut = 100 * std::max<std::int64_t>(1, (it->qty / 100) / 2);
            it->qty -= cut;
            emit(2, id, cut, loc.px, loc.side);
            itch_cancel(id, cut);
            return;
        }
        const std::int64_t q0 = it->qty;
        q->erase(it);
        if (q->empty()) { if (loc.side == 1) bids.erase(loc.px); else asks.erase(loc.px); }
        remove_live(id);
        emit(3, id, q0, loc.px, loc.side);
        itch_delete(id);
    }

    // A market order of `qty` from the aggressor side `aggr` (1 buy, -1 sell), hitting resting FIFO.
    void market(int aggr, std::int64_t qty) {
        while (qty > 0) {
            if (aggr == 1 ? asks.empty() : bids.empty()) return;
            const std::int64_t px = aggr == 1 ? best_ask() : best_bid();
            std::deque<Ord>& q = aggr == 1 ? asks.begin()->second : bids.begin()->second;
            Ord& o = q.front();
            const std::uint64_t id = o.id;
            const std::int64_t take = std::min(qty, o.qty);
            o.qty -= take;
            qty -= take;
            if (o.qty == 0) {  // update the book first, so the snapshot never shows an empty level
                remove_live(id);
                q.pop_front();
                if (q.empty()) { if (aggr == 1) asks.erase(asks.begin()); else bids.erase(bids.begin()); }
            }
            emit(4, id, take, px, -aggr);
            itch_exec(id, take);
        }
    }
};

}  // namespace

int main(int argc, char** argv) {
    const std::string out = argc > 1 ? argv[1] : "data/synthetic";
    const std::uint64_t seed = argc > 2 ? std::stoull(argv[2]) : 42;
    const double events_per_sec = argc > 3 ? std::stod(argv[3]) : 15.0;

    std::error_code ec;
    std::filesystem::create_directories(out, ec);  // a failure shows up as "cannot open" below

    Gen g(seed);
    const std::string stem = out + "/SYNTH_2012-06-21_34200000_57600000_";
    g.msg = std::fopen((stem + "message_10.csv").c_str(), "w");
    g.ob = std::fopen((stem + "orderbook_10.csv").c_str(), "w");
    g.itch = std::fopen((out + "/SYNTH_ITCH50.bin").c_str(), "wb");
    if (!g.msg || !g.ob || !g.itch) { std::fprintf(stderr, "cannot open output in %s\n", out.c_str()); return 1; }

    double value = 500'000.0;  // latent fair value, USD x 10^4 ($50.00)
    const double vol_per_sqrt_s = 65.0;  // 0.65 cents per sqrt(second): about 2% daily volatility
    g.now_ns = 34'200LL * 1'000'000'000LL;
    g.itch_directory();

    // Seed the book around the starting value (these submissions are part of the day's stream).
    for (int d = 1; d <= 12; ++d) {
        g.submit(1, 500'000 - d * g.tick, 100 * g.geom(0.4, 8));
        g.submit(-1, 500'000 + d * g.tick, 100 * g.geom(0.4, 8));
    }

    std::exponential_distribution<double> gap(events_per_sec);
    std::normal_distribution<double> z(0.0, 1.0);
    const std::int64_t close_ns = 57'600LL * 1'000'000'000LL;
    long events = 0;
    while (true) {
        const double dt = gap(g.rng);
        const std::int64_t next = g.now_ns + static_cast<std::int64_t>(dt * 1e9);
        if (next >= close_ns) break;
        g.now_ns = next;
        value += vol_per_sqrt_s * std::sqrt(dt) * z(g.rng);
        if (g.u() < 0.0004) value += (g.u() < 0.5 ? -1 : 1) * g.tick * (3 + 5 * g.u());  // news jump

        const double r = g.u();
        const std::int64_t bb = g.best_bid(), ba = g.best_ask();
        if (r < 0.50 || g.bids.empty() || g.asks.empty()) {
            const int side = g.bids.empty() ? 1 : g.asks.empty() ? -1 : (g.u() < 0.5 ? 1 : -1);
            const int depth = g.geom(0.35, 15) - 1;
            std::int64_t px;
            if (side == 1) {
                px = static_cast<std::int64_t>(std::floor((value - 0.5 * g.tick) / g.tick)) * g.tick - depth * g.tick;
                if (ba && px >= ba) px = ba - g.tick;
            } else {
                px = static_cast<std::int64_t>(std::ceil((value + 0.5 * g.tick) / g.tick)) * g.tick + depth * g.tick;
                if (bb && px <= bb) px = bb + g.tick;
            }
            g.submit(side, px, 100 * g.geom(0.5, 10));
        } else if (r < 0.90) {
            g.cancel_random();
        } else {
            const double mid = 0.5 * static_cast<double>(bb + ba);
            const bool informed = g.u() < 0.35;
            const int aggr = informed ? (value > mid ? 1 : -1) : (g.u() < 0.5 ? 1 : -1);
            g.market(aggr, 100 * g.geom(0.45, 12));
        }
        ++events;
    }
    std::fclose(g.msg); std::fclose(g.ob); std::fclose(g.itch);
    std::printf("synthetic day written: %ld events, final latent value $%.2f, seed %llu\n", events, value / 10'000.0,
                (unsigned long long)seed);
    return 0;
}
